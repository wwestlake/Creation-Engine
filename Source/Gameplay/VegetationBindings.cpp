#include "WorldSession.h"

#include "Frust/EngineFrustHost.h"
#include "Physics/PhysicsWorld.h"
#include "Scene/Components.h"
#include "Scene/TransformHierarchy.h"
#include "engine/core_components.h"

#include <algorithm>
#include <cmath>

namespace ce::gameplay
{
namespace
{
const juce::String vegetationRowPrefix = "engine.vegetation.";
constexpr std::uint64_t declareIntervalTicks = 30;     // how often the scene's scatters are re-declared
constexpr std::uint64_t collisionIntervalTicks = 6;    // how often the collision pool is reconciled with the players
constexpr std::size_t bodiesAddedPerUpdate = 256;

render::Matrix ToMatrix(const juce::Matrix3D<float>& m)
{
    render::Matrix r{};
    std::copy(m.mat, m.mat + 16, r.begin());
    return r;
}

// Where a copy stands, in the simulation frame (the same arithmetic the renderer uses).
engine::Vec3 PlacementOf(const render::Matrix& world, const render::VegetationInstance& v)
{
    return { world[0] * v.x + world[8] * v.z + world[12], world[1] * v.x + world[9] * v.z + world[13], world[2] * v.x + world[10] * v.z + world[14] };
}
} // namespace

std::vector<WorldSession::VegetationSource> WorldSession::CollectVegetation() const
{
    std::vector<VegetationSource> sources;
    std::lock_guard lock(world_.RegistryMutex());
    const auto& registry = world_.Registry();
    for (const auto [entity, source, instance] : registry.view<const scene::Vegetation, const scene::InstanceId>().each()) {
        if (instance.value.isEmpty()) continue;
        VegetationSource item;
        item.id = instance.value;
        item.entity = entity;
        item.settings = { source.size.x, source.size.z, source.count, source.seed, source.minScale, source.maxScale, source.randomYaw,
                          source.lodDistance, source.maxDistance, source.windStrength, source.windSpeed, source.windDirection };
        item.world = ToMatrix(scene::WorldModelMatrix(registry, entity));
        item.radius = std::isfinite(source.collisionRadius) ? std::max(0.0f, source.collisionRadius) : 0.0f;
        item.height = std::isfinite(source.collisionHeight) ? std::max(0.0f, source.collisionHeight) : 0.0f;
        if (const auto* member = registry.try_get<const engine::ZoneMember>(entity)) item.zone = member->zone;
        sources.push_back(std::move(item));
    }
    return sources;
}

void WorldSession::DeclareVegetation(bool force)
{
    if (!runner_.IsPlaying()) return;
    const auto tick = world_.CurrentTick();
    if (!force && vegetationDeclaredTick_ != 0 && tick - vegetationDeclaredTick_ < declareIntervalTicks) return;
    vegetationDeclaredTick_ = tick;
    for (const auto& source : CollectVegetation()) {
        const auto count = static_cast<std::uint32_t>(std::clamp(source.settings.count, 0, 20000));
        if (count == 0) continue;
        vegetation_.Declare(source.id, VegetationFingerprint(source.settings), count);
    }
}

const std::vector<render::VegetationInstance>* WorldSession::VegetationInstances(const VegetationSource& source)
{
    const auto fingerprint = VegetationFingerprint(source.settings);
    auto found = vegetationScatter_.find(source.id);
    if (found == vegetationScatter_.end() || found->second.fingerprint != fingerprint) {
        if (found == vegetationScatter_.end() && vegetationScatter_.size() >= maximumVegetationScatters) {
            // Bounded: drop the scatter used longest ago.
            auto oldest = vegetationScatter_.begin();
            for (auto it = vegetationScatter_.begin(); it != vegetationScatter_.end(); ++it)
                if (it->second.used < oldest->second.used) oldest = it;
            vegetationScatter_.erase(oldest);
        }
        auto& entry = vegetationScatter_[source.id];
        entry.fingerprint = fingerprint;
        entry.instances = render::ScatterVegetation(source.settings);
        found = vegetationScatter_.find(source.id);
    }
    found->second.used = ++vegetationUse_;
    return &found->second.instances;
}

void WorldSession::ReleaseVegetationBodies()
{
    for (const auto& [key, handle] : vegetationBodies_) {
        (void)key;
        physics_.RemoveStaticCylinder(handle);
        ++vegetationBodiesRemoved_;
    }
    vegetationBodies_.clear();
}

void WorldSession::UpdateVegetationCollision()
{
    if (!runner_.IsPlaying() || policy_.vegetationBodies == 0) return;
    const auto tick = world_.CurrentTick();
    if (!vegetationRebuild_ && vegetationCollisionTick_ != 0 && tick - vegetationCollisionTick_ < collisionIntervalTicks) return;
    vegetationCollisionTick_ = tick;
    if (vegetationRebuild_) { ReleaseVegetationBodies(); vegetationRebuild_ = false; }

    // Where each connected player's character is, and in which simulation zone.
    struct Anchor { engine::Vec3 position; std::uint32_t zone = 0; };
    std::vector<Anchor> anchors;
    {
        std::set<juce::String> wanted;
        for (const auto& [player, state] : players_)
            if (state.entityId.isNotEmpty()) wanted.insert(state.entityId);
        std::lock_guard lock(world_.RegistryMutex());
        const auto& registry = world_.Registry();
        for (const auto [entity, instance, transform] : registry.view<const scene::InstanceId, const engine::Transform>().each()) {
            if (!wanted.contains(instance.value)) continue;
            Anchor anchor{ transform.position, 0 };
            if (const auto* member = registry.try_get<const engine::ZoneMember>(entity)) anchor.zone = member->zone;
            anchors.push_back(anchor);
        }
    }

    struct Candidate { float distanceSquared; std::size_t source; std::uint32_t index; };
    std::vector<Candidate> candidates;
    const auto sources = CollectVegetation();
    const auto range = static_cast<float>(std::max(1.0, policy_.vegetationRange));
    const auto rangeSquared = range * range;
    if (!anchors.empty()) {
        for (std::size_t s = 0; s < sources.size(); ++s) {
            const auto& source = sources[s];
            if (!(source.radius > 0.0f) || !(source.height > 0.0f) || !vegetation_.Declared(source.id)) continue;
            // Cheap reject: some player must be within range of the entity's scatter area (in the entity's space).
            const auto inverse = render::AffineInverse(source.world);
            bool near = false;
            for (const auto& anchor : anchors) {
                if (anchor.zone != source.zone) continue;
                const float lx = inverse[0] * anchor.position.x + inverse[4] * anchor.position.y + inverse[8] * anchor.position.z + inverse[12];
                const float lz = inverse[2] * anchor.position.x + inverse[6] * anchor.position.y + inverse[10] * anchor.position.z + inverse[14];
                if (std::abs(lx) <= source.settings.sizeX * 0.5f + range && std::abs(lz) <= source.settings.sizeZ * 0.5f + range) { near = true; break; }
            }
            if (!near) continue;
            const auto* instances = VegetationInstances(source);
            for (const auto& copy : *instances) {
                if (vegetation_.State(source.id, copy.index) != 0) continue;
                const auto at = PlacementOf(source.world, copy);
                float best = rangeSquared + 1.0f;
                for (const auto& anchor : anchors) {
                    if (anchor.zone != source.zone) continue;
                    const float dx = at.x - anchor.position.x, dy = at.y - anchor.position.y, dz = at.z - anchor.position.z;
                    best = std::min(best, dx * dx + dy * dy + dz * dz);
                }
                if (best <= rangeSquared) candidates.push_back({ best, s, copy.index });
            }
        }
    }
    // The pool is bounded: only the nearest copies have a body.
    const auto budget = std::min(policy_.vegetationBodies, physics_.MaximumBodies() / 2);
    if (candidates.size() > budget) {
        std::nth_element(candidates.begin(), candidates.begin() + static_cast<std::ptrdiff_t>(budget), candidates.end(),
                         [](const Candidate& a, const Candidate& b) { return a.distanceSquared < b.distanceSquared; });
        candidates.resize(budget);
    }
    std::set<std::pair<juce::String, std::uint32_t>> wanted;
    for (const auto& c : candidates) wanted.insert({ sources[c.source].id, c.index });
    for (auto it = vegetationBodies_.begin(); it != vegetationBodies_.end();) {
        if (wanted.contains(it->first)) { ++it; continue; }
        physics_.RemoveStaticCylinder(it->second);
        ++vegetationBodiesRemoved_;
        it = vegetationBodies_.erase(it);
    }
    std::size_t added = 0;
    for (const auto& c : candidates) {
        if (added >= bodiesAddedPerUpdate) break;
        const auto& source = sources[c.source];
        const std::pair<juce::String, std::uint32_t> key{ source.id, c.index };
        if (vegetationBodies_.contains(key)) continue;
        const auto& copy = (*VegetationInstances(source))[c.index];
        const auto at = PlacementOf(source.world, copy);
        const auto handle = physics_.AddStaticCylinder(at, source.radius * copy.scale, source.height * copy.scale, source.zone);
        if (handle == 0) { ++vegetationBodiesRefused_; continue; }
        vegetationBodies_.emplace(key, handle);
        ++vegetationBodiesAdded_;
        ++added;
    }
    vegetationBodiesPeak_ = std::max<std::uint64_t>(vegetationBodiesPeak_, vegetationBodies_.size());
}

void WorldSession::RestoreVegetation()
{
    vegetation_.Clear();
    vegetationScatter_.clear();
    vegetationDeclaredTick_ = 0;
    vegetationCollisionTick_ = 0;
    vegetationRebuild_ = true;
    for (auto it = keyed_.lower_bound(vegetationRowPrefix); it != keyed_.end() && it->first.startsWith(vegetationRowPrefix); ++it) {
        if (it->second.kind != StoredArray::text) continue;
        const auto text = juce::String::fromUTF8(reinterpret_cast<const char*>(it->second.bytes.data()), static_cast<int>(it->second.bytes.size()));
        juce::String error;
        if (!vegetation_.Load(StoreRowName(vegetationRowPrefix, it->first), juce::JSON::parse(text), error))
            juce::Logger::writeToLog("[vegetation] " + error);
    }
    (void)vegetation_.TakeDirty();
}

void WorldSession::StoreVegetation()
{
    // Changed entities become keyed rows committed by the checkpoint, like the items; one with nothing left to keep has its row erased.
    for (const auto& entity : vegetation_.TakeDirty()) {
        const auto key = StoreRowKey(vegetationRowPrefix, entity);
        if (key.length() > 160) continue;   // an instance id too long to store (instance ids are far shorter)
        const auto document = vegetation_.Document(entity);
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

void WorldSession::PublishVegetation()
{
    // Reliable and only on change: each client is sent what changed since the revision it was last sent (everything when it
    // has been sent nothing or the change log no longer reaches back that far).
    const auto entities = vegetation_.Entities();
    for (auto& [id, client] : clients_) {
        if (id == 0 || client.identity.playerId.isEmpty()) continue;
        for (const auto& entity : entities) {
            const auto sent = client.sentVegetation.find(entity);
            const auto delta = vegetation_.Since(entity, sent == client.sentVegetation.end() ? 0 : sent->second);
            if (!delta) continue;
            for (auto& piece : VegetationWorld::ToWire(*delta)) {
                piece.getDynamicObject()->setProperty("type", "vegetation");
                Send(id, Lane::control, piece);
            }
            client.sentVegetation[entity] = delta->revision;
        }
    }
}

Message WorldSession::VegetationDiagnostics() const
{
    const auto count = [](std::uint64_t value) { return juce::String(static_cast<juce::uint64>(value)); };
    return Object({
        {"entities", static_cast<int>(vegetation_.Entities().size())},
        {"modified", count(vegetation_.TotalModified())},
        {"refused", count(vegetation_.Refused())},
        {"dropped", count(vegetation_.Dropped())},
        {"bodies", static_cast<int>(vegetationBodies_.size())},
        {"bodiesPeak", count(vegetationBodiesPeak_)},
        {"bodiesAdded", count(vegetationBodiesAdded_)},
        {"bodiesRemoved", count(vegetationBodiesRemoved_)},
        {"bodiesRefused", count(vegetationBodiesRefused_)},
        {"scatterCaches", static_cast<int>(vegetationScatter_.size())},
    });
}

void WorldSession::BindVegetation()
{
    const auto find = [this](const std::string& entity) -> std::optional<VegetationSource> {
        const juce::String id = juce::String::fromUTF8(entity.c_str());
        for (auto& source : CollectVegetation())
            if (source.id == id) return std::move(source);
        return {};
    };
    frust_.setVegetationBindings({
        [this](const std::string& entity) -> std::int64_t {
            const juce::String id = juce::String::fromUTF8(entity.c_str());
            return vegetation_.Declared(id) ? static_cast<std::int64_t>(vegetation_.Count(id)) : -1;
        },
        [this, find](const std::string& entity, double x, double y, double z, double radius) -> std::int64_t {
            if (!runner_.IsPlaying() || !std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z) || !std::isfinite(radius) || radius < 0.0) return -1;
            const auto source = find(entity);
            if (!source || !vegetation_.Declared(source->id)) return -1;
            std::int64_t best = -1;
            double bestDistance = radius * radius;
            for (const auto& copy : *VegetationInstances(*source)) {
                if (vegetation_.State(source->id, copy.index) != 0) continue;
                const auto at = PlacementOf(source->world, copy);
                const double dx = at.x - x, dy = at.y - y, dz = at.z - z;
                const double d = dx * dx + dy * dy + dz * dz;
                if (d <= bestDistance) { bestDistance = d; best = copy.index; }
            }
            return best;
        },
        [this, find](const std::string& entity, std::int64_t index, std::int64_t what) -> double {
            const auto source = find(entity);
            if (!source || index < 0 || what < 0 || what > 4 || !vegetation_.Declared(source->id) || index >= vegetation_.Count(source->id)) return std::nan("");
            const auto& copy = (*VegetationInstances(*source))[static_cast<std::size_t>(index)];
            const auto at = PlacementOf(source->world, copy);
            switch (what) {
                case 0: return at.x;
                case 1: return at.y;
                case 2: return at.z;
                case 3: return copy.yaw;
                default: return copy.scale;
            }
        },
        [this](const std::string& entity, std::int64_t index) -> std::int64_t {
            const juce::String id = juce::String::fromUTF8(entity.c_str());
            if (!vegetation_.Declared(id) || index < 0 || index >= vegetation_.Count(id)) return -1;
            return vegetation_.State(id, static_cast<std::uint32_t>(index));
        },
        [this](const std::string& entity, std::int64_t index, std::int64_t state) -> std::int64_t {
            // The server stays authoritative: only a handler on the owner thread reaches here, and the change is made once.
            const juce::String id = juce::String::fromUTF8(entity.c_str());
            if (!runner_.IsPlaying() || index < 0 || index > 0xFFFFFF || state < 0 || state > 255) return -1;
            switch (vegetation_.Set(id, static_cast<std::uint32_t>(index), static_cast<std::uint8_t>(state))) {
                case VegetationWorld::Result::changed:
                    vegetationCollisionTick_ = 0;   // the pool drops the copy's body at the next reconcile
                    return 1;
                case VegetationWorld::Result::unchanged: return 0;
                default: return -1;
            }
        },
        [this](const std::string& entity) -> std::int64_t {
            const juce::String id = juce::String::fromUTF8(entity.c_str());
            return vegetation_.Declared(id) ? static_cast<std::int64_t>(vegetation_.Modified(id)) : -1;
        },
    });
}
} // namespace ce::gameplay
