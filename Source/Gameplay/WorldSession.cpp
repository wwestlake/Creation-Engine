#include "WorldSession.h"
#include "Water/WaterScene.h"

#include "Frust/EngineFrustHost.h"
#include "Physics/PhysicsComponents.h"
#include "Physics/PhysicsWorld.h"
#include "Scene/Components.h"
#include "Scene/EngineSceneSerializer.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace ce::gameplay
{
namespace
{
// Ledger rows beside the keyed arrays (docs/TOKEN_LEDGER.md): one meta row and a fixed number of shard rows.
const juce::String ledgerRowPrefix = "engine.ledger.";
const juce::String ledgerMetaKey = "engine.ledger.meta";
const juce::String ledgerShardPrefix = "engine.ledger.s.";

// The centre height for a capsule reaching `extent` above and below its centre: where it is, unless that overlaps solid
// terrain (negative field values), in which case the first clear height above. Points outside the volume are left alone.
double StandableHeight(const engine::TerrainVolume& terrain, engine::DVec3 centre, double extent)
{
    const auto& layout = terrain.GetLayout();
    const auto samples = terrain.SampleCounts();
    const auto span = [&](int axis) { return (samples[static_cast<std::size_t>(axis)] - 1) * static_cast<double>(layout.spacing); };
    if (centre.x < layout.origin.x || centre.x > layout.origin.x + span(0) || centre.z < layout.origin.z || centre.z > layout.origin.z + span(2))
        return centre.y;
    const auto clear = [&](double y) {
        for (const double offset : { -extent + 0.05, 0.0, extent })
            if (terrain.Interpolated({ centre.x, y + offset, centre.z }) < 0.0f) return false;
        return true;
    };
    if (clear(centre.y)) return centre.y;
    for (double y = centre.y + 0.25; y <= layout.origin.y + span(1) + extent; y += 0.25)
        if (clear(y)) return y + 0.1;
    return centre.y;
}
constexpr auto admissionTimeout = std::chrono::seconds(4);
constexpr auto idleInputTimeout = std::chrono::milliseconds(350);
constexpr std::int64_t maximumSequence = std::numeric_limits<std::int32_t>::max();

std::int64_t Handle(entt::entity entity)
{
    return entity == entt::null ? -1 : static_cast<std::int64_t>(entt::to_integral(entity));
}

entt::entity Find(const entt::registry& registry, const juce::String& id)
{
    if (id.isEmpty()) return entt::null;
    const auto identities = registry.view<const scene::InstanceId>();
    for (const auto entity : identities)
        if (identities.get<const scene::InstanceId>(entity).value == id) return entity;
    return entt::null;
}

using Slots = std::map<juce::String, juce::String>;

Slots FindSlots(engine::World& world)
{
    std::lock_guard lock(world.RegistryMutex());
    const auto& registry = world.Registry();
    Slots slots;
    const auto starts = registry.view<const scene::PossessionSpawn, const scene::InstanceId, const engine::Transform>();
    for (const auto entity : starts) {
        const auto& slot = starts.get<const scene::PossessionSpawn>(entity).playerSlotId;
        if (slot.isEmpty()) continue;
        const auto* flags = registry.try_get<scene::SceneFlags>(entity);
        if (flags == nullptr || !flags->editorOnly || registry.all_of<scene::CharacterInstanceRef>(entity))
            slots.try_emplace(slot, starts.get<const scene::InstanceId>(entity).value);
    }
    const auto characters = registry.view<const scene::CharacterInstanceRef, const scene::InstanceId, const engine::Transform>();
    for (const auto entity : characters) {
        const auto& character = characters.get<const scene::CharacterInstanceRef>(entity);
        const auto slot = character.state.getWithDefault("playerSlotId", "").toString();
        if (slot.isNotEmpty())
            slots.insert_or_assign(slot, characters.get<const scene::InstanceId>(entity).value);
    }
    return slots;
}
} // namespace

Authenticate DevelopmentIdentities(const juce::File& file, juce::String& error, std::shared_ptr<ServerAccess> access)
{
    struct Account { juce::String secret; Identity identity; };
    std::map<juce::String, Account> accounts;
    const bool shared = access != nullptr && access->Get().join != ServerAccess::Join::accounts;
    if (!file.existsAsFile() && !shared) {
        error = "The development credentials file is missing or oversized.";
        return {};
    }
    if (file.existsAsFile()) {
        if (file.getSize() > static_cast<juce::int64>(maximumPacketBytes)) {
            error = "The development credentials file is missing or oversized.";
            return {};
        }
        const auto document = Decode(file.loadFileAsString().toStdString());
        if (!document) { error = "Invalid development credentials document."; return {}; }
        for (const auto& entry : document->getDynamicObject()->getProperties()) {
            const auto name = entry.name.toString();
            const auto secret = Text(Get(entry.value, "secret"), 128);
            const auto move = Get(entry.value, "move"), request = Get(entry.value, "request");
            const bool hasRoles = ExactFields(entry.value, {"secret", "move", "request", "roles"});
            int permissions = 0;
            bool rolesValid = true;
            if (hasRoles) {
                const auto roles = Get(entry.value, "roles");
                rolesValid = roles.isArray();
                if (rolesValid)
                    for (const auto& role : *roles.getArray()) {
                        const auto text = role.toString();
                        if (text == "architect") permissions |= permissionArchitect;
                        else if (text == "admin") permissions |= permissionAdmin;
                        else if (text == "moderator") permissions |= permissionModerator;
                        else if (text == "owner") permissions |= allPermissions;
                        else rolesValid = false;
                    }
            }
            if (!Identifier(name) || !(hasRoles || ExactFields(entry.value, {"secret", "move", "request"}))
                || !rolesValid
                || !secret || secret->getNumBytesAsUTF8() < 24 || !move.isBool() || !request.isBool()
                || accounts.size() >= maximumPlayers) {
                error = "Invalid development player configuration.";
                return {};
            }
            accounts.emplace(name, Account{*secret, {name, static_cast<bool>(move), static_cast<bool>(request), permissions}});
        }
        if (accounts.empty() && !shared) { error = "No development players were configured."; return {}; }
    }
    return [accounts = std::move(accounts), access = std::move(access)](const auto& challenge, const auto& world,
                                           const auto& claim, const auto& response) -> std::optional<Identity> {
        if (access != nullptr && access->Banned(claim)) return {};
        const auto account = accounts.find(claim);
        auto secret = juce::String("unused-identity-verification-key");
        bool known = account != accounts.end(); // an account's name is reserved: it always needs that account's secret
        bool guest = false;
        if (known) secret = account->second.secret;
        else if (access != nullptr) {
            const auto settings = access->Get();
            guest = settings.join != ServerAccess::Join::accounts;
            if (guest) secret = JoinSecret(settings.join == ServerAccess::Join::password ? settings.password : juce::String{});
        }
        const bool verified = VerifyProof(MakeProof(secret, challenge, world, claim), response);
        if (!verified) return {};
        if (known) return account->second.identity;
        if (guest) return Identity{claim, true, true, 0};
        return {};
    };
}

Authenticate TicketIdentities(juce::String key, std::shared_ptr<ServerAccess> access)
{
    return [key = std::move(key), access = std::move(access)](const auto& challenge, const auto& world,
                                                             const auto& claim, const auto& response) -> std::optional<Identity> {
        if (key.isEmpty() || (access != nullptr && access->Banned(claim))) return {};
        for (int permissions = 0; permissions <= allPermissions; ++permissions)
            if (VerifyProof(MakeProof(WorldTicket(key, claim, permissions), challenge, world, claim), response))
                return Identity{claim, true, true, permissions};
        return {};
    };
}

WorldSession::WorldSession(engine::World& world, physics::PhysicsWorld& physics, frust::EngineFrustHost& frust,
                           runtime::RuntimeWorldRunner& runner, GameplayStore& store, SessionPolicy policy)
    : world_(world), physics_(physics), frust_(frust), runner_(runner), store_(store), policy_(std::move(policy))
{
    policy_.capacity = std::clamp(policy_.capacity, 1, maximumConnections);
    physics_.SetWaterSource(&water::CollectWaterBodies);
    policy_.maximumRequestBytes = std::min(policy_.maximumRequestBytes, maximumPacketBytes);
    policy_.integrity.limit = std::max(0.0, policy_.integrity.limit);
    policy_.integrity.decayPerSecond = std::max(0.0, policy_.integrity.decayPerSecond);
    integrity_ = IntegrityMonitor(policy_.integrity);
    {
        auto limits = zones_.Limits();
        limits.rebaseZoneZero = true; // every player's zone, including the first, follows them
        zones_.SetLimits(limits);
        zones_.SetShiftHook([this](engine::World& w, std::uint32_t zone, const engine::FrameShift& shift) { physics_.ApplyZoneShift(w, zone, shift); vegetationRebuild_ = true; });
        zones_.SetCreatedHook([this](std::uint32_t zone, const engine::SpatialBody* body) {
            physics_.SetZoneGravity(world_, zone, body != nullptr ? static_cast<float>(body->surfaceGravity) : 9.81f);
        });
        zones_.SetMoveHook([this](engine::World& w, entt::entity e, std::uint32_t from, std::uint32_t to, const engine::FrameShift& shift) {
            return physics_.MoveEntityToZone(w, e, from, to, shift);
        });
        // Radial gravity: up at any point of a zone that stands on a spatial body is away from the body's centre there.
        physics_.SetUpField([this](std::uint32_t zone, engine::Vec3 local, engine::Vec3& up) {
            const auto* body = zones_.BodyOfZone(zone);
            if (body == nullptr) return false;
            const auto& frame = zones_.FrameOf(zone);
            up = frame.ToLocalDirection(body->UpAt(frame.ToWorldPoint(local)));
            return true;
        });
    }
    frust_.setZoneBindings({
        [this](std::int64_t id, double x, double y, double z, double extent, double gravity) {
            const auto finite = [](double v) { return std::isfinite(v); };
            if (id < 0 || !finite(x) || !finite(y) || !finite(z) || !finite(extent) || !finite(gravity) || extent <= 0.0 || gravity < 0.0 || gravity > 1000.0)
                return false;
            zones_.AddBody({id, {x, y, z}, {}, extent, gravity});
            return true;
        },
        [this](double x, double y, double z) {
            const auto* body = zones_.BodyAt({x, y, z});
            return body != nullptr ? body->id : std::int64_t{-1};
        },
        [this](const std::string& id, std::int64_t axis) {
            const auto position = PlayerAbsolute(juce::String(id));
            return position ? (axis == 0 ? position->x : axis == 1 ? position->y : position->z) : 0.0;
        }
    });
    frust_.setGameplayBindings({
        [this] { return store_.Settings().worldId.toStdString(); },
        [this] { return currentPlayer_.toStdString(); },
        [this] { return currentRequest_.toStdString(); },
        [this] { return currentTarget_.toStdString(); },
        [this](const auto& key) { return GetApplication(juce::String(key)); },
        [this](const auto& key, auto value, auto publish) { return SetApplication(juce::String(key), value, publish); },
        [this](const auto& name, const auto& target) {
            for (auto& [id, client] : clients_) {
                (void)id;
                if (currentPlayer_.isEmpty() || currentPlayer_ != client.identity.playerId) continue;
                if (!client.identity.mayRequest || !Identifier(juce::String(name)) || !Identifier(juce::String(target), 128)
                    || client.requests.size() >= maximumRequestsPerTick) return false;
                client.requests.push_back({juce::String(name), juce::String(target), 0});
                return true;
            }
            return false;
        }
    });
    frust_.setPlayerBindings({
        [this](const std::string& player) {
            const juce::String id(player);
            if (!id.isEmpty() && !players_.contains(id)) return false;
            currentPlayer_ = id; // restored when the request's dispatch ends
            return true;
        },
        [this] {
            std::vector<std::string> ids;
            for (const auto& [id, player] : players_) { (void)player; ids.push_back(id.toStdString()); }
            return ids;
        },
        [this](const std::string& player) -> std::int64_t {
            const auto found = players_.find(juce::String(player));
            if (found == players_.end() || found->second.entityId.isEmpty()) return -1;
            std::lock_guard lock(world_.RegistryMutex());
            return Handle(Find(world_.Registry(), found->second.entityId));
        },
        [this](const std::string& player) {
            return std::any_of(clients_.begin(), clients_.end(), [&](const auto& entry) {
                return entry.first != 0 && entry.second.identity.playerId == juce::String(player);
            });
        },
        [this](const std::string& player, double x, double y, double z) {
            const auto found = players_.find(juce::String(player));
            if (found == players_.end() || found->second.entityId.isEmpty()) return false;
            std::int64_t body = -1;
            {
                std::lock_guard lock(world_.RegistryMutex());
                body = Handle(Find(world_.Registry(), found->second.entityId));
            }
            return body >= 0 && physics_.TeleportWithClearance(world_, body,
                {static_cast<float>(x), static_cast<float>(y), static_cast<float>(z)});
        },
        [this](const std::string& player, const std::string& kind, std::int64_t weight, const std::string& detail) {
            return FlagPlayer(juce::String(player), juce::String(kind), static_cast<int>(std::clamp<std::int64_t>(weight, 0, IntegrityMonitor::maximumWeight)),
                              juce::String::fromUTF8(detail.c_str()));
        },
        [this](const std::string& player) -> std::int64_t {
            return static_cast<std::int64_t>(std::lround(integrity_.Score(juce::String(player), Seconds())));
        },
        [this](const std::string& player, const std::string& reason) { return RemovePlayer(juce::String(player), juce::String(reason)); },
        [this](const std::string& player) -> std::int64_t {
            for (const auto& [connection, client] : clients_)
                if (client.identity.playerId == juce::String(player)) return client.identity.permissions;
            return 0;
        }
    });
    frust_.setItemBindings({&items_, [this](const std::string& player, const std::string& container, bool open) {
        return SetContainerAccess(juce::String::fromUTF8(player.c_str()), juce::String::fromUTF8(container.c_str()), open);
    }});
    frust_.setLedgerBindings({&ledger_, &currencies_, [this](const std::string& player, const std::string& account, bool open) {
        return SetLedgerAccess(juce::String::fromUTF8(player.c_str()), juce::String::fromUTF8(account.c_str()), open);
    }});
    frust_.setKeyedBindings({
        [this](const auto& key, auto kind, auto&& bytes, auto publish) { return WriteKeyed(juce::String(key), kind, std::move(bytes), publish); },
        [this](const auto& key, auto kind, auto* out, auto capacity) { return ReadKeyed(juce::String(key), kind, out, capacity); },
        [this](const auto& key) { return KeyedLength(juce::String(key)); },
        [this](const auto& key) { return EraseKeyed(juce::String(key)); }
    });
    frust_.setArgumentBindings({
        [this]() -> std::int64_t { return currentArguments_ ? static_cast<std::int64_t>(currentArguments_->size()) : 0; },
        [this](auto index) -> std::int64_t { const auto* a = CurrentArgument(index); return a ? static_cast<std::int64_t>(a->kind) : -1; },
        [this](auto index) -> std::int64_t { const auto* a = CurrentArgument(index); return a && a->kind == Argument::Kind::integer ? a->integer : 0; },
        [this](auto index) -> double {
            const auto* a = CurrentArgument(index);
            if (a == nullptr) return 0.0;
            return a->kind == Argument::Kind::number ? a->number : a->kind == Argument::Kind::integer ? static_cast<double>(a->integer) : 0.0;
        },
        [this](auto index) { const auto* a = CurrentArgument(index); return a && a->kind == Argument::Kind::boolean && a->boolean; },
        [this](auto index) { const auto* a = CurrentArgument(index); return a && a->kind == Argument::Kind::text ? a->text : std::string{}; },
        [this](auto index) -> std::int64_t {
            const auto* a = CurrentArgument(index);
            if (a == nullptr) return -1;
            switch (a->kind) {
            case Argument::Kind::text: return static_cast<std::int64_t>(a->text.size());
            case Argument::Kind::floats: return static_cast<std::int64_t>(a->floats.size());
            case Argument::Kind::integers: return static_cast<std::int64_t>(a->integers.size());
            default: return -1;
            }
        },
        [this](auto index, auto kind, std::uint8_t* out, auto capacity) -> std::int64_t {
            const auto* a = CurrentArgument(index);
            if (a == nullptr || capacity < 0) return -1;
            const auto copy = [&](const auto& values) -> std::int64_t {
                const auto count = std::min<std::int64_t>(capacity, static_cast<std::int64_t>(values.size()));
                if (out != nullptr && count > 0) std::memcpy(out, values.data(), static_cast<std::size_t>(count) * sizeof(values[0]));
                return static_cast<std::int64_t>(values.size());
            };
            if (kind == 4 && a->kind == Argument::Kind::floats) return copy(a->floats);
            if (kind == 5 && a->kind == Argument::Kind::integers) return copy(a->integers);
            return -1;
        }
    });
    if (policy_.spatial.edgeMeters != 0.0)
        spatial_ = std::make_unique<SpatialWorld>(world_, physics_, zones_, store_, policy_.spatial);
    BindSpatial();
    BindTerrain();
    BindVegetation();
    BindEvents();
}

WorldSession::~WorldSession()
{
    (void)Stop();
    frust_.setGameplayBindings({});
    frust_.setKeyedBindings({});
    frust_.setItemBindings({});
    frust_.setLedgerBindings({});
    frust_.setArgumentBindings({});
    frust_.setObjectBindings({});
    frust_.setSpatialBindings({});
    frust_.setTerrainBindings({});
    frust_.setVegetationBindings({});
    frust_.setEventBindings({});
}

const Argument* WorldSession::CurrentArgument(std::int64_t index) const
{
    if (currentArguments_ == nullptr || index < 0 || index >= static_cast<std::int64_t>(currentArguments_->size())) return nullptr;
    return &(*currentArguments_)[static_cast<std::size_t>(index)];
}

bool WorldSession::Start(runtime::RuntimeGameSource source, project::SceneDocumentInfo scene, juce::ValueTree state,
                         const std::function<bool(juce::String&)>& prepareHost)
{
    if (runner_.IsPlaying()) return false;
    error_.clear();
    spatialDiagnostic_.clear();
    missingSpatialLogged_.clear();
    terrain_.reset();
    objects_ = {};
    if (source.readObjectDefinitions && !source.readObjectDefinitions(objects_, error_)) return false;
    if (!LoadItemContent(source)) return false;
    terrainEdits_.clear();
    terrainStale_.clear();
    vr_=source.game.vr;
    Checkpoint restored;
    if (!store_.Open(error_) || !store_.Restore(restored, error_)) return false;
    if (restored.state.isValid()) {
        if (restored.game != source.game.id) {
            error_ = "The checkpoint belongs to a different authored game.";
            return false;
        }
        if (restored.scene != scene.id) {
            const auto found = std::find_if(source.game.scenes.begin(), source.game.scenes.end(),
                [&](const auto& candidate) { return candidate.id == restored.scene; });
            if (found == source.game.scenes.end()) {
                error_ = "The checkpoint scene is missing from the authored game.";
                return false;
            }
            scene = *found;
        }
        state = restored.state;
    }

    players_ = std::move(restored.players);
    persistent_ = std::move(restored.application);
    published_.clear();
    publishedArrays_.clear();
    publishedIntArrays_.clear();
    publishedTexts_.clear();
    keyed_ = std::move(restored.keyed);
    dirtyKeyed_.clear();
    erasedKeyed_.clear();
    keyedBytes_ = 0;
    for (const auto& [key, array] : keyed_) keyedBytes_ += array.bytes.size();
    RestoreItems();
    RestoreVegetation();
    RestoreLedger();
    auto readAuthored = std::move(source.readScene);
    source.readScene = [this, readAuthored](const auto& target, auto& document, auto& error) {
        if (!store_.ReadScene(target.id, document, error)) return false;
        if (!document.isValid() && readAuthored && !readAuthored(target, document, error)) return false;
        if (!document.isValid()) document = juce::ValueTree("CreationEngineScene");
        fetchedScene_ = document;
        return true;
    };
    if (spatial_) {
        if (!state.isValid() && !source.readScene(scene, state, error_)) return false;
        if (!spatial_->PrepareScene(scene.id, state, error_)) return false;
    } else if (state.getChildWithName("SpatialDirectory").isValid()) {
        error_ = "Configure spatial addressing before opening this gameplay world.";
        return false;
    }
    runner_.SetPreloadAllBehaviors(spatial_ != nullptr); // regions stream in during play; compile behaviors before the first tick
    const auto loadState = state;
    if (!runner_.Start(std::move(source), std::move(scene), std::move(state), [&](juce::String& error) {
        AssignIdentities();
        PlaceRestoredEntities();
        RestoreBodyMotion(loadState.isValid() ? loadState : fetchedScene_);
        return !prepareHost || prepareHost(error);
    }, restored.tick)) {
        error_ = runner_.LastError();
        return false;
    }
    lastCheckpointTick_ = world_.CurrentTick();
    if (policy_.spawnCharacters) policy_.spawnCharacters();
    BindPlayers();
    Dispatch("on_world_started", {}, {});
    UpdateSpatial();
    return true;
}

// A restored scene carries each root entity's absolute double position; put each into the zone that position belongs to, so
// players and objects saved far from the origin come back exactly where they were.
void WorldSession::PlaceRestoredEntities()
{
    std::vector<std::pair<entt::entity, engine::DVec3>> pending;
    {
        std::lock_guard lock(world_.RegistryMutex());
        auto& registry = world_.Registry();
        for (const auto entity : registry.view<engine::WorldPosition>(entt::exclude<engine::ZoneMember>))
            pending.emplace_back(entity, registry.get<engine::WorldPosition>(entity).position);
    }
    for (const auto& [entity, position] : pending) zones_.Place(world_, entity, position);
}

// The local (in-process) client draws this registry directly, so it needs every zone shown in the zone its player stands in.
void WorldSession::PublishRenderView()
{
    const auto local = clients_.find(0);
    if (local == clients_.end() || local->second.character < 0) return;
    std::lock_guard lock(world_.RegistryMutex());
    auto& registry = world_.Registry();
    const auto entity = static_cast<entt::entity>(local->second.character);
    if (!registry.valid(entity)) return;
    const auto* member = registry.try_get<engine::ZoneMember>(entity);
    registry.ctx().insert_or_assign(zones_.BuildRenderView(member != nullptr ? member->zone : 0));
}

bool WorldSession::Stop()
{
    if (!runner_.IsPlaying()) return true;
    Dispatch("on_world_stopping", {}, {});
    for (const auto& [id, client] : clients_) {
        (void)id;
        if (client.identity.playerId.isNotEmpty())
            Dispatch("on_player_left", client.identity.playerId, players_.at(client.identity.playerId).entityId);
    }
    if (!CheckpointNow()) return false;
    // Keyed arrays beyond one checkpoint's budget drain over further checkpoints.
    for (int pass = 0; pass < 4096 && (!dirtyKeyed_.empty() || !erasedKeyed_.empty()); ++pass)
        if (!CheckpointNow()) return false;
    for (auto& [id, client] : clients_) {
        (void)client;
        if (id != 0) {
            Send(id, Lane::control, Object({{"type", "closing"}}));
            transport_.Disconnect(id, true, CloseReason::worldClosing);
        }
    }
    transport_.Flush();
    clients_.clear();
    ReleaseVegetationBodies();
    frust_.cancelGameJobs();
    fieldJobs_.clear();
    geometryRequested_.clear();
    held_.clear();
    cellWires_.clear();
    scene::EngineSceneSerializer::releaseReplicationEncodings();
    runner_.Stop();
    if (spatial_) spatial_->Reset();
    terrain_.reset();
    terrainEdits_.clear();
    terrainStale_.clear();
    return true;
}

bool WorldSession::CheckpointNow()
{
    if (!runner_.IsPlaying()) return false;
    const auto began = Clock::now();
    const auto since = [](Clock::time_point from) { return std::chrono::duration<double, std::milli>(Clock::now() - from).count(); };
    AssignIdentities();
    ce::gameplay::Checkpoint checkpoint{runner_.Game().id, runner_.Scene().id, world_.CurrentTick(),
        Snapshot(scene::SceneWriteMode::persistent), players_, persistent_, {}};
    CheckpointTiming timing;
    timing.snapshot = since(began);
    error_.clear();
    StoreItems();
    StoreVegetation();
    StoreLedger();
    TakeKeyedForCheckpoint(checkpoint);
    const auto regionsBegan = Clock::now();
    if (spatial_ && !spatial_->PrepareCheckpoint(checkpoint.state, checkpoint.regions, error_)) return false;
    timing.regions = since(regionsBegan);
    const auto commitBegan = Clock::now();
    if (!store_.Commit(checkpoint, error_)) return false;
    timing.commit = since(commitBegan);
    timing.total = since(began);
    timing.slowest = std::max(checkpointTiming_.slowest, timing.total);
    checkpointTiming_ = timing;
    for (const auto& [key, array] : checkpoint.keyed) dirtyKeyed_.erase(key);
    for (const auto& key : checkpoint.erased) erasedKeyed_.erase(key);
    if (spatial_) spatial_->CheckpointCommitted(checkpoint.regions);
    lastCheckpointTick_ = checkpoint.tick;
    ++checkpoints_;
    return true;
}

bool WorldSession::Listen(const juce::String& address, int port, juce::String& error)
{
    if (!policy_.authenticate) { error = "A remote session requires gameplay authentication."; return false; }
    return transport_.Listen(address, port, std::min(maximumConnections, policy_.capacity + 4), error);
}

void WorldSession::Pump()
{
    transport_.Pump([this](const auto& event) { Event(event); });
    const auto now = Clock::now();
    for (auto& [id, client] : clients_)
        if (!client.closeRequested && client.identity.playerId.isEmpty() && now >= client.admissionDeadline)
            Deny(id, client, "admission_timeout");
    if (policy_.banned)
        for (auto& [id, client] : clients_)
            if (!client.closeRequested && client.identity.playerId.isNotEmpty() && policy_.banned(client.identity.playerId))
                Deny(id, client, "banned");
    if (runner_.IsPlaying()) Publish(true);
    transport_.Flush();
}

void WorldSession::Event(const Transport::Event& event)
{
    if (event.kind == Transport::Event::Kind::connected) {
        auto& client = clients_[event.connection];
        juce::Logger::writeToLog("[net] connection " + juce::String(static_cast<juce::int64>(event.connection)) + " opened");
        if (!runner_.IsPlaying()) { Deny(event.connection, client, "world_unavailable"); return; }
        client.challenge = juce::Uuid().toString();
        client.admissionDeadline = Clock::now() + admissionTimeout;
        auto challenge=Object({{"type","challenge"},{"version",protocolVersion},
            {"world",store_.Settings().worldId},{"challenge",client.challenge}});
        if (policy_.game) Put(challenge,"game",policy_.game.Encode());
        Send(event.connection,Lane::control,challenge);
        return;
    }
    const auto found = clients_.find(event.connection);
    if (found == clients_.end()) return;
    auto& client = found->second;
    if (event.kind == Transport::Event::Kind::disconnected) {
        juce::Logger::writeToLog("[net] connection " + juce::String(static_cast<juce::int64>(event.connection)) + " closed"
            + (client.identity.playerId.isEmpty() ? juce::String(" (not admitted)") : " (player " + client.identity.playerId + ")")
            + "; " + event.detail + "; " + (client.awaitingLoad ? "awaiting load" : "loaded"));
        Leave(client);
        clients_.erase(found);
        return;
    }
    if (client.closeRequested) return;

    const auto now = Clock::now();
    if (now - client.lastBudgetReset >= std::chrono::seconds(1)) {
        client.lastBudgetReset = now;
        client.budget = 0;
    }
    // Every message is small except a request, whose typed arguments may use the configured request size.
    constexpr std::size_t ordinaryMessageBytes = 2048;
    if (++client.budget > 100 || event.bytes.size() > std::max(ordinaryMessageBytes, policy_.maximumRequestBytes)) {
        Flag(client, "message_flood", 25, juce::String(static_cast<int>(event.bytes.size())) + " bytes, message " + juce::String(client.budget) + " this second");
        Deny(event.connection, client, "message_budget");
        return;
    }
    const auto message = Decode(event.bytes);
    if (event.bytes.size() > ordinaryMessageBytes
        && !(message && event.lane == Lane::control && Get(*message, "type") == juce::var("request"))) {
        Flag(client, "message_oversized", 25, juce::String(static_cast<int>(event.bytes.size())) + " bytes");
        Deny(event.connection, client, "message_budget");
        return;
    }
    if (!message) { Flag(client, "malformed", 25); Deny(event.connection, client, "malformed"); return; }
    Receive(event.connection, client, event.lane, *message);
}

void WorldSession::Receive(ConnectionId id, Client& client, Lane lane, const Message& message)
{
    const auto type = Get(message, "type").toString();
    if (client.identity.playerId.isEmpty()) {
        const auto expected=policy_.game
            ? ExactFields(message,{"type","version","player","proof","game"})
            : ExactFields(message,{"type","version","player","proof"});
        if (lane != Lane::control || type != "hello" || !expected) {
            Deny(id, client, "admission_required");
            return;
        }
        if (!Integer(Get(message, "version"), protocolVersion, protocolVersion)) {
            Deny(id, client, "incompatible_version");
            return;
        }
        if (policy_.game && !policy_.game.Matches(Get(message,"game"))) {
            juce::Logger::writeToLog("Refused a client: "+policy_.game.Mismatch(Get(message,"game")));
            Deny(id,client,"incompatible_game_content");
            return;
        }
        const auto claim = Text(Get(message, "player"), 64), proof = Text(Get(message, "proof"), 64);
        if (!claim || !proof || !Identifier(*claim) || Clock::now() >= client.admissionDeadline) {
            Deny(id, client, "invalid_identity");
            return;
        }
        const auto identity = policy_.authenticate(std::exchange(client.challenge, {}), store_.Settings().worldId, *claim, *proof);
        if (!identity || !Identifier(identity->playerId)) {
            // The claimed name is a validated identifier; the proof and any secret are never logged.
            juce::Logger::writeToLog("[net] authentication failed for claimed player '" + *claim + "'");
            Deny(id, client, "invalid_identity");
            return;
        }
        const auto welcome = [&] {
            Send(id, Lane::control, Object({{"type", "welcome"}, {"version", protocolVersion},
                {"player", client.identity.playerId}, {"world", store_.Settings().worldId},
                {"speed", static_cast<double>(policy_.movementSpeed)}, {"step", static_cast<double>(runner_.StepSeconds())}}));
        };
        if (!Admit(client, *identity, welcome)) { Deny(id, client, "admission_rejected"); return; }
        return;
    }

    if (ReadVrInput(id,client,lane,message)) return;
    if (ReadItemRequest(id,client,lane,message)) return;

    if (type == "input" && lane == Lane::state && ExactFields(message, {"type", "seq", "base", "x", "z", "jump"})) {
        const auto seq = Integer(Get(message, "seq"), 1, maximumSequence);
        const auto x = Integer(Get(message, "x"), -1000, 1000), z = Integer(Get(message, "z"), -1000, 1000);
        const auto jump = Get(message, "jump");
        const auto base = Integer(Get(message, "base"), 0, std::numeric_limits<std::int64_t>::max() / 1024);
        if (!seq || !base || !x || !z || !jump.isBool() || !client.identity.mayMove) {
            ++rejected_;
            Flag(client, client.identity.mayMove ? "input_invalid" : "input_not_permitted", 10);
            return;
        }
        // A client restores a state before it next sends input, so an input naming the newest state it was sent shows it has
        // loaded. Inputs already in flight when that state was sent name an older one.
        if (client.awaitingLoad && *base >= client.loadBaseline) {
            client.awaitingLoad = false;
            transport_.SetSilenceLimit(id, defaultSilenceLimitMs);
            juce::Logger::writeToLog("[net] player " + client.identity.playerId + " finished loading the scene");
        }
        if (*seq <= client.inputSequence) return;
        client.inputSequence = *seq;
        client.lastInput = Clock::now();
        client.input = {static_cast<int>(*x), static_cast<int>(*z), static_cast<bool>(jump)};
        return;
    }
    const bool plainRequest = ExactFields(message, {"type", "seq", "name", "target"});
    if (type == "request" && lane == Lane::control && (plainRequest || ExactFields(message, {"type", "seq", "name", "target", "args"}))) {
        const auto seq = Integer(Get(message, "seq"), 1, maximumSequence);
        const auto name = Text(Get(message, "name"), 64), target = Text(Get(message, "target"), 128);
        if (seq && *seq <= client.requestSequence) return;
        if (seq) client.requestSequence = *seq;
        // Structure, types and size are checked here; what the values mean is the handler's business.
        std::optional<Arguments> arguments = Arguments{};
        if (!plainRequest) arguments = DecodeArguments(Get(message, "args"), policy_.arguments);
        if (!seq || !name || !target || !Identifier(*name) || !Identifier(*target, 128) || !arguments
            || !client.identity.mayRequest || client.requests.size() >= maximumRequestsPerTick) {
            ++rejected_;
            if (client.requests.size() >= maximumRequestsPerTick) Flag(client, "request_flood", 5, name.value_or(juce::String{}));
            else Flag(client, client.identity.mayRequest ? "request_invalid" : "request_not_permitted", 10, name.value_or(juce::String{}));
            if (seq) Send(id, Lane::control, Object({{"type", "result"}, {"seq", juce::var(static_cast<juce::int64>(*seq))}, {"ok", false}}));
            return;
        }
        client.requests.push_back({*name, *target, *seq, std::move(*arguments), true});
        return;
    }
    if (type == "resync" && lane == Lane::control && ExactFields(message, {"type"})) {
        const auto now = Clock::now();
        if (now - client.lastResync >= std::chrono::seconds(1)) {
            client.lastResync = now;
            client.synchronize = true;
        } else {
            ++rejected_;
            Flag(client, "resync_flood", 5);
        }
        return;
    }
    if (type == "leave" && lane == Lane::control && ExactFields(message, {"type"})) {
        Leave(client);
        client.closeRequested = true;
        transport_.Disconnect(id, true, CloseReason::leaving);
        return;
    }
    Flag(client, "invalid_message", 25, type.substring(0, 32));
    Deny(id, client, "invalid_message");
}

double WorldSession::Seconds() const
{
    return std::chrono::duration<double>(Clock::now() - epoch_).count();
}

void WorldSession::Flag(const Client& client, const char* kind, int weight, const juce::String& detail)
{
    integrity_.Record(client.identity.playerId, kind, weight, detail, world_.CurrentTick(), Seconds(), !reportingIncidents_);
}

bool WorldSession::FlagPlayer(const juce::String& player, const juce::String& kind, int weight, const juce::String& detail)
{
    if (!players_.contains(player) || !Identifier(kind, 48)) return false;
    integrity_.Record(player, kind, weight, detail, world_.CurrentTick(), Seconds(), !reportingIncidents_);
    return true;
}

bool WorldSession::RemovePlayer(const juce::String& player, const juce::String& reason)
{
    const bool online = std::any_of(clients_.begin(), clients_.end(), [&](const auto& entry) {
        return entry.first != 0 && !entry.second.closeRequested && entry.second.identity.playerId == player;
    });
    if (!online) return false;   // the host's own player (connection 0) is never removed
    removals_[player] = Identifier(reason, 64) ? reason : juce::String("removed_by_game");
    return true;
}

void WorldSession::ProcessIntegrity()
{
    const auto now = Seconds();
    // The game hears of each incident once (on_implausible): the player, the kind (engine_gameplay_request_name), the detail
    // (engine_gameplay_target_id), and arguments 0 the weight and 1 the player's score after it.
    if (const auto incidents = integrity_.TakePending(); !incidents.empty()) {
        const juce::ScopedValueSetter reporting(reportingIncidents_, true);
        for (const auto& incident : incidents) {
            const auto player = players_.find(incident.player);
            const Arguments arguments{Argument::Integer(incident.weight), Argument::Integer(std::llround(incident.score))};
            Dispatch("on_implausible", incident.player, player == players_.end() ? juce::String{} : player->second.entityId,
                     incident.kind, incident.detail, &arguments);
        }
    }
    for (const auto& [id, client] : clients_)
        if (id != 0 && !client.closeRequested && client.identity.playerId.isNotEmpty() && !removals_.contains(client.identity.playerId)
            && integrity_.OverLimit(client.identity.playerId, now))
            removals_[client.identity.playerId] = "implausible_behaviour";
    for (const auto& [player, reason] : std::exchange(removals_, {}))
        for (auto& [id, client] : clients_) {
            if (id == 0 || client.closeRequested || client.identity.playerId != player) continue;
            integrity_.NoteRemoved(player, reason, now);
            juce::Logger::writeToLog("Removed player " + player + " (" + reason + ", suspicion "
                                     + juce::String(integrity_.Score(player, now), 1) + ").");
            Deny(id, client, reason.toRawUTF8());
        }
}

void WorldSession::Deny(ConnectionId id, Client& client, const char* reason)
{
    ++rejected_;
    juce::Logger::writeToLog("[net] connection " + juce::String(static_cast<juce::int64>(id)) + " rejected: " + reason
        + (client.identity.playerId.isEmpty() ? juce::String() : " (player " + client.identity.playerId + ")"));
    Leave(client);
    client.closeRequested = true;
    Send(id, Lane::control, Object({{"type", "rejected"}, {"reason", reason}}));
    transport_.Disconnect(id, true, CloseReason::denied);
}

bool WorldSession::Admit(Client& client, Identity identity, const std::function<void()>& admitted)
{
    int active = 0;
    for (const auto& [id, other] : clients_) {
        (void)id;
        if (other.identity.playerId.isEmpty()) continue;
        if (other.identity.playerId == identity.playerId) return false;
        ++active;
    }
    if (active >= policy_.capacity) return false;
    const auto retained = players_.find(identity.playerId);
    if (retained == players_.end()) {
        if (players_.size() >= maximumPlayers) return false;
        auto slots = FindSlots(world_);
        PlayerState player;
        const auto pick = [&] {
            for (const auto& [slot, entity] : slots) {
                if (std::none_of(players_.begin(), players_.end(), [&](const auto& entry) { return entry.second.slotId == slot; })) {
                    player = {entity, slot};
                    return;
                }
            }
        };
        pick();
        if (player.slotId.isEmpty() && policy_.provisionSlot) {
            for (int n = 1; n <= maximumPlayers + 1 && player.slotId.isEmpty(); ++n) {
                const auto slot = "player-" + juce::String(n);
                if (slots.count(slot)) continue;
                if (policy_.provisionSlot(slot)) { slots = FindSlots(world_); pick(); }
                break;
            }
        }
        if (player.slotId.isEmpty() && !slots.empty()) return false;
        players_.emplace(identity.playerId, std::move(player));
        if (!CheckpointNow()) {
            players_.erase(identity.playerId);
            return false;
        }
    }
    client.identity = std::move(identity);
    client.lastInput = Clock::now();
    CreateController(client);
    UpdateSpatial();
    if (admitted) admitted();
    Dispatch("on_player_joined", client.identity.playerId, players_.at(client.identity.playerId).entityId);
    {
        int admittedNow = 0;
        for (const auto& [otherId, other] : clients_) { (void)otherId; if (!other.identity.playerId.isEmpty()) ++admittedNow; }
        const auto& state = players_.at(client.identity.playerId);
        juce::Logger::writeToLog("[net] player " + client.identity.playerId + " admitted: entity "
            + (state.entityId.isEmpty() ? juce::String("(none)") : state.entityId) + ", slot "
            + (state.slotId.isEmpty() ? juce::String("(none)") : state.slotId) + ", " + juce::String(admittedNow) + " connected");
    }
    return true;
}

void WorldSession::Leave(Client& client)
{
    if (client.identity.playerId.isEmpty()) return;
    const auto player = client.identity.playerId;
    juce::Logger::writeToLog("[net] player " + player + " left the session");
    Dispatch("on_player_left", player, players_.at(player).entityId);
    if (client.character >= 0) {
        std::lock_guard lock(world_.RegistryMutex());
        auto& registry = world_.Registry();
        const auto entity = static_cast<entt::entity>(client.character);
        if (registry.valid(entity)) registry.remove<physics::CharacterControllerTag>(entity);
    }
    client.character = -1;
    client.jumping = false;
    client.identity = {};
    client.input = {};
    client.requests.clear();
    client.vrRequests.clear();
    client.itemRequests.clear();
    client.held={};
    client.selected={};
    client.tracking={};
    client.spatialOutput.clear();
}

bool WorldSession::AdmitLocal()
{
    if (!runner_.IsPlaying() || clients_.contains(0)) return false;
    auto [local, inserted] = clients_.try_emplace(0);
    (void)inserted;
    if (Admit(local->second, {"local", true, true})) {
        UpdateSpatial(true);
        return true;
    }
    clients_.erase(local);
    return false;
}

bool WorldSession::SubmitLocal(Input input)
{
    const auto found = clients_.find(0);
    if (found == clients_.end() || std::abs(static_cast<long long>(input.x)) > 1000
        || std::abs(static_cast<long long>(input.z)) > 1000) return false;
    found->second.input = input;
    found->second.lastInput = Clock::now();
    return true;
}

bool WorldSession::SubmitLocalRequest(const juce::String& name, const juce::String& entity, Arguments arguments)
{
    const auto found = clients_.find(0);
    // The local authority applies the same limits a remote request meets.
    if (found == clients_.end() || !Identifier(name) || !Identifier(entity, 128)
        || found->second.requests.size() >= maximumRequestsPerTick
        || (!arguments.empty() && !DecodeArguments(EncodeArguments(arguments), policy_.arguments))) return false;
    found->second.requests.push_back({name, entity, 0, std::move(arguments), true});
    return true;
}

juce::String WorldSession::LocalEntity() const
{
    const auto local = players_.find("local");
    return local == players_.end() ? juce::String{} : local->second.entityId;
}

std::int64_t WorldSession::LocalHandle() const
{
    const auto id = LocalEntity();
    std::lock_guard lock(world_.RegistryMutex());
    return Handle(Find(world_.Registry(), id));
}

void WorldSession::CreateController(Client& client)
{
    client.character = -1;
    const auto& bound = players_.at(client.identity.playerId).entityId;
    entt::entity handle = entt::null;
    float radius = 0.3f, halfHeight = 0.9f;
    {
        std::lock_guard lock(world_.RegistryMutex());
        const auto& registry = world_.Registry();
        handle = Find(registry, bound);
        if (handle == entt::null) return;
        const auto* character = registry.try_get<scene::CharacterInstanceRef>(handle);
        if (character == nullptr || !registry.all_of<engine::Transform>(handle)) return;
        const auto* body = registry.try_get<physics::RigidBodyComponent>(handle);
        if (body != nullptr && body->motionType == physics::MotionType::Dynamic) return;
        const auto size = [&](const char* key, float fallback) {
            const auto value = static_cast<float>(character->state.getWithDefault(key, fallback));
            return std::isfinite(value) ? std::clamp(value, 0.05f, 5.0f) : fallback;
        };
        radius = size("capsuleRadiusMeters", radius);
        halfHeight = size("capsuleHalfHeightMeters", halfHeight);
    }
    {
        // A controlled character anchors a zone: it is placed by absolute position, and its zone follows it as it moves.
        std::lock_guard lock(world_.RegistryMutex());
        auto& registry = world_.Registry();
        auto absolute = engine::ZoneManager::PositionOf(zones_, registry, handle);
        // Terrain edits can bury a spawn point or a saved position, and a capsule inside the ground can never move. Lift
        // it to the first gap above with room to stand.
        if (terrain_) absolute.y = StandableHeight(*terrain_, absolute, radius + halfHeight);
        if (!zones_.PlaceLocked(registry, handle, absolute)) return;
        registry.emplace_or_replace<engine::ZoneAnchor>(handle);
    }
    if (physics_.CreateCharacter(world_, Handle(handle), radius, halfHeight))
        client.character = Handle(handle);
}

void WorldSession::Dispatch(const char* event, const juce::String& player, const juce::String& entity,
                            const juce::String& name, const juce::String& target, const Arguments* arguments)
{
    entt::entity handle = entt::null;
    {
        std::lock_guard lock(world_.RegistryMutex());
        handle = Find(world_.Registry(), entity);
    }
    if (entity.isNotEmpty() && handle == entt::null) return;
    const juce::ScopedValueSetter playerContext(currentPlayer_, player);
    const juce::ScopedValueSetter requestContext(currentRequest_, name);
    const juce::ScopedValueSetter targetContext(currentTarget_, target);
    const juce::ScopedValueSetter argumentContext(currentArguments_, arguments);
    frust_.gameplayEvent(Handle(handle), event, static_cast<std::int64_t>(world_.CurrentTick()));
}

std::set<std::int64_t> WorldSession::RequestGeometry()
{
    struct Missing { juce::String id; double distance; engine::DVec3 position; };
    std::vector<Missing> missing;
    std::vector<std::pair<std::int64_t, engine::DVec3>> characters;
    const auto tick = world_.CurrentTick();
    {
        std::lock_guard lock(world_.RegistryMutex());
        const auto& registry = world_.Registry();
        for (const auto& input : characterInputs_) {
            const auto entity = static_cast<entt::entity>(static_cast<std::uint32_t>(input.handle));
            if (registry.valid(entity)) characters.emplace_back(input.handle, engine::ZoneManager::PositionOf(zones_, registry, entity));
        }
        const auto view = registry.view<const scene::ReconstructibleGeometry, const scene::InstanceId>();
        for (const auto entity : view) {
            if (view.get<const scene::ReconstructibleGeometry>(entity).ready) continue;
            const auto position = engine::ZoneManager::PositionOf(zones_, registry, entity);
            double nearest = std::numeric_limits<double>::max();
            for (const auto& [handle, at] : characters) { (void)handle; nearest = std::min(nearest, engine::Length(position - at)); }
            missing.push_back({view.get<const scene::InstanceId>(entity).value, nearest, position});
        }
    }
    geometryPending_ = missing.size();
    // Requests for entities that are no longer waiting are forgotten.
    for (auto it = geometryRequested_.begin(); it != geometryRequested_.end();)
        it = std::any_of(missing.begin(), missing.end(), [&](const Missing& m) { return m.id == it->first; }) ? std::next(it) : geometryRequested_.erase(it);
    std::set<std::int64_t> held;
    for (const auto& [handle, at] : characters)
        for (const auto& entry : missing)
            if (engine::Length(entry.position - at) <= policy_.geometryHoldRadius) { held.insert(handle); break; }
    std::sort(missing.begin(), missing.end(), [](const Missing& a, const Missing& b) { return a.distance < b.distance; });
    int budget = std::max(0, policy_.geometryRequestsPerTick);
    for (const auto& entry : missing) {
        if (budget == 0) break;
        if (fieldJobs_.contains(entry.id)) continue; // its geometry is being built
        const auto asked = geometryRequested_.find(entry.id);
        if (asked != geometryRequested_.end() && tick - asked->second < static_cast<std::uint64_t>(std::max(1, policy_.geometryRetryTicks)))
            continue;
        geometryRequested_[entry.id] = tick;
        ++geometryRequests_;
        --budget;
        Dispatch("on_geometry_needed", {}, entry.id, {}, entry.id);
    }
    return held;
}

void WorldSession::BindPlayers()
{
    const auto slots = FindSlots(world_);
    for (auto& [id, player] : players_) {
        (void)id;
        const auto found = slots.find(player.slotId);
        player.entityId = found == slots.end() ? juce::String{} : found->second;
    }
}

void WorldSession::ApplyInputs()
{
    characterInputs_.clear();
    const auto now = Clock::now();
    for (auto& [id, client] : clients_) {
        (void)id;
        if (client.identity.playerId.isEmpty()) continue;
        auto& player = players_.at(client.identity.playerId);
        auto input = now - client.lastInput < idleInputTimeout ? client.input : Input{};
        if (!client.identity.mayMove || (vr_.presentation==engine::vr::Presentation::immersive
                && (!client.tracking.headValid || now-client.trackingAt>=idleInputTimeout))) input = {};
        const float length = std::max(1000.0f, std::hypot(static_cast<float>(input.x), static_cast<float>(input.z)));
        const float vx = policy_.movementSpeed * static_cast<float>(input.x) / length;
        const float vz = policy_.movementSpeed * static_cast<float>(input.z) / length;
        if (client.character >= 0) {
            characterInputs_.push_back({client.character, vx, vz, input.jump && !client.jumping ? policy_.jumpSpeed : 0.0f});
            client.jumping = input.jump;
            continue;
        }
        entt::entity entity = entt::null;
        bool dynamic = false;
        {
            std::lock_guard lock(world_.RegistryMutex());
            auto& registry = world_.Registry();
            entity = Find(registry, player.entityId);
            if (entity != entt::null) {
                const auto* rigid = registry.try_get<physics::RigidBodyComponent>(entity);
                dynamic = rigid != nullptr && rigid->motionType == physics::MotionType::Dynamic;
                if (!dynamic && (rigid == nullptr || rigid->motionType == physics::MotionType::Kinematic)) {
                    if (auto* transform = registry.try_get<engine::Transform>(entity)) {
                        transform->position.x += vx * runner_.StepSeconds();
                        transform->position.z += vz * runner_.StepSeconds();
                    }
                }
            }
        }
        if (dynamic) {
            const auto motion = physics_.CaptureBodyMotion(world_, Handle(entity));
            physics_.SetLinearVelocity(world_, Handle(entity), vx, motion.linearY, vz);
        }
    }
    LogPlayerMovement(now);
}

// Authoritative movement diagnostics: one line when a player has moved over a metre, at most once a second per player.
void WorldSession::LogPlayerMovement(Clock::time_point now)
{
    for (auto& [id, client] : clients_) {
        (void)id;
        if (client.identity.playerId.isEmpty() || now - client.lastMoveLog < std::chrono::seconds(1)) continue;
        engine::Vec3 position{};
        {
            std::lock_guard lock(world_.RegistryMutex());
            auto& registry = world_.Registry();
            const auto entity = Find(registry, players_.at(client.identity.playerId).entityId);
            if (entity == entt::null) continue;
            const auto* transform = registry.try_get<engine::Transform>(entity);
            if (!transform) continue;
            position = transform->position;
        }
        const auto dx = position.x - client.loggedPosition.x, dy = position.y - client.loggedPosition.y, dz = position.z - client.loggedPosition.z;
        if (client.positionLogged && dx * dx + dy * dy + dz * dz < 1.0f) continue;
        client.positionLogged = true;
        client.loggedPosition = position;
        client.lastMoveLog = now;
        juce::Logger::writeToLog("[net] player " + client.identity.playerId + " at (" + juce::String(position.x, 2) + ", "
            + juce::String(position.y, 2) + ", " + juce::String(position.z, 2) + ")");
    }
}

void WorldSession::ApplyRequests()
{
    for (auto& [id, client] : clients_) {
        if (client.identity.playerId.isEmpty()) continue;
        auto requests = std::exchange(client.requests, {});
        for (const auto& request : requests) {
            const char* reason = "";
            const bool ok = ApplyRequest(client, request, reason);
            if (!ok) {
                ++rejected_;
                // A refused request a player sent (not one a plugin submitted for them) is a mild incident: reaching for what is
                // out of reach now and then is normal, doing it all the time is not.
                if (request.fromClient) Flag(client, reason, 2, request.name + " " + request.target);
            }
            if (id != 0 && request.sequence > 0)
                Send(id, Lane::control, Object({{"type", "result"}, {"seq", juce::var(static_cast<juce::int64>(request.sequence))}, {"ok", ok}}));
        }
    }
}

bool WorldSession::ApplyRequest(const Client& client, const Request& requested, const char*& reason)
{
    reason = "request_not_permitted";
    if (!client.identity.mayRequest) return false;
    // A target of "self" names the requester's own character, so a control that is not attached to one place (a wrist panel, a
    // key) can still send a request that always has a valid, in-reach target.
    Request resolved = requested;
    if (resolved.target == "self" && players_.contains(client.identity.playerId)) resolved.target = players_.at(client.identity.playerId).entityId;
    const Request& request = resolved;
    reason = "request_not_relevant";
    if (policy_.relevant && !policy_.relevant(client.identity.playerId, request.target)) return false;
    const auto& player = players_.at(client.identity.playerId);
    reason = "request_out_of_interest";
    if (spatial_) {
        const auto where = spatial_->EntityRegion(request.target);
        if (where && !spatial_->Interest(PlayerAbsolute(player.entityId)).contains(*where)) return false;
    }
    reason = "request_unknown_target";
    {
        std::lock_guard lock(world_.RegistryMutex());
        const auto& registry = world_.Registry();
        const auto from = Find(registry, player.entityId), target = Find(registry, request.target);
        if (from == entt::null || target == entt::null) return false;
        const auto* origin = registry.try_get<engine::Transform>(from);
        const auto* destination = registry.try_get<engine::Transform>(target);
        if (origin == nullptr || destination == nullptr) return false;
        const auto dx = origin->position.x - destination->position.x;
        const auto dy = origin->position.y - destination->position.y;
        const auto dz = origin->position.z - destination->position.z;
        reason = "request_out_of_reach";
        if (dx * dx + dy * dy + dz * dz > policy_.requestDistance * policy_.requestDistance) return false;
    }
    reason = "";
    Dispatch("on_gameplay_request", client.identity.playerId, request.target, request.name, request.target, &request.arguments);
    return true;
}

juce::String WorldSession::ApplicationKeyFor(const juce::String& player, const juce::String& key) const
{
    return player.isEmpty() ? "world." + key : "player." + juce::String(player.length()) + "." + player + "." + key;
}

juce::String WorldSession::ApplicationKey(const juce::String& key) const
{
    if (!Identifier(key, 64)) return {};
    return ApplicationKeyFor(currentPlayer_, key);
}

bool WorldSession::SetApplication(const juce::String& key, std::int64_t value, bool replicate)
{
    if (!Identifier(key, 64)) return false;
    if (replicate) {
        const bool exists = published_.contains(key) || publishedArrays_.contains(key) || publishedIntArrays_.contains(key) || publishedTexts_.contains(key);
        if (PublishedKeyCount() >= 128 && !exists) return false;
        publishedArrays_.erase(key);
        publishedIntArrays_.erase(key);
        publishedTexts_.erase(key);
        published_[key] = value;
        return true;
    }
    const auto scoped = ApplicationKey(key);
    if ((policy_.persistentValue && !policy_.persistentValue(key, value))
        || (persistent_.size() >= maximumPlayers && !persistent_.contains(scoped))) return false;
    persistent_[scoped] = value;
    return true;
}

std::int64_t WorldSession::GetApplication(const juce::String& key) const
{
    const auto found = persistent_.find(ApplicationKey(key));
    return found == persistent_.end() ? 0 : found->second;
}

namespace
{
constexpr std::size_t maximumPrivateElements = 256;
constexpr std::size_t maximumApplicationKeys = 128;
bool OwnerVisible(const juce::String& key) { return key.startsWith("my_"); }
} // namespace

Message WorldSession::WithPrivateState(const Message& shared, const juce::String& player) const
{
    auto result = Object();
    if (const auto* source = shared.getDynamicObject())
        for (const auto& property : source->getProperties()) result.getDynamicObject()->setProperty(property.name, property.value);
    const auto prefix = ApplicationKeyFor(player, {});
    for (auto it = keyed_.lower_bound(prefix); it != keyed_.end() && it->first.startsWith(prefix); ++it) {
        const auto key = it->first.substring(prefix.length());
        if (!OwnerVisible(key) || result.getDynamicObject()->getProperties().size() >= maximumApplicationKeys) continue;
        const auto& array = it->second;
        if (array.kind == StoredArray::text) {
            result.getDynamicObject()->setProperty(key, juce::var(juce::String::fromUTF8(reinterpret_cast<const char*>(array.bytes.data()), static_cast<int>(array.bytes.size()))));
            continue;
        }
        juce::Array<juce::var> list;
        if (array.kind == StoredArray::floats) {
            std::vector<float> values(array.Count());
            std::memcpy(values.data(), array.bytes.data(), array.bytes.size());
            for (const auto value : values) list.add(juce::var(static_cast<double>(value)));
        } else {
            std::vector<std::int64_t> values(array.Count());
            std::memcpy(values.data(), array.bytes.data(), array.bytes.size());
            for (const auto value : values) list.add(juce::var(static_cast<juce::int64>(value)));
        }
        result.getDynamicObject()->setProperty(key, juce::var(list));
    }
    return result;
}

bool WorldSession::WriteKeyed(const juce::String& key, std::int64_t kind, std::vector<std::uint8_t>&& bytes, bool publish)
{
    if (!Identifier(key, 64) || (kind != StoredArray::floats && kind != StoredArray::ints && kind != StoredArray::text)) return false;
    if (bytes.empty()) {
        if (kind != StoredArray::text) return false;
        if (publish) {
            const bool exists = published_.contains(key) || publishedArrays_.contains(key) || publishedIntArrays_.contains(key) || publishedTexts_.contains(key);
            if (!exists && PublishedKeyCount() >= maximumApplicationKeys) return false;
            published_.erase(key);
            publishedArrays_.erase(key);
            publishedIntArrays_.erase(key);
            publishedTexts_[key] = {};
            return true;
        }
        return EraseKeyed(key);
    }
    StoredArray array{kind, std::move(bytes)};
    if (array.bytes.size() % array.ElementSize() != 0) return false;

    if (publish) {
        // Replicated to every client with each state message, so small: a few hundred numbers, exact 64-bit integers, or UTF-8 text (<= 512 B).
        constexpr std::size_t maximumPublishedElements = 256;
        constexpr std::size_t maximumPublishedTextBytes = 512;
        const bool exists = published_.contains(key) || publishedArrays_.contains(key) || publishedIntArrays_.contains(key) || publishedTexts_.contains(key);
        if (!exists && PublishedKeyCount() >= maximumApplicationKeys) return false;
        if (kind == StoredArray::text) {
            if (array.bytes.size() > maximumPublishedTextBytes) return false;
            published_.erase(key);
            publishedArrays_.erase(key);
            publishedIntArrays_.erase(key);
            publishedTexts_[key] = juce::String::fromUTF8(reinterpret_cast<const char*>(array.bytes.data()), static_cast<int>(array.bytes.size()));
            return true;
        }
        if (array.Count() > maximumPublishedElements) return false;
        if (kind == StoredArray::floats) {
            std::vector<float> floats(array.Count());
            std::memcpy(floats.data(), array.bytes.data(), array.bytes.size());
            std::vector<double> values;
            values.reserve(floats.size());
            for (const float value : floats) {
                if (!std::isfinite(value)) return false;
                values.push_back(value);
            }
            published_.erase(key);
            publishedIntArrays_.erase(key);
            publishedTexts_.erase(key);
            publishedArrays_[key] = std::move(values);
            return true;
        }
        std::vector<std::int64_t> ints(array.Count());
        std::memcpy(ints.data(), array.bytes.data(), array.bytes.size());
        published_.erase(key);
        publishedArrays_.erase(key);
        publishedTexts_.erase(key);
        publishedIntArrays_[key] = std::move(ints);
        return true;
    }

    const auto scoped = ApplicationKey(key);
    if (scoped.isEmpty() || array.Count() > maximumKeyedElements) return false;
    if (OwnerVisible(key)) {
        // Replicated to the owner with every state message: small, finite, and within the client's field budget.
        if (currentPlayer_.isEmpty() || array.Count() > maximumPrivateElements) return false;
        if (array.kind == StoredArray::floats) {
            std::vector<float> values(array.Count());
            std::memcpy(values.data(), array.bytes.data(), array.bytes.size());
            for (const auto value : values) if (!std::isfinite(value)) return false;
        }
        std::size_t owned = 0;
        const auto prefix = ApplicationKeyFor(currentPlayer_, {});
        for (auto it = keyed_.lower_bound(prefix); it != keyed_.end() && it->first.startsWith(prefix); ++it)
            if (OwnerVisible(it->first.substring(prefix.length())) && it->first != scoped) ++owned;
        if (PublishedKeyCount() + owned + 1 > maximumApplicationKeys) return false;
    }
    const auto found = keyed_.find(scoped);
    const std::size_t existing = found == keyed_.end() ? 0 : found->second.bytes.size();
    if ((found == keyed_.end() && keyed_.size() >= maximumKeyedArrays)
        || keyedBytes_ - existing + array.bytes.size() > maximumKeyedBytes) return false;
    if (found != keyed_.end() && found->second.kind == array.kind && found->second.bytes == array.bytes) return true; // unchanged
    keyedBytes_ = keyedBytes_ - existing + array.bytes.size();
    keyed_[scoped] = std::move(array);
    dirtyKeyed_.insert(scoped);
    erasedKeyed_.erase(scoped);
    return true;
}

std::int64_t WorldSession::ReadKeyed(const juce::String& key, std::int64_t kind, std::uint8_t* out, std::int64_t capacity) const
{
    const auto scoped = ApplicationKey(key);
    const auto found = scoped.isEmpty() ? keyed_.end() : keyed_.find(scoped);
    if (found == keyed_.end() || found->second.kind != kind) return -1;
    const auto count = static_cast<std::int64_t>(found->second.Count());
    if (out != nullptr && capacity > 0)
        std::memcpy(out, found->second.bytes.data(), static_cast<std::size_t>(std::min(count, capacity)) * found->second.ElementSize());
    return count;
}

std::int64_t WorldSession::KeyedLength(const juce::String& key) const
{
    const auto scoped = ApplicationKey(key);
    const auto found = scoped.isEmpty() ? keyed_.end() : keyed_.find(scoped);
    return found == keyed_.end() ? -1 : static_cast<std::int64_t>(found->second.Count());
}

bool WorldSession::EraseKeyed(const juce::String& key)
{
    if (const auto published = publishedArrays_.find(key); published != publishedArrays_.end()) {
        publishedArrays_.erase(published);
        return true;
    }
    if (const auto published = publishedIntArrays_.find(key); published != publishedIntArrays_.end()) {
        publishedIntArrays_.erase(published);
        return true;
    }
    const auto scoped = ApplicationKey(key);
    const auto found = scoped.isEmpty() ? keyed_.end() : keyed_.find(scoped);
    if (found == keyed_.end()) return false;
    keyedBytes_ -= found->second.bytes.size();
    keyed_.erase(found);
    dirtyKeyed_.erase(scoped);
    erasedKeyed_.insert(scoped);
    return true;
}

void WorldSession::TakeKeyedForCheckpoint(Checkpoint& checkpoint)
{
    std::size_t bytes = 0;
    // The ledger's rows are one unit: a transfer touches two shard rows and the meta row, and a checkpoint holding only
    // some of them would restore value created or lost. They are bounded (at most shardCount + 1 rows and a few MB), so
    // they always go first and whole; the other rows share what is left.
    for (const auto& key : erasedKeyed_)
        if (key.startsWith(ledgerRowPrefix)) checkpoint.erased.insert(key);
    for (const auto& key : dirtyKeyed_) {
        if (!key.startsWith(ledgerRowPrefix)) continue;
        const auto& array = keyed_.at(key);
        bytes += array.bytes.size();
        checkpoint.keyed.emplace(key, array);
    }
    for (const auto& key : erasedKeyed_) {
        if (checkpoint.keyed.size() + checkpoint.erased.size() >= keyedRowsPerCheckpoint) break;
        if (!key.startsWith(ledgerRowPrefix)) checkpoint.erased.insert(key);
    }
    for (const auto& key : dirtyKeyed_) {
        if (key.startsWith(ledgerRowPrefix)) continue;
        const auto& array = keyed_.at(key);
        if (checkpoint.keyed.size() + checkpoint.erased.size() >= keyedRowsPerCheckpoint) break;
        if (!checkpoint.keyed.empty() && bytes + array.bytes.size() > keyedBytesPerCheckpoint) break;
        bytes += array.bytes.size();
        checkpoint.keyed.emplace(key, array);
    }
}

void WorldSession::Tick(const runtime::RuntimeWorldRunner::Hooks& hooks)
{
    if (!runner_.IsPlaying()) return;
    const auto started = Clock::now();
    auto phase = started;
    ApplyInputs();
    held_ = RequestGeometry();
    heldTicks_ += held_.size();
    TimePhase(phaseGeometry, phase);
    runner_.Tick({[&](float dt) {
        for (const auto& input : characterInputs_) {
            if (held_.contains(input.handle)) continue; // the ground it stands on is not rebuilt yet
            physics_.UpdateCharacter(world_, input.handle, input.x, input.z, input.jump, dt);
            if (policy_.presentCharacter) policy_.presentCharacter(input.handle, input.x, input.z, dt);
        }
        zones_.Update(world_);
        PublishRenderView();
        ApplyRequests();
        ApplyVrRequests();
        ApplyItemRequests();
        ReconcileEquipment();
        ProcessIntegrity();
        if (hooks.afterPhysics) hooks.afterPhysics(dt);
    }, [&] {
        if (hooks.beforeSceneChange) hooks.beforeSceneChange();
    }, [&] {
        AssignIdentities();
        RestoreBodyMotion(fetchedScene_);
        equipmentDirty_ = true;
        UpdateSpatial();
        if (policy_.spawnCharacters) policy_.spawnCharacters();
        // Players beyond the Player Start's own slot keep their slot across the scene change.
        if (policy_.provisionSlot)
            for (const auto& [playerId, state] : players_)
                if (state.slotId.isNotEmpty()) policy_.provisionSlot(state.slotId);
        BindPlayers();
        for (auto& [id, client] : clients_) {
            if (client.identity.playerId.isNotEmpty()) {
                client.awaitingLoad = true;
                client.loadBaseline = nextBaseline_;
                transport_.SetSilenceLimit(id, loadSilenceLimitMs);
            }
            client.synchronize = true;
            client.held={};
            client.selected={};
            if (client.identity.playerId.isNotEmpty()) {
                CreateController(client);
                Dispatch("on_player_joined", client.identity.playerId, players_.at(client.identity.playerId).entityId);
            }
        }
        CheckpointNow();
        if (hooks.afterSceneChange) hooks.afterSceneChange();
    }, [&] {
        return (!hooks.canChangeScene || hooks.canChangeScene()) && CheckpointNow();
    }, [&](const auto& scene, auto& state, auto& error) {
        if (hooks.prepareScene && !hooks.prepareScene(scene, state, error)) return false;
        if (spatial_) {
            if (!spatial_->PrepareScene(scene.id, state, error)) return false;
            fetchedScene_ = state;
        } else if (state.getChildWithName("SpatialDirectory").isValid()) {
            error = "Configure spatial addressing before entering this scene.";
            return false;
        }
        return true;
    }});
    TimePhase(phaseSimulate, phase);
    UpdateSpatial();
    TimePhase(phaseSpatial, phase);
    if (world_.CurrentTick() - lastCheckpointTick_ >= static_cast<std::uint64_t>(store_.Settings().checkpointTicks))
        CheckpointNow();
    TimePhase(phaseCheckpoint, phase);
    Publish();
    PublishItems();
    DeclareVegetation();
    UpdateVegetationCollision();
    PublishVegetation();
    PublishLedger();
    transport_.Flush();
    TimePhase(phasePublish, phase);
    const auto micros = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - started).count());
    ++tickCount_;
    totalTickMicros_ += micros;
    maxTickMicros_ = std::max(maxTickMicros_, micros);
}

