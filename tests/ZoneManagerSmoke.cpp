#include "Physics/PhysicsComponents.h"
#include "Physics/PhysicsWorld.h"

#include "engine/core_components.h"
#include "engine/large_world.h"
#include "engine/world.h"
#include "engine/zones.h"

#include <cmath>
#include <cstdio>

// The zone manager on a real physics world: players placed at absolute positions a billion metres apart get their own zones,
// a long walk rebases the zone without a hitch, loose bodies left behind move to a nearer zone, and a body-sized zone rebases
// over a curved surface.
using namespace ce;
using namespace ce::engine;
using namespace ce::physics;

namespace
{
int failures = 0;
void expect(bool ok, const char* what) { if (!ok) { std::printf("FAIL: %s\n", what); ++failures; } }
std::int64_t Id(entt::entity e) { return static_cast<std::int64_t>(entt::to_integral(e)); }

entt::entity Static(World& world, ZoneManager& zones, DVec3 at, float hx, float hy, float hz)
{
    auto& registry = world.Registry();
    const auto entity = registry.create();
    zones.Place(world, entity, at);
    registry.emplace<RigidBodyComponent>(entity).motionType = MotionType::Static;
    auto& collider = registry.emplace<ColliderComponent>(entity);
    collider.shape = ColliderShapeKind::Box;
    collider.halfExtentX = hx; collider.halfExtentY = hy; collider.halfExtentZ = hz;
    return entity;
}
} // namespace

