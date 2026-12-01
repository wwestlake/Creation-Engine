#pragma once

#include "engine/core_components.h"
#include "engine/large_world.h"
#include "engine/world.h"

#include <algorithm>
#include <cstdint>
#include <deque>
#include <functional>
#include <limits>
#include <mutex>
#include <optional>
#include <vector>

// Zone management for large worlds. A zone is a local simulation frame (see large_world.h). The manager creates zones where
// entities are placed, assigns entities to the zone nearest them, rebases a zone's frame as its anchors (players) move so
// local coordinates stay small, and keeps every entity's authoritative double-precision WorldPosition in step with its local
// Transform. Zone 0 is the original world: an identity frame that never moves, so worlds that never create a zone are unchanged.
//
// All limits are configuration. The defaults are for ground-level play: float local coordinates are accurate to about 0.1 mm at
// 1 km and 0.5 mm at 4 km, so a zone radius of 2 km and a rebase distance of 1 km keep simulation precise. When a spatial body
// is registered the distances shrink to a fraction of its radius, because over a small curved world a flat local frame stops
// being a good approximation of the ground well before 1 km.
namespace ce::engine
{
// The authoritative position, in absolute double-precision coordinates. Transform is the local, single-precision view of it.
struct WorldPosition {
    DVec3 position;
};

// Marks an entity (a player, usually) whose movement drives its zone: when it strays too far from the zone origin the zone
// frame is rebased to it, so everything near it keeps small local coordinates.
struct ZoneAnchor {};

struct ZoneLimits {
    double zoneRadius = 2000.0;          // an entity joins an existing zone if it is within this distance of its origin
    double rebaseDistance = 1000.0;      // an anchor farther than this from its zone origin triggers a rebase
    double bodyZoneFraction = 0.05;      // near a spatial body, zoneRadius is at most this fraction of the body's extent
    double bodyRebaseFraction = 0.01;    // ... and rebaseDistance at most this fraction (never below minimumRebaseDistance)
    double minimumRebaseDistance = 50.0;
    std::uint32_t maximumZones = 4096;   // the physics layer scheme allows 32768
    bool rebaseZoneZero = false;         // zone 0 is the legacy world: left alone unless the game opts in
};

class ZoneManager {
public:
    // What the caller must apply to everything stored in a zone's local coordinates when its frame moves. The default hook
    // shifts Transform positions only; the physics world supplies a hook that also moves bodies, characters and render state.
    using ShiftHook = std::function<void(World&, std::uint32_t zone, const FrameShift&)>;
    // Called when an entity is reassigned to another zone, after its Transform has been recomputed in the new frame. Returning
    // false refuses the move and the entity stays where it was.
    using MoveHook = std::function<bool(World&, entt::entity, std::uint32_t from, std::uint32_t to, const FrameShift&)>;

    explicit ZoneManager(ZoneLimits limits = {}) : limits_(limits) { zones_.push_back({Frame{}, 0, true}); }

    [[nodiscard]] const ZoneLimits& Limits() const noexcept { return limits_; }
    void SetLimits(const ZoneLimits& limits) noexcept { limits_ = limits; }
    void SetShiftHook(ShiftHook hook) { shiftHook_ = std::move(hook); }
    void SetMoveHook(MoveHook hook) { moveHook_ = std::move(hook); }

    // Spatial bodies give frames a surface to stand on (local +Y away from the centre) and size the zone distances.
    void AddBody(const SpatialBody& body) { bodies_.push_back(body); }
    [[nodiscard]] const SpatialBody* BodyAt(DVec3 world) const noexcept
    {
        const SpatialBody* best = nullptr;
        double bestDistance = std::numeric_limits<double>::max();
        for (const auto& body : bodies_) {
            if (body.extent <= 0.0) continue;
            const double distance = Length(world - body.center);
            if (distance <= body.extent * 1.5 && distance < bestDistance) { best = &body; bestDistance = distance; }
        }
        return best;
    }