void WorldSession::TimePhase(TickPhase phase, Clock::time_point& from)
{
    const auto now = Clock::now();
    const auto micros = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(now - from).count());
    phaseMaxMicros_[phase] = std::max(phaseMaxMicros_[phase], micros);
    phaseTotalMicros_[phase] += micros;
    from = now;
}

bool WorldSession::Send(ConnectionId id, Lane lane, const Message& message)
{
    return transport_.Send(id, lane, Encode(message));
}

Message WorldSession::InspectLocal() const
{
    auto result = Diagnostics();
    Put(result, "entity", LocalEntity());
    Put(result, "tick", juce::String(static_cast<juce::uint64>(world_.CurrentTick())));
    Put(result, "poses", EncodePoses(CapturePoses()));
    auto app = PublishedApplication();
    Put(result, "application", app);
    return result;
}

Message WorldSession::Diagnostics() const
{
    const auto count = [](std::uint64_t value) { return juce::String(static_cast<juce::uint64>(value)); };
    const auto transport = transport_.GetMetrics();
    juce::Array<Message> clients;
    const auto vector = [](engine::DVec3 v) { return Message(juce::Array<juce::var>{v.x, v.y, v.z}); };
    for (const auto& [id, client] : clients_) {
        const auto player = players_.find(client.identity.playerId);
        auto row = Object({{"connection", count(id)}, {"player", client.identity.playerId},
            {"entity", player == players_.end() ? juce::String{} : player->second.entityId},
            {"state", client.closeRequested ? "closing" : client.identity.playerId.isEmpty() ? "admission" : "active"}});
        // The zone the player's entity is simulated in: its frame (origin, up) and the gravity acting on the player. On a
        // spatial body gravity should point at the body's centre; `alignment` is the dot product of the player's effective up
        // and the body's up at the player (1 when they agree), `frameAlignment` the same for the zone frame's up.
        if (player != players_.end() && player->second.entityId.isNotEmpty()) {
            std::lock_guard lock(world_.RegistryMutex());
            const auto& registry = world_.Registry();
            const auto entity = Find(registry, player->second.entityId);
            if (entity != entt::null) {
                const auto* member = registry.try_get<engine::ZoneMember>(entity);
                const std::uint32_t zone = member != nullptr ? member->zone : 0;
                const auto& frame = zones_.FrameOf(zone);
                const auto frameUp = frame.rotation.Rotate({0.0, 1.0, 0.0});
                const auto* transform = registry.try_get<engine::Transform>(entity);
                const auto localUp = physics_.UpAt(zone, transform != nullptr ? transform->position : engine::Vec3{});
                const auto up = engine::Normalize(frame.ToWorldDirection(localUp));
                const auto gravity = static_cast<double>(physics_.ZoneGravity(zone));
                const auto absolute = engine::ZoneManager::PositionOf(zones_, registry, entity);
                const auto* body = zones_.BodyOfZone(zone);
                Put(row, "zone", static_cast<int>(zone));
                Put(row, "held", held_.contains(client.character));
                Put(row, "cells", Object({{"held", static_cast<int>(client.sentCells.size())},
                    {"lastSent", static_cast<int>(client.lastCellsSent)}, {"lastKept", static_cast<int>(client.lastCellsKept)}}));
                Put(row, "absolute", vector(absolute));
                Put(row, "frameOrigin", vector(frame.origin));
                Put(row, "frameUp", vector(frameUp));
                Put(row, "gravity", vector(up * -gravity));
                Put(row, "body", body != nullptr ? juce::var(static_cast<juce::int64>(body->id)) : juce::var(-1));
                if (body != nullptr) {
                    Put(row, "alignment", engine::Dot(up, body->UpAt(absolute)));
                    Put(row, "frameAlignment", engine::Dot(frameUp, body->UpAt(absolute)));
                }
            }
        }
        clients.add(row);
    }
    auto diagnostics = Object({{"worldId", store_.Settings().worldId}, {"port", Port()}, {"clients", Message(std::move(clients))},
        {"provider", store_.Settings().provider}, {"revision", count(store_.Revision())}, {"checkpoints", count(checkpoints_)},
        {"checkpointMillis", Object({{"snapshot", checkpointTiming_.snapshot}, {"regions", checkpointTiming_.regions},
                                     {"commit", checkpointTiming_.commit}, {"total", checkpointTiming_.total}, {"slowest", checkpointTiming_.slowest}})},
        {"rejected", count(rejected_)}, {"syncFailures", count(syncFailures_)}, {"error", Error()},
        {"spatialDiagnostic", spatialDiagnostic_},
        {"eventsSent", count(eventsSent_)}, {"eventsRefused", count(eventsRefused_)}, {"eventsDropped", count(eventsDropped_)},
        {"sentPackets", count(transport.sentPackets)}, {"receivedPackets", count(transport.receivedPackets)},
        {"sentBytes", count(transport.sentBytes)}, {"receivedBytes", count(transport.receivedBytes)},
        {"droppedPackets", count(transport.droppedPackets)}, {"cappedPumps", count(transport.cappedPumps)},
        {"maxTickMicros", count(maxTickMicros_)}, {"meanTickMicros", count(tickCount_ == 0 ? 0 : totalTickMicros_ / tickCount_)}});
    if (spatial_) Put(diagnostics, "spatial", spatial_->Inspect());
    const auto jobs = jobs_.Stats();
    Put(diagnostics, "jobs", Object({{"workers", static_cast<int>(jobs_.WorkerCount())}, {"submitted", count(jobs.submitted)},
        {"delivered", count(jobs.delivered)}, {"cancelled", count(jobs.cancelled)}, {"failed", count(jobs.failed + fieldFailures_)},
        {"queued", static_cast<int>(jobs.queued)}, {"running", static_cast<int>(jobs.running)},
        {"meanRunMicros", static_cast<juce::int64>(jobs.meanRunMicros)}, {"maxRunMicros", static_cast<juce::int64>(jobs.maxRunMicros)},
        {"fieldError", fieldError_}}));
    Put(diagnostics, "reconstruction", Object({{"pending", static_cast<int>(geometryPending_)},
        {"outstandingJobs", static_cast<int>(fieldJobs_.size())}, {"requests", count(geometryRequests_)},
        {"staleResults", count(staleFieldResults_)}, {"undeliveredResults", count(undeliveredFieldResults_)},
        {"heldCharacterTicks", count(heldTicks_)}}));
    Put(diagnostics, "spatialSync", Object({{"synchronizations", count(spatialSyncs_)}, {"cellsSent", count(spatialCellsSent_)},
        {"cellsKept", count(spatialCellsKept_)}, {"snapshotMaxMicros", count(snapshotMaxMicros_)},
        {"synchronizationMaxMicros", count(baselineMaxMicros_)}}));
    {
        static constexpr const char* names[] = {"geometry", "simulate", "spatial", "checkpoint", "publish"};
        auto phases = Object();
        for (int i = 0; i < tickPhases; ++i)
            Put(phases, names[i], Object({{"max", count(phaseMaxMicros_[i])}, {"mean", count(tickCount_ == 0 ? 0 : phaseTotalMicros_[i] / tickCount_)}}));
        Put(diagnostics, "tickPhasesMicros", phases);
    }
    Put(diagnostics, "integrity", integrity_.Report(Seconds()));
    Put(diagnostics, "vegetation", VegetationDiagnostics());
    const auto game = frust_.jobStats();
    Put(diagnostics, "gameJobs", Object({{"submitted", count(game.submitted)}, {"delivered", count(game.delivered)},
        {"refused", count(game.refused)}, {"faulted", count(game.faulted)}, {"cancelled", count(game.cancelled)},
        {"outstanding", static_cast<int>(game.outstanding)}}));
    return diagnostics;
}
// ---- Items and inventories (docs/ITEMS_AND_INVENTORY.md) ----------------------------------------------------------