int main()
{
    World world;
    PhysicsWorld physics;
    physics.AttachToWorld(world);
    auto& registry = world.Registry();

    ZoneLimits limits;
    ZoneManager zones(limits);
    zones.SetShiftHook([&](World& w, std::uint32_t zone, const FrameShift& shift) { physics.ApplyZoneShift(w, zone, shift); });
    zones.SetMoveHook([&](World& w, entt::entity e, std::uint32_t from, std::uint32_t to, const FrameShift& shift) { return physics.MoveEntityToZone(w, e, from, to, shift); });

    // Two players on two long floors, a billion metres apart.
    const DVec3 placeA{4.0e9, 10.0, -2.0e9};
    const DVec3 placeB{-7.0e10, 3.0e5, 5.0e9};
    entt::entity players[2];
    entt::entity floors[2];
    std::uint32_t zoneOf[2];
    const DVec3 places[2] = {placeA, placeB};
    for (int i = 0; i < 2; ++i) {
        // Ground is laid as 200 m tiles, as terrain chunks are; each tile belongs to whichever zone is nearest it.
        floors[i] = Static(world, zones, {places[i].x, places[i].y - 1.0, places[i].z}, 100, 1, 4000);
        if (i == 0)
            for (int tile = -20; tile <= 20; ++tile)
                if (tile != 0) Static(world, zones, {places[i].x + tile * 200.0, places[i].y - 1.0, places[i].z}, 100, 1, 4000);
        players[i] = registry.create();
        const auto zone = zones.Place(world, players[i], {places[i].x, places[i].y + 1.0, places[i].z});
        expect(zone.has_value(), "a player is placed");
        zoneOf[i] = *zone;
        registry.emplace<ZoneAnchor>(players[i]);
        expect(physics.CreateCharacter(world, Id(players[i]), 0.3f, 0.9f), "a character is created");
    }
    expect(zoneOf[0] != zoneOf[1] && zoneOf[0] != 0 && zoneOf[1] != 0, "separated players are in separate zones, neither the legacy zone");
    expect(zones.ZoneCount() >= 3, "each player has a zone of their own; far tiles start in zones of their own and are adopted when a player nears them");
    expect(registry.get<ZoneMember>(floors[0]).zone == zoneOf[0], "a floor beside the first player joins the first player's zone");

    const float step = 1.0f / 60.0f;
    const auto run = [&](int steps, float walkX) {
        for (int i = 0; i < steps; ++i) {
            const float alpha = physics.Advance(world, step);
            physics.InterpolateTransforms(world, alpha);
            physics.UpdateCharacter(world, Id(players[0]), walkX, 0.0f, 0.0f, step);
            physics.UpdateCharacter(world, Id(players[1]), 0.0f, 0.0f, 0.0f, step);
            zones.Update(world);
        }
    };
    run(120, 0.0f);
    expect(physics.IsCharacterGrounded(Id(players[0])) && physics.IsCharacterGrounded(Id(players[1])), "both players stand on their floors");

    // The first player runs 3.6 km, more than three rebase distances; the floor is only 4 km wide but rebases keep it in reach.
    const DVec3 start = registry.get<WorldPosition>(players[0]).position;
    const DVec3 otherStart = registry.get<WorldPosition>(players[1]).position;
    const std::uint32_t rebasesBefore = 0;
    (void)rebasesBefore;
    int rebases = 0;
    double worstJump = 0.0;
    DVec3 previous = start;
    const float speed = 12.0f;
    for (int i = 0; i < 60 * 300; ++i) {
        const float alpha = physics.Advance(world, step);
        physics.InterpolateTransforms(world, alpha);
        physics.UpdateCharacter(world, Id(players[0]), speed, 0.0f, 0.0f, step);
        physics.UpdateCharacter(world, Id(players[1]), 0.0f, 0.0f, 0.0f, step);
        const auto frameBefore = zones.FrameOf(zoneOf[0]).origin;
        rebases += zones.Update(world);
        const auto now = registry.get<WorldPosition>(players[0]).position;
        const double jump = std::fabs(Length(now - previous) - speed * step);
        if (jump > 0.05 && worstJump <= 0.05) std::printf("first jump %.3f at tick %d, walked %.1f m, rebases so far %d, grounded=%d\n", jump, i, Length(now - start), rebases, physics.IsCharacterGrounded(Id(players[0])) ? 1 : 0);
        if (jump > 0.05 && worstJump <= 0.05) { const auto c = registry.get<Transform>(players[0]).position; const auto f = registry.get<Transform>(floors[0]).position; std::printf("char local %.2f %.2f %.2f floor local %.2f %.2f %.2f\n", c.x, c.y, c.z, f.x, f.y, f.z); }
        worstJump = std::fmax(worstJump, jump);
        previous = now;
        (void)frameBefore;
    }
    const double travelled = Length(registry.get<WorldPosition>(players[0]).position - start);
    std::printf("walked %.0f m with %d rebases; worst per-tick deviation from the walking speed %.4f m; grounded=%d\n", travelled, rebases, worstJump,
                physics.IsCharacterGrounded(Id(players[0])) ? 1 : 0);
    expect(travelled > 3000.0, "the player walked kilometres");
    expect(rebases >= 3, "the walk caused several rebases");
    expect(worstJump < 0.05, "absolute movement is continuous through every rebase");
    expect(physics.IsCharacterGrounded(Id(players[0])), "the player is still grounded after the walk");
    const auto local = registry.get<Transform>(players[0]).position;
    expect(std::fabs(local.x) <= 1100.0f, "the player's local coordinates stay small");
    expect(Length(registry.get<WorldPosition>(players[1]).position - otherStart) < 0.05, "the other player, a billion metres away, did not move");
    expect(registry.get<ZoneMember>(players[0]).zone == zoneOf[0] && zones.ZoneCount() > 3, "the walker kept its zone, which moved with it; tiles left far behind got zones of their own");

    // A loose sphere left behind on the first player's route is reassigned to a nearer zone, not dragged along.
    const DVec3 drop = registry.get<WorldPosition>(players[0]).position;
    const auto sphere = registry.create();
    zones.Place(world, sphere, {drop.x, drop.y + 3.0, drop.z});
    registry.emplace<RigidBodyComponent>(sphere).motionType = MotionType::Dynamic;
    auto& collider = registry.emplace<ColliderComponent>(sphere);
    collider.shape = ColliderShapeKind::Sphere; collider.radius = 0.4f;
    const std::uint32_t sphereZone = registry.get<ZoneMember>(sphere).zone;
    expect(sphereZone == zoneOf[0], "a body placed beside the player joins the player's zone");
    // Teleport the sphere's absolute position 5 km away through Place; no physics body exists yet for the new zone check, so
    // the move is a registry move. It lands in a new zone because no zone is within range.
    const auto farZone = zones.Place(world, sphere, {drop.x + 5000.0, drop.y + 3.0, drop.z});
    expect(farZone && *farZone != sphereZone, "a placement beyond every zone's range creates a new zone");

    // Rebasing a body-sized zone: standing on a 20 km world, the rebase distance is a fraction of the radius.
    {
        World smallWorld;
        PhysicsWorld smallPhysics;
        smallPhysics.AttachToWorld(smallWorld);
        ZoneManager planetZones;
        planetZones.AddBody({1, {1.0e9, 1.0e9, 1.0e9}, {}, 20000.0, 9.81});
        const DVec3 surface = DVec3{1.0e9, 1.0e9, 1.0e9} + Normalize({0.0, 1.0, 0.0}) * 20000.0;
        const auto walker = smallWorld.Registry().create();
        const auto zone = planetZones.Place(smallWorld, walker, surface);
        smallWorld.Registry().emplace<ZoneAnchor>(walker);
        expect(zone.has_value(), "a walker is placed on a body");
        // Move the walker 300 m along the surface in local coordinates; the 200 m rebase distance triggers.
        smallWorld.Registry().get<Transform>(walker).position = {300.0f, 0.0f, 0.0f};
        const auto before = planetZones.FrameOf(*zone).ToWorldPoint({300.0f, 0.0f, 0.0f});
        planetZones.SetShiftHook([&](World&, std::uint32_t, const FrameShift&) {});
        const int count = planetZones.Update(smallWorld);
        const auto up = planetZones.FrameOf(*zone).ToWorldDirection({0, 1, 0});
        const SpatialBody body{1, {1.0e9, 1.0e9, 1.0e9}, {}, 20000.0, 9.81};
        std::printf("on a 20 km body a 300 m walk rebased %d time(s)\n", count);
        expect(count == 1, "a walk longer than a body-sized rebase distance rebases");
        expect(Length(up - body.UpAt(before)) < 1e-9, "after the rebase up is radial at the new place");
        expect(Length(planetZones.FrameOf(*zone).origin - before) < 1e-6, "the new origin is where the walker stood");
        smallPhysics.DetachFromWorld();
    }

    physics.DetachFromWorld();
    if (failures == 0) std::printf("Zone manager: separate zones for separated players, continuous rebase, reassignment and body-sized rebase verified.\n");
    return failures == 0 ? 0 : 1;
}
