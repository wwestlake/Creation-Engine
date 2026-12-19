// Equipment on characters and item requests from players (docs/EQUIPMENT.md), on the authority.
#include "WorldSession.h"

#include "Character/CharacterAppearance.h"
#include "Gameplay/SpatialWorld.h"
#include "Items/Equipment.h"
#include "Physics/PhysicsWorld.h"
#include "Scene/Components.h"

namespace ce::gameplay
{
namespace
{
constexpr auto staleHand = std::chrono::milliseconds(450);

entt::entity FindInstance(const entt::registry& registry, const juce::String& id)
{
    const auto view = registry.view<const scene::InstanceId>();
    for (auto handle : view)
        if (view.get<const scene::InstanceId>(handle).value == id) return handle;
    return entt::null;
}

std::int64_t Handle(entt::entity entity) { return entity == entt::null ? -1 : static_cast<std::int64_t>(entt::to_integral(entity)); }

float HeightScale(const entt::registry& registry, entt::entity root)
{
    if (const auto* character = registry.try_get<const scene::CharacterInstanceRef>(root))
        return juce::jlimit(0.5f, 1.25f, static_cast<float>(character->state.getWithDefault("bodyHeightScale", 1.0)));
    return 1.0f;
}

// Equipment is shown, not collided with: the visual entity and its parts lose their bodies (which removes them from the
// physics world).
void StripBodies(entt::registry& registry, entt::entity root)
{
    std::vector<entt::entity> subtree{ root };
    for (std::size_t i = 0; i < subtree.size() && i < 256; ++i) {
        const auto view = registry.view<const scene::Parent>();
        for (auto child : view)
            if (view.get<const scene::Parent>(child).value == subtree[i]) subtree.push_back(child);
    }
    for (const auto entity : subtree) registry.remove<physics::RigidBodyComponent, physics::ColliderComponent>(entity);
}
} // namespace

bool WorldSession::ReadItemRequest(ConnectionId connection, Client& client, Lane lane, const Message& message)
{
    if (Get(message, "type").toString() != "item_request") return false;
    const auto sequence = Integer(Get(message, "seq"), 1, INT32_MAX);
    const auto action = Get(message, "action").toString();
    const auto item = Get(message, "item").toString().getLargeIntValue();
    const auto quantity = Integer(Get(message, "qty"), 0, 1000000);
    const auto hand = Integer(Get(message, "hand"), -1, 1);
    if (lane != Lane::control || !ExactFields(message, {"type", "seq", "action", "item", "qty", "container", "slot", "hand"})
        || !sequence || !quantity || !hand || item <= 0 || (action != "move" && action != "drop")
        || !Get(message, "container").isString() || !Get(message, "slot").isString()
        || Get(message, "container").toString().length() > 200 || Get(message, "slot").toString().length() > 64) {
        ++rejected_;
        Flag(client, "item_request_invalid", 10);
        return true;
    }
    if (*sequence <= client.itemSequence) return true;
    client.itemSequence = *sequence;
    ItemRequestEntry entry{ action == "drop", item, static_cast<int>(*quantity), Get(message, "container").toString(),
                            Get(message, "slot").toString(), static_cast<int>(*hand), *sequence };
    if (client.itemRequests.size() >= maximumRequestsPerTick) {
        ++rejected_;
        Flag(client, "item_request_flood", 5);
        Send(connection, Lane::control, Object({{"type", "item_result"}, {"seq", static_cast<juce::int64>(*sequence)}, {"ok", false},
                                                {"item", juce::String(item)}, {"error", "too many requests"}}));
    } else client.itemRequests.push_back(std::move(entry));
    return true;
}

bool WorldSession::SubmitLocalItemRequest(const items::ItemRequest& request)
{
    const auto local = clients_.find(0);
    if (local == clients_.end() || local->second.itemRequests.size() >= maximumRequestsPerTick) return false;
    auto& client = local->second;
    client.itemRequests.push_back({ request.kind == items::ItemRequest::Kind::drop, request.item, request.quantity,
                                    request.to.container, request.to.slot, request.hand, ++client.itemSequence });
    return true;
}

Message WorldSession::LocalItemResult() const
{
    const auto local = clients_.find(0);
    return local != clients_.end() ? local->second.itemResult : Message{};
}

bool WorldSession::PlayerMayUse(const juce::String& player, const juce::String& container) const
{
    const auto found = players_.find(player);
    if (found == players_.end() || found->second.entityId.isEmpty() || container.isEmpty()) return false;
    const auto root = items_.Root(container);
    if (root == items::ItemWorld::EntityContainer(found->second.entityId)) return true;
    const auto opened = openContainers_.find(player);
    return opened != openContainers_.end() && opened->second.contains(root);
}

std::optional<engine::Vec3> WorldSession::HandPoint(const Client& client, int hand) const
{
    const auto& player = players_.at(client.identity.playerId);
    const auto anchor = PlayerAnchor(player.entityId);
    if (!anchor || hand < 0 || hand > 1 || !client.tracking.headValid || Clock::now() - client.trackingAt >= staleHand) return std::nullopt;
    const auto& grip = client.tracking.grip[static_cast<std::size_t>(hand)];
    if (!grip) return std::nullopt;
    return engine::vr::Add(*anchor, grip->position);
}

items::ItemId WorldSession::PickUpWorldItem(const Client& client, const juce::String& entity, const items::Location& to, juce::String& error)
{
    const auto place = items::ItemWorld::WorldPlace(entity);
    const auto inside = items_.Contents(place);
    if (inside.empty()) { error = "not an item"; return 0; }
    const auto moved = items_.Move(inside.front(), 0, to, error);
    if (moved == 0) return 0;
    if (spatial_) spatial_->QueueDestroy(entity);
    Dispatch("on_gameplay_request", client.identity.playerId, entity, "item.pick_up", juce::String(moved));
    return moved;
}

bool WorldSession::ApplyItemRequest(Client& client, const ItemRequestEntry& request, juce::String& error)
{
    if (!client.identity.mayRequest) { error = "not permitted"; return false; }
    const auto& player = players_.at(client.identity.playerId);
    const auto* item = items_.Find(request.item);
    if (item == nullptr) { error = "no such item"; return false; }
    const auto anchor = PlayerAnchor(player.entityId);
    if (!anchor) { error = "no character"; return false; }

    // Where the item is now: the player's own, or opened for them, or lying in the world within reach.
    const bool inWorld = item->at.container.startsWith("world:");
    if (inWorld) {
        if (request.drop) { error = "already in the world"; return false; }
        const auto entity = item->at.container.substring(6);
        bool near = false;
        {
            std::lock_guard lock(world_.RegistryMutex());
            const auto& registry = world_.Registry();
            const auto found = FindInstance(registry, entity);
            if (const auto* transform = found != entt::null ? registry.try_get<engine::Transform>(found) : nullptr)
                near = engine::vr::Length(engine::vr::Subtract(transform->position, *anchor)) <= policy_.requestDistance;
        }
        if (!near) { error = "out of reach"; return false; }
        if (!PlayerMayUse(client.identity.playerId, request.container)) { error = "not your container"; return false; }
        return PickUpWorldItem(client, entity, { request.container, request.slot }, error) != 0;
    }
    if (!PlayerMayUse(client.identity.playerId, item->at.container)) { error = "not your item"; return false; }

    if (request.drop) {
        // From the hand when it is tracked, else just ahead of the character at waist height.
        engine::Vec3 point = engine::vr::Add(*anchor, {0.0f, 1.0f, 0.0f});
        if (const auto hand = HandPoint(client, request.hand)) point = *hand;
        else {
            std::lock_guard lock(world_.RegistryMutex());
            const auto& registry = world_.Registry();
            const auto found = FindInstance(registry, player.entityId);
            if (const auto* transform = found != entt::null ? registry.try_get<engine::Transform>(found) : nullptr) {
                const float yaw = transform->eulerRotationRadians.y;
                point = engine::vr::Add(point, {-std::sin(yaw) * 0.6f, 0.0f, -std::cos(yaw) * 0.6f});
            }
        }
        const auto* definition = items_.FindDefinition(item->definition);
        if (definition == nullptr || definition->object.isEmpty()) { error = "the item has no world object"; return false; }
        if (!spatial_) { error = "objects cannot be placed without spatial streaming"; return false; }
        const auto absolute = ToAbsolute(player.entityId, point);
        if (!absolute) { error = "no place to drop"; return false; }
        const auto spawned = spatial_->Spawn(objects_, definition->object, *absolute, error);
        if (spawned.isEmpty()) return false;
        addedRuntimeEntities_ = true;
        const auto moved = items_.Move(request.item, request.quantity, { items::ItemWorld::WorldPlace(spawned), {} }, error);
        if (moved == 0) { spatial_->QueueDestroy(spawned); return false; }
        Dispatch("on_gameplay_request", client.identity.playerId, spawned, "item.drop", juce::String(moved));
        return true;
    }

    if (!PlayerMayUse(client.identity.playerId, request.container)) { error = "not your container"; return false; }
    const auto moved = items_.Move(request.item, request.quantity, { request.container, request.slot }, error);
    if (moved == 0) return false;
    Dispatch("on_gameplay_request", client.identity.playerId, player.entityId, "item.move", juce::String(moved));
    return true;
}

void WorldSession::ApplyItemRequests()
{
    for (auto& [connection, client] : clients_) {
        if (client.identity.playerId.isEmpty()) { client.itemRequests.clear(); continue; }
        for (const auto& request : std::exchange(client.itemRequests, {})) {
            juce::String error;
            const bool ok = ApplyItemRequest(client, request, error);
            if (!ok) ++rejected_;
            auto result = Object({{"type", "item_result"}, {"seq", static_cast<juce::int64>(request.sequence)}, {"ok", ok},
                                  {"item", juce::String(request.item)}, {"error", ok ? juce::String{} : error}});
            client.itemResult = result;
            if (connection != 0) Send(connection, Lane::control, result);
        }
    }
}

void WorldSession::ReconcileEquipment()
{
    // Each worn or held item whose definition has a world object is shown as that object, attached to its character at
    // the socket. Runs when anything about items changed, and after a scene change or a restore.
    const auto revision = items_.GlobalRevision();
    if (revision == equipmentRevision_ && !equipmentDirty_) return;
    if (!spatial_ || !runner_.IsPlaying()) return;
    equipmentRevision_ = revision;
    equipmentDirty_ = false;

    struct Want { juce::String entity, socket, object; bool held = false; items::Offset offset; };
    std::map<items::ItemId, Want> want;
    // A worn item whose definition has a garment is drawn on the body (Character/Garments.h), not as its object.
    std::map<juce::String, juce::Array<juce::var>> garments;   // character instance id -> its garments, by item id
    for (const auto id : items_.AllItems()) {
        const auto attachment = items_.AttachmentOf(id, true);
        if (!attachment) continue;
        const auto* definition = items_.FindDefinition(items_.Find(id)->definition);
        if (definition != nullptr && !definition->garment.isVoid() && !attachment->held) {
            auto* entry = new juce::DynamicObject();
            entry->setProperty("item", definition->id);
            entry->setProperty("layers", definition->garment.getProperty("layers", {}));
            garments[attachment->entity].add(juce::var(entry));
            continue;
        }
        if (definition == nullptr || definition->object.isEmpty() || attachment->socket.isEmpty()
            || items_.FindSocket(attachment->socket) == nullptr) continue;
        want[id] = { attachment->entity, attachment->socket, definition->object, attachment->held,
                     items::ItemOffset(*definition, attachment->held) };
    }

    {
        std::lock_guard lock(world_.RegistryMutex());
        auto& registry = world_.Registry();
        for (const auto root : registry.view<const scene::RuntimeSpawnedCharacter, const scene::InstanceId>()) {
            const auto found = garments.find(registry.get<const scene::InstanceId>(root).value);
            const auto text = found == garments.end() ? juce::String() : juce::JSON::toString(juce::var(found->second), true);
            character::SetCharacterGarments(registry, root, text);
        }
    }

    struct Have { juce::String instance, parent; std::string socket; float x, y, z; };
    std::map<items::ItemId, Have> have;
    std::vector<juce::String> stale;
    {
        std::lock_guard lock(world_.RegistryMutex());
        const auto view = world_.Registry().view<const physics::AttachedComponent, const scene::InstanceId>();
        for (auto entity : view) {
            const auto& attached = view.get<const physics::AttachedComponent>(entity);
            if (attached.item == 0) continue;
            const auto& instance = view.get<const scene::InstanceId>(entity).value;
            if (have.contains(attached.item)) { stale.push_back(instance); continue; }
            have[attached.item] = { instance, juce::String(attached.parentInstanceId), attached.socket,
                                    attached.itemX, attached.itemY, attached.itemZ };
        }
    }
    for (auto it = have.begin(); it != have.end();) {
        const auto wanted = want.find(it->first);
        const bool keep = wanted != want.end() && wanted->second.entity == it->second.parent
            && wanted->second.socket.toStdString() == it->second.socket
            && wanted->second.offset.position[0] == it->second.x && wanted->second.offset.position[1] == it->second.y
            && wanted->second.offset.position[2] == it->second.z;
        if (keep) { ++it; continue; }
        stale.push_back(it->second.instance);
        it = have.erase(it);
    }
    for (const auto& instance : stale) spatial_->QueueDestroy(instance);

    for (const auto& [item, wanted] : want) {
        if (have.contains(item)) continue;
        const auto* socket = items_.FindSocket(wanted.socket);
        std::int64_t parentHandle = -1;
        engine::Vec3 parentPosition{};
        float height = 1.0f;
        {
            std::lock_guard lock(world_.RegistryMutex());
            const auto& registry = world_.Registry();
            const auto parent = FindInstance(registry, wanted.entity);
            if (parent == entt::null) continue;
            parentHandle = Handle(parent);
            if (const auto* transform = registry.try_get<engine::Transform>(parent)) parentPosition = transform->position;
            height = HeightScale(registry, parent);
        }
        const auto absolute = ToAbsolute(wanted.entity, parentPosition);
        if (!absolute) continue;
        juce::String error;
        const auto spawned = spatial_->Spawn(objects_, wanted.object, *absolute, error);
        if (spawned.isEmpty()) {
            juce::Logger::writeToLog("Equipment: item " + juce::String(item) + " (" + wanted.object + ") not shown: " + error);
            continue;
        }
        addedRuntimeEntities_ = true;
        const auto local = items::Compose(items::EstimatedLocalPose(*socket, height), items::Local(wanted.offset));
        const auto euler = items::ToEuler(local.rotation);
        std::int64_t child = -1;
        {
            std::lock_guard lock(world_.RegistryMutex());
            auto& registry = world_.Registry();
            const auto entity = FindInstance(registry, spawned);
            if (entity != entt::null) { StripBodies(registry, entity); child = Handle(entity); }
        }
        if (child < 0 || !physics_.Attach(world_, child, parentHandle, {local.position[0], local.position[1], local.position[2]},
                                          {euler[0], euler[1], euler[2]})) {
            spatial_->QueueDestroy(spawned);
            continue;
        }
        const auto itemEuler = items::ToEuler(items::FromDegrees(wanted.offset.rotation));
        std::lock_guard lock(world_.RegistryMutex());
        auto& registry = world_.Registry();
        if (auto* attached = registry.try_get<physics::AttachedComponent>(static_cast<entt::entity>(child))) {
            attached->item = item;
            attached->socket = wanted.socket.toStdString();
            attached->itemX = wanted.offset.position[0];
            attached->itemY = wanted.offset.position[1];
            attached->itemZ = wanted.offset.position[2];
            attached->itemRotX = itemEuler[0];
            attached->itemRotY = itemEuler[1];
            attached->itemRotZ = itemEuler[2];
        }
    }
}
} // namespace ce::gameplay