juce::String StoreRowKey(const juce::String& prefix, const juce::String& name)
{
    juce::String key = prefix;
    const auto utf8 = name.toStdString();
    for (const unsigned char c : utf8) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '-') key += juce::String::charToString(c);
        else key += "_" + juce::String::toHexString(static_cast<int>(c)).paddedLeft('0', 2);
    }
    return key;
}
juce::String StoreRowName(const juce::String& prefix, const juce::String& key)
{
    const auto encoded = key.substring(prefix.length()).toStdString();
    std::string out;
    for (std::size_t i = 0; i < encoded.size(); ++i) {
        if (encoded[i] == '_' && i + 2 < encoded.size()) {
            out += static_cast<char>(std::stoi(encoded.substr(i + 1, 2), nullptr, 16));
            i += 2;
        } else out += encoded[i];
    }
    return juce::String::fromUTF8(out.c_str());
}
namespace
{
// Row keys are store identifiers ([A-Za-z0-9.-_], at most 160): any other byte of the container name, and '_', is "_xx".
const juce::String itemRowPrefix = "engine.items.";
juce::String ItemRowKey(const juce::String& container) { return StoreRowKey(itemRowPrefix, container); }
juce::String ItemRowContainer(const juce::String& key) { return StoreRowName(itemRowPrefix, key); }
} // namespace