    [[nodiscard]] std::size_t ZoneCount() const noexcept { return zones_.size(); }
    [[nodiscard]] const Frame& FrameOf(std::uint32_t zone) const noexcept { return zones_[zone < zones_.size() ? zone : 0].frame; }
    [[nodiscard]] bool Exists(std::uint32_t zone) const noexcept { return zone < zones_.size() && zones_[zone].alive; }

    // The zone that should hold a point: the nearest zone within range, else a new one centred on the point. Returns nullopt
    // only when a new zone is needed and the zone limit is reached.
    [[nodiscard]] std::optional<std::uint32_t> ZoneFor(DVec3 world)
    {
        const SpatialBody* body = BodyAt(world);
        const double radius = RadiusFor(body);
        std::optional<std::uint32_t> best;
        double bestDistance = radius;
        for (std::uint32_t i = 0; i < zones_.size(); ++i) {
            if (!zones_[i].alive) continue;
            const double distance = Length(world - zones_[i].frame.origin);
            if (distance <= bestDistance) { best = i; bestDistance = distance; }
        }
        if (best) return best;
        for (std::uint32_t i = 1; i < zones_.size(); ++i) // reuse a freed slot
            if (!zones_[i].alive) { zones_[i] = NewZone(world, body); return i; }
        if (zones_.size() >= limits_.maximumZones) return std::nullopt;
        zones_.push_back(NewZone(world, body));
        return static_cast<std::uint32_t>(zones_.size() - 1);
    }

    // Puts an entity at an absolute position: finds or creates its zone and sets ZoneMember, Transform and WorldPosition. The
    // entity must not already be simulated in a physics world under another zone (use Move for that).
    std::optional<std::uint32_t> Place(World& world, entt::entity entity, DVec3 absolute)
    {
        std::lock_guard lock(world.RegistryMutex());
        return PlaceLocked(world.Registry(), entity, absolute);
    }
    // The same, for a caller that already holds the registry lock (a scene load, for instance).
    std::optional<std::uint32_t> PlaceLocked(entt::registry& registry, entt::entity entity, DVec3 absolute)
    {
        const auto zone = ZoneFor(absolute);
        if (!zone) return std::nullopt;
        registry.get_or_emplace<ZoneMember>(entity).zone = *zone;
        registry.get_or_emplace<Transform>(entity).position = zones_[*zone].frame.ToLocalPoint(absolute);
        registry.get_or_emplace<WorldPosition>(entity).position = absolute;
        return zone;
    }

    // The absolute position of an entity, from its WorldPosition if it has one, else derived from its zone and Transform.
    [[nodiscard]] static DVec3 PositionOf(const ZoneManager& zones, const entt::registry& registry, entt::entity entity)
    {
        if (const auto* absolute = registry.try_get<WorldPosition>(entity)) return absolute->position;
        const auto* transform = registry.try_get<Transform>(entity);
        if (transform == nullptr) return {};
        const auto* member = registry.try_get<ZoneMember>(entity);
        return zones.FrameOf(member != nullptr ? member->zone : 0).ToWorldPoint(transform->position);
    }

