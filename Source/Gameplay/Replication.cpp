#include "WorldSession.h"

#include "Physics/PhysicsComponents.h"
#include "Physics/PhysicsWorld.h"
#include "Scene/Components.h"
#include "Scene/EngineSceneSerializer.h"
#include "Scene/GeometryDocument.h"

#include <algorithm>
#include <cmath>

namespace ce::gameplay
{
namespace
{
constexpr engine::Tick sendEveryTicks = 2;
constexpr engine::Tick keyframeEveryTicks = 120;
// A client's frame moves when its player is this far from it (single precision is still about a millimetre at this range).
constexpr double frameRebaseDistance = 2000.0;

bool Equal(const engine::Vec3& a, const engine::Vec3& b)
{
    return a.x == b.x && a.y == b.y && a.z == b.z;
}

void StripPrivateState(juce::ValueTree entity)
{
    for (int i = entity.getNumChildren() - 1; i >= 0; --i) {
        const auto child = entity.getChild(i);
        const auto type = child.getType();
        if (type == juce::Identifier("CharacterInstance")) {
            // Clients reconstruct a spawned avatar from its public appearance.
            // The rest of CharacterInstance.state is server-owned.
            entity.removeChild(i, nullptr);
            if (static_cast<bool>(child.getProperty("runtimeSpawned", false)) || child.hasProperty("visualGroundOffsetMeters")) {
                juce::ValueTree appearance(type);
                appearance.setProperty("runtimeSpawned", true, nullptr);
                for (const char* field : { "instanceId", "definitionAssetId", "definitionVersionId", "playerSlotId",
                                           "appearanceSerial", "bodyAssetId", "bodyHeightScale", "bodyWidthScale",
                                           "partHide", "partTint", "humanMorphs", "morphProfile", "garments" })
                    if (child.hasProperty(field)) appearance.setProperty(field, child.getProperty(field), nullptr);
                entity.addChild(appearance, i, nullptr);
            }
            continue;
        }
        if (type == juce::Identifier("ObjectState") || type == juce::Identifier("Behaviors")
            || type == juce::Identifier("GameplayMotion")
            || type == juce::Identifier("GeneratedCollider") || type == juce::Identifier("Joints"))
            entity.removeChild(i, nullptr);
    }
    // A client only draws a generated surface, so it gets the compact form (a fraction of the persisted exact one).
    if (auto surface = entity.getChildWithName("GeneratedSurface"); surface.isValid() && static_cast<int>(surface.getProperty("version", 0)) == 2) {
        juce::String error;
        if (const auto geometry = scene::ReadGeometry(surface, error)) {
            const auto index = entity.indexOf(surface);
            entity.removeChild(index, nullptr);
            entity.addChild(scene::WriteGeometry("GeneratedSurface", *geometry, scene::GeometryEncoding::compact), index, nullptr);
        }
    }
}
} // namespace

bool Pose::operator==(const Pose& other) const noexcept
{
    return Equal(position, other.position) && Equal(rotation, other.rotation) && Equal(velocity, other.velocity);
}

Message EncodePoses(const Poses& poses)
{
    juce::Array<Message> result;
    for (const auto& [id, pose] : poses) {
        juce::Array<Message> row{id, pose.position.x, pose.position.y, pose.position.z,
            pose.rotation.x, pose.rotation.y, pose.rotation.z, pose.velocity.x, pose.velocity.y, pose.velocity.z};
        result.add(Message(std::move(row)));
    }
    return Message(std::move(result));
}

bool DecodePoses(const Message& message, Poses& poses)
{
    const auto* rows = message.getArray();
    if (rows == nullptr || rows->size() > maximumEntities) return false;
    Poses result;
    for (const auto& entry : *rows) {
        const auto* row = entry.getArray();
        if (row == nullptr || row->size() != 10) return false;
        const auto id = Text(row->getReference(0), 128);
        if (!id || !Identifier(*id, 128)) return false;
        std::array<float, 9> numbers{};
        for (std::size_t i = 0; i < numbers.size(); ++i) {
            const auto value = Number(row->getReference(static_cast<int>(i + 1)), 10000000.0);
            if (!value) return false;
            numbers[i] = static_cast<float>(*value);
        }
        if (!result.emplace(*id, Pose{{numbers[0], numbers[1], numbers[2]},
            {numbers[3], numbers[4], numbers[5]}, {numbers[6], numbers[7], numbers[8]}}).second) return false;
    }
    poses = std::move(result);
    return true;
}

void WorldSession::AssignIdentities()
{
    std::lock_guard lock(world_.RegistryMutex());
    auto& registry = world_.Registry();
    std::set<juce::String> seen;
    for (const auto entity : registry.storage<entt::entity>()) {
        if (!registry.valid(entity) || registry.all_of<scene::SceneRoot>(entity)) continue;
        auto& identity = registry.get_or_emplace<scene::InstanceId>(entity);
        if (!Identifier(identity.value, 128) || !seen.insert(identity.value).second) {
            identity.value = juce::Uuid().toString();
            seen.insert(identity.value);
        }
    }
}

juce::ValueTree WorldSession::Snapshot(scene::SceneWriteMode mode) const
{
    auto document = scene::EngineSceneSerializer::serializeScene(world_, mode);
    std::vector<std::pair<std::int64_t, juce::String>> bodies;
    {
        std::lock_guard lock(world_.RegistryMutex());
        const auto view = world_.Registry().view<const scene::InstanceId, const physics::RigidBodyComponent>();
        for (const auto entity : view)
            if (view.get<const physics::RigidBodyComponent>(entity).motionType == physics::MotionType::Dynamic)
                bodies.emplace_back(static_cast<std::int64_t>(entt::to_integral(entity)),
                    view.get<const scene::InstanceId>(entity).value);
    }
    std::map<juce::String, physics::RestoredBodyMotion> motion;
    for (const auto& [entity, id] : bodies)
        motion.emplace(id, physics_.CaptureBodyMotion(world_, entity));

    for (auto entity : document.getChildWithName("Entities")) {
        const auto found = motion.find(entity.getProperty("instanceId").toString());
        if (found == motion.end()) continue;
        const auto& state = found->second;
        juce::ValueTree values("GameplayMotion");
        values.setProperty("vx", state.linearX, nullptr);
        values.setProperty("vy", state.linearY, nullptr);
        values.setProperty("vz", state.linearZ, nullptr);
        values.setProperty("wx", state.angularX, nullptr);
        values.setProperty("wy", state.angularY, nullptr);
        values.setProperty("wz", state.angularZ, nullptr);
        entity.appendChild(values, nullptr);
    }
    return document;
}

void WorldSession::RestoreBodyMotion(const juce::ValueTree& document)
{
    std::map<juce::String, physics::RestoredBodyMotion> motion;
    for (const auto entity : document.getChildWithName("Entities")) {
        const auto values = entity.getChildWithName("GameplayMotion");
        if (!values.isValid()) continue;
        auto scalar = [&](const char* key) {
            const auto value = values.getProperty(key, 0.0).toString().getDoubleValue();
            return std::isfinite(value) && std::abs(value) <= 10000000.0 ? static_cast<float>(value) : 0.0f;
        };
        motion.emplace(entity.getProperty("instanceId").toString(),
            physics::RestoredBodyMotion{scalar("vx"), scalar("vy"), scalar("vz"), scalar("wx"), scalar("wy"), scalar("wz")});
    }

    std::lock_guard lock(world_.RegistryMutex());
    auto& registry = world_.Registry();
    const auto view = registry.view<const scene::InstanceId, const physics::RigidBodyComponent>();
    for (const auto entity : view) {
        const auto found = motion.find(view.get<const scene::InstanceId>(entity).value);
        if (found != motion.end()) registry.emplace_or_replace<physics::RestoredBodyMotion>(entity, found->second);
    }
}

Message EncodeOrigin(const engine::DVec3& origin)
{
    return Message(juce::Array<Message>{origin.x, origin.y, origin.z});
}

bool DecodeOrigin(const Message& message, engine::DVec3& origin)
{
    const auto* row = message.getArray();
    if (row == nullptr || row->size() != 3) return false;
    double values[3]{};
    for (int i = 0; i < 3; ++i) {
        const auto value = Number(row->getReference(i), 1.0e15);
        if (!value) return false;
        values[i] = *value;
    }
    origin = {values[0], values[1], values[2]};
    return true;
}

Poses WorldSession::CapturePoses(std::map<juce::String, engine::DVec3>* absolutes) const
{
    Poses result;
    struct Moving { std::int64_t entity; juce::String id; engine::DQuat frame; };
    std::vector<Moving> motion;
    {
        std::lock_guard lock(world_.RegistryMutex());
        const auto& registry = world_.Registry();
        const auto view = registry.view<const scene::InstanceId, const engine::Transform>();
        for (const auto entity : view) {
            if (!spatial_ && result.size() > maximumEntities) break;
            const auto* flags = registry.try_get<scene::SceneFlags>(entity);
            if (flags != nullptr && flags->editorOnly) continue;
            const auto& id = view.get<const scene::InstanceId>(entity).value;
            const auto absolute = engine::ZoneManager::PositionOf(zones_, registry, entity);
            if (absolutes != nullptr) absolutes->emplace(id, absolute);
            // Poses travel in the absolute frame (the client's frame is a translation of it): orientation and velocity are
            // re-expressed from the entity's zone frame, which may be rotated on a spatial body.
            const auto orientation = engine::ZoneManager::RotationOf(zones_, registry, entity);
            result.emplace(id, Pose{{static_cast<float>(absolute.x), static_cast<float>(absolute.y), static_cast<float>(absolute.z)},
                                    engine::EulerFromQuat(orientation), {}});
            if (registry.all_of<physics::RigidBodyComponent>(entity)) {
                const auto* member = registry.try_get<engine::ZoneMember>(entity);
                motion.push_back({static_cast<std::int64_t>(entt::to_integral(entity)), id, zones_.FrameOf(member != nullptr ? member->zone : 0).rotation});
            }
        }
    }
    for (const auto& [entity, id, frame] : motion) {
        const auto body = physics_.CaptureBodyMotion(world_, entity);
        const auto velocity = frame.Rotate({body.linearX, body.linearY, body.linearZ});
        result.at(id).velocity = {static_cast<float>(velocity.x), static_cast<float>(velocity.y), static_cast<float>(velocity.z)};
    }
    return result;
}

Message WorldSession::PublishedApplication() const
{
    auto application=Object();
    for (const auto& [key,value] : published_)
        application.getDynamicObject()->setProperty(key,juce::var(static_cast<juce::int64>(value)));
    for (const auto& [key,values] : publishedArrays_) {
        juce::Array<juce::var> list;
        for (const auto value : values) list.add(juce::var(value));
        application.getDynamicObject()->setProperty(key,juce::var(list));
    }
    for (const auto& [key,values] : publishedIntArrays_) {
        juce::Array<juce::var> list;
        for (const auto value : values) list.add(juce::var(static_cast<juce::int64>(value)));
        application.getDynamicObject()->setProperty(key,juce::var(list));
    }
    for (const auto& [key,value] : publishedTexts_)
        application.getDynamicObject()->setProperty(key,juce::var(value));
    return application;
}

void WorldSession::Publish(bool initialOnly)
{
    if (spatial_) DrainSpatialReplication();
    const auto tick = world_.CurrentTick();
    if ((!initialOnly && tick % sendEveryTicks != 0) ||
        std::none_of(clients_.begin(), clients_.end(), [&](const auto& entry) {
            return entry.first != 0 && !entry.second.identity.playerId.isEmpty() && (!initialOnly || entry.second.synchronize);
        })) return;
    AssignIdentities();
    std::map<juce::String, engine::DVec3> absolutes;
    const auto all = CapturePoses(&absolutes);
    const auto membership = spatial_ ? spatial_->ResidentMembership() : std::map<juce::String, Region>{};
    if (cellWires_.size() > 64) {
        // Cells of regions that are no longer resident are forgotten; they are built again if the region returns.
        std::set<juce::String> live{"common"};
        for (const auto& [entity, region] : membership) { (void)entity; live.insert(RegionName(region)); }
        for (auto it = cellWires_.begin(); it != cellWires_.end();) it = live.contains(it->first) ? std::next(it) : cellWires_.erase(it);
    }
    juce::ValueTree document;
    const auto wireTick = Message(static_cast<juce::int64>(tick));
    const auto sharedApplication=PublishedApplication();

    // A player who is not connected keeps their character entity and state in the world, but the entity is not shown to others.
    std::set<juce::String> absent;
    for (const auto& [playerId, state] : players_) {
        if (state.entityId.isEmpty()) continue;
        const bool connected = std::any_of(clients_.begin(), clients_.end(), [&](const auto& entry) { return entry.second.identity.playerId == playerId; });
        if (!connected) absent.insert(state.entityId);
    }
    for (auto& [id, client] : clients_) {
        if (id == 0 || client.identity.playerId.isEmpty() || !client.spatialOutput.empty()
            || (initialOnly && !client.synchronize)) continue;
        if (!spatial_ && all.size() > maximumEntities) {
            ++syncFailures_;
            Deny(id, client, "world_too_large");
            continue;
        }
        const auto& player = players_.at(client.identity.playerId);
        const auto app = WithPrivateState(sharedApplication, client.identity.playerId);
        const auto wanted = spatial_ ? spatial_->Interest(PlayerAbsolute(player.entityId)) : RegionSet{};
        // The client's frame: poses and documents are sent relative to a whole-metre origin near the player, so single precision
        // stays fine however far from the world origin the player is. Walking far from it moves the frame, which resynchronizes.
        if (const auto self = PlayerAbsolute(player.entityId)) {
            if (!client.frameSet || engine::Length(*self - client.frameOrigin) > frameRebaseDistance) {
                client.frameOrigin = {std::round(self->x), std::round(self->y), std::round(self->z)};
                client.frameSet = true;
                client.synchronize = true;
            }
        }
        Poses relevant;
        for (const auto& [entity, pose] : all) {
            const auto where = membership.find(entity);
            if (where != membership.end() && !wanted.contains(where->second) && player.entityId != entity) continue;
            if (absent.contains(entity)) continue;
            if (!policy_.relevant || player.entityId == entity || policy_.relevant(client.identity.playerId, entity)) {
                auto relative = pose;
                if (const auto exact = absolutes.find(entity); exact != absolutes.end()) {
                    const auto offset = exact->second - client.frameOrigin;
                    relative.position = {static_cast<float>(offset.x), static_cast<float>(offset.y), static_cast<float>(offset.z)};
                }
                relevant.emplace(entity, relative);
            }
        }
        if (relevant.size() > maximumEntities) {
            ++syncFailures_;
            Deny(id, client, "interest_too_large");
            continue;
        }
        const bool structural = client.baselinePoses.size() != relevant.size() ||
            !std::equal(client.baselinePoses.begin(), client.baselinePoses.end(), relevant.begin(),
                [](const auto& a, const auto& b) { return a.first == b.first; });
        const bool spatialChanged = spatial_ && client.spatialGeneration != spatial_->Generation();
        if (client.synchronize || client.baseline == 0 || structural || spatialChanged || tick - client.baselineTick >= keyframeEveryTicks) {
            const auto syncBegan = Clock::now();
            if (!document.isValid()) {
                document = Snapshot(scene::SceneWriteMode::replication);
                snapshotMaxMicros_ = std::max(snapshotMaxMicros_, static_cast<std::uint64_t>(
                    std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - syncBegan).count()));
            }
            if (client.synchronize || client.baseline == 0) client.sentCells.clear(); // a full synchronization
            auto visible = document.createCopy();
            const auto entities = visible.getChildWithName("Entities");
            for (int i = entities.getNumChildren() - 1; i >= 0; --i) {
                auto entry = entities.getChild(i);
                const auto entity = entry.getProperty("instanceId").toString();
                const auto where = membership.find(entity);
                if ((where != membership.end() && !wanted.contains(where->second) && player.entityId != entity)
                    || (!relevant.contains(entity) && entry.getChildWithName("Transform").isValid())
                    || (policy_.relevant && player.entityId != entity && !policy_.relevant(client.identity.playerId, entity))) {
                    auto mutableEntities = entities;
                    mutableEntities.removeChild(i, nullptr);
                } else {
                    StripPrivateState(entry);
                }
            }
            const bool periodic = !(client.synchronize || client.baseline == 0 || structural || spatialChanged);
            if (!periodic && !client.awaitingLoad) {
                client.awaitingLoad = true;
                client.awaitingSince = std::chrono::steady_clock::now();
                transport_.SetSilenceLimit(id, loadSilenceLimitMs);
            }
            const auto baseline = nextBaseline_++;
            const auto controlled = relevant.contains(player.entityId) ? player.entityId : juce::String{};
            const bool started = spatial_ ? QueueSpatialBaseline(client, baseline, tick, controlled, visible, relevant, app, membership)
                : Send(id, Lane::control, Object({{"type", "keyframe"},
                    {"base", Message(static_cast<juce::int64>(baseline))}, {"tick", wireTick},
                    {"scene", runner_.Scene().id}, {"entity", controlled}, {"origin", EncodeOrigin(client.frameOrigin)},
                    {"document", visible.toXmlString()}, {"poses", EncodePoses(relevant)}, {"application", app},
                    {"ack", Message(static_cast<juce::int64>(client.inputSequence))}}));
            if (!started) {
                ++syncFailures_;
                Deny(id, client, "synchronization_failed");
                continue;
            }
            baselineMaxMicros_ = std::max(baselineMaxMicros_, static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - syncBegan).count()));
            if (client.baseline == 0 || client.synchronize)
                juce::Logger::writeToLog(juce::String(client.baseline == 0 ? "[net] initial" : "[net] full") + " world state sent to " + client.identity.playerId + ": baseline "
                    + juce::String(static_cast<juce::int64>(baseline)) + ", scene " + runner_.Scene().id + ", "
                    + juce::String(static_cast<int>(relevant.size())) + " relevant entities");
            client.baseline = baseline;
            client.baselineTick = tick;
            client.baselinePoses = std::move(relevant);
            client.synchronize = false;
            continue;
        }

        PublishTracking(id,relevant);
        Poses changed;
        for (const auto& [entity, pose] : relevant)
            if (!(pose == client.baselinePoses.at(entity))) changed.emplace(entity, pose);
        Send(id, Lane::state, Object({{"type", "frame"}, {"base", Message(static_cast<juce::int64>(client.baseline))},
            {"tick", wireTick}, {"poses", EncodePoses(changed)}, {"application", app},
            // The newest input this player sent that the tick applied: the client predicts from the inputs after it.
            {"ack", Message(static_cast<juce::int64>(client.inputSequence))}}));
    }
}
} // namespace ce::gameplay