// The game's authored item content (docs/ITEMS_AND_INVENTORY.md, "Item content"): every content/items/*.sockets.json, then
// every *.item.json and *.items.json, in path order. A plugin may still define more at on_world_started.
bool WorldSession::LoadItemContent(const runtime::RuntimeGameSource& source)
{
    if (!source.listContent || !source.readContent) return true;
    const auto names = source.listContent("items/");
    const auto load = [&](const std::string& suffix, bool sockets) {
        for (const auto& name : names) {
            if (name.size() < suffix.size() || name.compare(name.size() - suffix.size(), suffix.size(), suffix) != 0) continue;
            std::string text;
            juce::String error;
            if (!source.readContent(name, text)) error = "could not be read";
            else {
                const auto parsed = juce::JSON::parse(juce::String::fromUTF8(text.c_str()));
                const bool ok = sockets ? items_.DefineSocket(parsed.isArray() ? parsed : parsed.getProperty("sockets", {}), error)
                    : parsed.isArray() || parsed.hasProperty("items") ? items_.DefineCatalog(parsed, error) : items_.Define(parsed, error);
                if (!ok && error.isEmpty()) error = "is not a valid definition";
            }
            if (error.isNotEmpty()) {
                error_ = "Item content " + juce::String(name) + ": " + error;
                return false;
            }
        }
        return true;
    };
    return load(".sockets.json", true) && load(".item.json", false) && load(".items.json", false);
}