    // One management pass, run after physics each tick: rebase zones whose anchors strayed, move entities that are now nearer
    // another zone, and bring every WorldPosition up to date. Returns the number of rebases.
    int Update(World& world)
    {
        int rebases = 0;
        std::vector<std::pair<std::uint32_t, FrameShift>> shifts;
        {
            std::lock_guard lock(world.RegistryMutex());
            auto& registry = world.Registry();
            for (std::uint32_t zone = 0; zone < zones_.size(); ++zone) {
                if (!zones_[zone].alive || (zone == 0 && !limits_.rebaseZoneZero)) continue;
                const SpatialBody* body = zones_[zone].body;
                const double limit = RebaseFor(body);
                // The farthest anchor beyond the limit drives the rebase.
                entt::entity driver = entt::null;
                double farthest = limit;
                for (const auto entity : registry.view<ZoneAnchor, Transform>()) {
                    const auto* member = registry.try_get<ZoneMember>(entity);
                    if ((member != nullptr ? member->zone : 0) != zone) continue;
                    const auto& p = registry.get<Transform>(entity).position;
                    const double distance = std::sqrt(double(p.x) * p.x + double(p.y) * p.y + double(p.z) * p.z);
                    if (distance > farthest) { farthest = distance; driver = entity; }
                }
                if (driver == entt::null) continue;
                Frame& frame = zones_[zone].frame;
                const DVec3 target = frame.ToWorldPoint(registry.get<Transform>(driver).position);
                Frame next = body != nullptr ? SurfaceFrame(*body, target, &frame) : Frame{target, frame.rotation};
                shifts.emplace_back(zone, frame.MoveTo(next.origin, next.rotation));
                ++rebases;
            }
        }
        // The hooks take the registry lock themselves.
        for (const auto& [zone, shift] : shifts) ApplyShift(world, zone, shift);

        // Which zones have an anchor, how many entities each holds, and every entity that should change zone.
        std::vector<bool> anchored(zones_.size(), false);
        std::vector<std::uint32_t> population(zones_.size(), 0);
        std::vector<std::pair<entt::entity, DVec3>> candidates;
        {
            std::lock_guard lock(world.RegistryMutex());
            auto& registry = world.Registry();
            for (const auto entity : registry.view<ZoneAnchor>()) {
                const auto* member = registry.try_get<ZoneMember>(entity);
                anchored[member != nullptr ? member->zone : 0] = true;
            }
            for (const auto entity : registry.view<WorldPosition, Transform>()) {
                const auto* member = registry.try_get<ZoneMember>(entity);
                const std::uint32_t zone = member != nullptr ? member->zone : 0;
                const auto& transform = registry.get<Transform>(entity);
                const DVec3 absolute = FrameOf(zone).ToWorldPoint(transform.position);
                registry.get<WorldPosition>(entity).position = absolute;
                ++population[zone];
                if (zone == 0 || registry.all_of<ZoneAnchor>(entity)) continue;
                const auto& p = transform.position;
                const double distance = std::sqrt(double(p.x) * p.x + double(p.y) * p.y + double(p.z) * p.z);
                // Left far behind its zone origin, or sitting in a zone nobody is in and now within reach of one that has a player.
                if (distance > RadiusFor(zones_[zone].body) * 1.5 || (!anchored[zone] && NearestAnchored(absolute, anchored).has_value()))
                    candidates.emplace_back(entity, absolute);
            }
        }
        // The move hook takes the registry lock itself, so it runs outside the lock held above.
        for (const auto& [entity, absolute] : candidates) {
            std::uint32_t from = 0;
            {
                std::lock_guard lock(world.RegistryMutex());
                const auto* member = world.Registry().try_get<ZoneMember>(entity);
                if (member == nullptr) continue;
                from = member->zone;
            }
            std::optional<std::uint32_t> to = NearestAnchored(absolute, anchored);
            if (!to) to = ZoneFor(absolute);
            if (!to || *to == from) continue;
            if (*to >= population.size()) { population.resize(*to + 1, 0); anchored.resize(*to + 1, false); }
            if (Reassign(world, entity, *to)) { --population[from]; ++population[*to]; }
        }
        // A zone nobody is in is released, so zone slots are not used up by places everyone has left.
        for (std::uint32_t zone = 1; zone < zones_.size(); ++zone)
            if (zones_[zone].alive && zone < population.size() && population[zone] == 0 && !anchored[zone]) zones_[zone].alive = false;
        return rebases;
    }

    // Moves an entity into another zone, keeping its absolute position: the move hook (physics) or the default shift re-expresses
    // it in the new frame. Returns false if the entity cannot change zone (a character, for instance).
    bool Reassign(World& world, entt::entity entity, std::uint32_t to)
    {
        if (!Exists(to)) return false;
        std::uint32_t from = 0;
        {
            std::lock_guard lock(world.RegistryMutex());
            const auto* member = world.Registry().try_get<ZoneMember>(entity);
            from = member != nullptr ? member->zone : 0;
        }
        if (from == to) return true;
        const FrameShift shift = zones_[from].frame.ShiftTo(zones_[to].frame.origin, zones_[to].frame.rotation);
        if (moveHook_ ? !moveHook_(world, entity, from, to, shift) : false) return false;
        if (!moveHook_) DefaultShift(world, entity, shift);
        std::lock_guard lock(world.RegistryMutex());
        world.Registry().get_or_emplace<ZoneMember>(entity).zone = to;
        return true;
    }