void WorldSession::RestoreItems()
{
    items_.Clear();
    openContainers_.clear();
    for (auto it = keyed_.lower_bound(itemRowPrefix); it != keyed_.end() && it->first.startsWith(itemRowPrefix); ++it) {
        if (it->second.kind != StoredArray::text) continue;
        const auto text = juce::String::fromUTF8(reinterpret_cast<const char*>(it->second.bytes.data()), static_cast<int>(it->second.bytes.size()));
        juce::String error;
        if (!items_.LoadContainerDocument(ItemRowContainer(it->first), juce::JSON::parse(text), error))
            DBG("Items: " + error);
    }
    items_.TakeDirty();
    equipmentDirty_ = true;
}

void WorldSession::StoreItems()
{
    // Changed containers become keyed rows, committed by the checkpoint like the game's keyed arrays; a container with
    // nothing left to keep has its row erased.
    for (const auto& container : items_.TakeDirty()) {
        const auto key = ItemRowKey(container);
        if (key.length() > 160) continue; // a container name too long to store (instance ids are far shorter)
        const auto document = items_.ContainerDocument(container);
        const auto found = keyed_.find(key);
        if (document.isVoid()) {
            if (found == keyed_.end()) continue;
            keyedBytes_ -= found->second.bytes.size();
            keyed_.erase(found);
            dirtyKeyed_.erase(key);
            erasedKeyed_.insert(key);
            continue;
        }
        const auto text = juce::JSON::toString(document, true).toStdString();
        StoredArray array{StoredArray::text, std::vector<std::uint8_t>(text.begin(), text.end())};
        keyedBytes_ = keyedBytes_ - (found == keyed_.end() ? 0 : found->second.bytes.size()) + array.bytes.size();
        keyed_[key] = std::move(array);
        dirtyKeyed_.insert(key);
        erasedKeyed_.erase(key);
    }
}

bool WorldSession::SetContainerAccess(const juce::String& player, const juce::String& container, bool open)
{
    if (!players_.contains(player)) return false;
    if (!open) { openContainers_[player].erase(container); return true; }
    if (!items_.IsContainer(container)) return false;
    auto& opened = openContainers_[player];
    if (opened.size() >= 32) return false;
    opened.insert(container);
    return true;
}

void WorldSession::PublishItems()
{
    // Reliable and only on change: each client is sent the documents of the containers it may see whose revision differs
    // from what it was last sent, the definitions those items need, and the containers it may no longer see.
    for (auto& [id, client] : clients_) {
        if (id == 0 || client.identity.playerId.isEmpty()) continue;
        const auto player = players_.find(client.identity.playerId);
        if (player == players_.end()) continue;
        std::set<juce::String> roots;
        if (player->second.entityId.isNotEmpty()) roots.insert(items::ItemWorld::EntityContainer(player->second.entityId));
        if (const auto opened = openContainers_.find(client.identity.playerId); opened != openContainers_.end())
            roots.insert(opened->second.begin(), opened->second.end());
        const auto visible = items_.Reachable(roots);
        juce::Array<juce::var> containers, removed, definitions;
        for (const auto& container : visible) {
            const auto revision = items_.Revision(container);
            const auto sent = client.sentContainers.find(container);
            if (sent != client.sentContainers.end() && sent->second == revision) continue;
            const auto document = items_.ContainerDocument(container);
            client.sentContainers[container] = revision;
            if (document.isVoid() && sent == client.sentContainers.end()) continue;
            auto* entry = new juce::DynamicObject();
            entry->setProperty("id", container);
            entry->setProperty("doc", document);
            containers.add(entry);
            for (const auto itemId : items_.Contents(container)) {
                const auto& definition = items_.Find(itemId)->definition;
                if (client.sentDefinitions.insert(definition).second)
                    if (const auto* found = items_.FindDefinition(definition)) definitions.add(items::ItemWorld::DefinitionJson(*found));
            }
        }
        for (auto it = client.sentContainers.begin(); it != client.sentContainers.end();) {
            if (visible.contains(it->first)) { ++it; continue; }
            removed.add(it->first);
            it = client.sentContainers.erase(it);
        }
        // The game's body sockets, when they changed: viewers place everyone's equipment from them.
        juce::var sockets = juce::Array<juce::var>{};
        const bool socketsChanged = client.sentSockets != items_.SocketsRevision();
        if (socketsChanged) { sockets = items_.GameSocketsJson(); client.sentSockets = items_.SocketsRevision(); }
        if (containers.isEmpty() && removed.isEmpty() && !socketsChanged) continue;
        Send(id, Lane::control, Object({{"type", "items"}, {"containers", containers}, {"removed", removed}, {"definitions", definitions},
                                        {"sockets", sockets}}));
    }
}