    // Moves a zone's frame by hand (a game moving a body, or a test). Everything in the zone is shifted through the hook.
    void Rebase(World& world, std::uint32_t zone, DVec3 newOrigin, DQuat newRotation)
    {
        if (!Exists(zone)) return;
        const FrameShift shift = zones_[zone].frame.MoveTo(newOrigin, newRotation);
        ApplyShift(world, zone, shift);
    }

private:
    struct Zone {
        Frame frame;
        std::uint32_t id = 0;
        bool alive = true;
        const SpatialBody* body = nullptr;
    };

    [[nodiscard]] double RadiusFor(const SpatialBody* body) const noexcept
    {
        return body != nullptr ? std::min(limits_.zoneRadius, std::max(limits_.minimumRebaseDistance * 2.0, body->extent * limits_.bodyZoneFraction)) : limits_.zoneRadius;
    }
    [[nodiscard]] double RebaseFor(const SpatialBody* body) const noexcept
    {
        return body != nullptr ? std::min(limits_.rebaseDistance, std::max(limits_.minimumRebaseDistance, body->extent * limits_.bodyRebaseFraction)) : limits_.rebaseDistance;
    }
    [[nodiscard]] Zone NewZone(DVec3 world, const SpatialBody* body) const
    {
        Zone zone;
        zone.body = body;
        zone.frame = body != nullptr ? SurfaceFrame(*body, world) : Frame{world, DQuat{}};
        return zone;
    }
    [[nodiscard]] std::optional<std::uint32_t> NearestAnchored(DVec3 absolute, const std::vector<bool>& anchored) const
    {
        std::optional<std::uint32_t> best;
        double bestDistance = std::numeric_limits<double>::max();
        for (std::uint32_t i = 1; i < zones_.size() && i < anchored.size(); ++i) {
            if (!zones_[i].alive || !anchored[i]) continue;
            const double distance = Length(absolute - zones_[i].frame.origin);
            if (distance <= RadiusFor(zones_[i].body) && distance < bestDistance) { best = i; bestDistance = distance; }
        }
        return best;
    }
    // Without a physics hook an entity Transform is shifted into the new frame.
    void DefaultShift(World& world, entt::entity entity, const FrameShift& shift)
    {
        const DQuat relative{shift.rotation[0], shift.rotation[1], shift.rotation[2], shift.rotation[3]};
        std::lock_guard lock(world.RegistryMutex());
        auto& p = world.Registry().get<Transform>(entity).position;
        const DVec3 moved = relative.Rotate({double(p.x) - shift.translation.x, double(p.y) - shift.translation.y, double(p.z) - shift.translation.z});
        p = {static_cast<float>(moved.x), static_cast<float>(moved.y), static_cast<float>(moved.z)};
    }
    void ApplyShift(World& world, std::uint32_t zone, const FrameShift& shift)
    {
        if (shiftHook_) { shiftHook_(world, zone, shift); return; }
        const DQuat relative{shift.rotation[0], shift.rotation[1], shift.rotation[2], shift.rotation[3]};
        std::lock_guard lock(world.RegistryMutex());
        auto& registry = world.Registry();
        for (const auto entity : registry.view<Transform>()) {
            const auto* member = registry.try_get<ZoneMember>(entity);
            if ((member != nullptr ? member->zone : 0) != zone) continue;
            auto& p = registry.get<Transform>(entity).position;
            const DVec3 moved = relative.Rotate({double(p.x) - shift.translation.x, double(p.y) - shift.translation.y, double(p.z) - shift.translation.z});
            p = {static_cast<float>(moved.x), static_cast<float>(moved.y), static_cast<float>(moved.z)};
        }
    }

    ZoneLimits limits_;
    std::vector<Zone> zones_;
    std::deque<SpatialBody> bodies_; // stable addresses: zones point at their body
    ShiftHook shiftHook_;
    MoveHook moveHook_;
};
} // namespace ce::engine