// ---- Token ledger (docs/TOKEN_LEDGER.md) -----------------------------------------------------------------------------

void WorldSession::RestoreLedger()
{
    ledger_.Clear();
    openAccounts_.clear();
    juce::String error;
    const auto text = [&](const StoredArray& array) {
        return juce::JSON::parse(juce::String::fromUTF8(reinterpret_cast<const char*>(array.bytes.data()), static_cast<int>(array.bytes.size())));
    };
    bool ok = true;
    for (auto it = keyed_.lower_bound(ledgerRowPrefix); it != keyed_.end() && it->first.startsWith(ledgerRowPrefix); ++it) {
        if (it->second.kind != StoredArray::text) continue;
        if (it->first == ledgerMetaKey) ok = ledger_.LoadMetaDocument(text(it->second), error) && ok;
        else if (it->first.startsWith(ledgerShardPrefix))
            ok = ledger_.LoadShardDocument(it->first.substring(ledgerShardPrefix.length()).getIntValue(), text(it->second), error) && ok;
        if (!ok) { DBG("Ledger: " + error); break; }
    }
    ledger_.FinishLoad();
    // A ledger that fails its audit is kept (never silently repaired) and reported: engine_ledger_consistent() is false.
    if (!ok || !ledger_.Consistent()) juce::Logger::writeToLog("[ledger] restored ledger failed its audit: " + error);
}

void WorldSession::StoreLedger()
{
    // Changed shards and the meta row become keyed rows committed by the checkpoint, like the item rows.
    const auto shards = ledger_.TakeDirtyShards();
    const bool meta = ledger_.TakeMetaDirty() || !shards.empty();
    const auto store = [&](const juce::String& key, const juce::var& document) {
        const auto found = keyed_.find(key);
        if (document.isVoid()) {
            if (found == keyed_.end()) return;
            keyedBytes_ -= found->second.bytes.size();
            keyed_.erase(found);
            dirtyKeyed_.erase(key);
            erasedKeyed_.insert(key);
            return;
        }
        const auto text = juce::JSON::toString(document, true).toStdString();
        StoredArray array{StoredArray::text, std::vector<std::uint8_t>(text.begin(), text.end())};
        keyedBytes_ = keyedBytes_ - (found == keyed_.end() ? 0 : found->second.bytes.size()) + array.bytes.size();
        keyed_[key] = std::move(array);
        dirtyKeyed_.insert(key);
        erasedKeyed_.erase(key);
    };
    for (const int shard : shards) store(ledgerShardPrefix + juce::String(shard).paddedLeft('0', 3), ledger_.ShardDocument(shard));
    if (meta) store(ledgerMetaKey, ledger_.MetaDocument());
}

bool WorldSession::SetLedgerAccess(const juce::String& player, const juce::String& account, bool open)
{
    if (!players_.contains(player)) return false;
    const auto id = account.toStdString();
    if (!open) { openAccounts_[player].erase(id); return true; }
    if (!ledger_.Exists(id)) return false;
    auto& opened = openAccounts_[player];
    if (opened.size() >= 32) return false;
    opened.insert(id);
    return true;
}

void WorldSession::PublishLedger()
{
    // Reliable and only on change: each client is sent the accounts it may see (its own and those opened for it) whose
    // revision differs from what it was last sent, and the accounts it may no longer see.
    for (auto& [id, client] : clients_) {
        if (id == 0 || client.identity.playerId.isEmpty()) continue;
        std::set<std::string> visible;
        for (auto& account : ledger_.AccountsOf(client.identity.playerId.toStdString())) visible.insert(std::move(account));
        if (const auto opened = openAccounts_.find(client.identity.playerId); opened != openAccounts_.end())
            for (const auto& account : opened->second)
                if (ledger_.Exists(account)) visible.insert(account);
        juce::Array<juce::var> accounts, removed;
        for (const auto& account : visible) {
            const auto revision = ledger_.Revision(account);
            const auto sent = client.sentAccounts.find(account);
            if (sent != client.sentAccounts.end() && sent->second == revision) continue;
            client.sentAccounts[account] = revision;
            auto* entry = new juce::DynamicObject();
            entry->setProperty("id", juce::String(account));
            entry->setProperty("doc", ledger_.AccountDocument(account));
            accounts.add(juce::var(entry));
        }
        for (auto it = client.sentAccounts.begin(); it != client.sentAccounts.end();) {
            if (visible.count(it->first)) { ++it; continue; }
            removed.add(juce::String(it->first));
            it = client.sentAccounts.erase(it);
        }
        if (accounts.isEmpty() && removed.isEmpty()) continue;
        Send(id, Lane::control, Object({{"type", "ledger"}, {"accounts", accounts}, {"removed", removed}}));
    }
}
} // namespace ce::gameplay
