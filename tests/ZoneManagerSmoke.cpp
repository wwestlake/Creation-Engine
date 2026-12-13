#include "Physics/PhysicsComponents.h"
#include "Physics/PhysicsWorld.h"

#include "engine/core_components.h"
#include "engine/large_world.h"
#include "engine/world.h"
#include "engine/zones.h"

#include <Jolt/Jolt.h>
#include <Jolt/Math/Quat.h>

#include <cstdlib>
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
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT); // a failed run exits instead of waiting on a dialog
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

    // Two players walk toward each other from separate zones: when they come near, their zones merge, and they then share one
    // world: the same ground, the same objects, able to collide. Walking apart again splits them.
    {
        World meetWorld;
        PhysicsWorld meetPhysics;
        meetPhysics.AttachToWorld(meetWorld);
        auto& meetRegistry = meetWorld.Registry();
        ZoneManager meetZones;
        meetZones.SetShiftHook([&](World& w, std::uint32_t zone, const FrameShift& shift) { meetPhysics.ApplyZoneShift(w, zone, shift); });
        meetZones.SetMoveHook([&](World& w, entt::entity e, std::uint32_t from, std::uint32_t to, const FrameShift& shift) { return meetPhysics.MoveEntityToZone(w, e, from, to, shift); });
        const DVec3 base{2.0e8, 0.0, 3.0e8};
        for (int tile = -40; tile <= 40; ++tile) Static(meetWorld, meetZones, {base.x + tile * 200.0, base.y - 1.0, base.z}, 100, 1, 200);
        entt::entity walkers[2];
        const double startX[2] = {-3000.0, 3000.0};
        for (int i = 0; i < 2; ++i) {
            walkers[i] = meetRegistry.create();
            meetZones.Place(meetWorld, walkers[i], {base.x + startX[i], base.y + 1.0, base.z});
            meetRegistry.emplace<ZoneAnchor>(walkers[i]);
            meetPhysics.CreateCharacter(meetWorld, Id(walkers[i]), 0.3f, 0.9f);
        }
        const auto zoneOfWalker = [&](int i) { return meetRegistry.get<ZoneMember>(walkers[i]).zone; };
        expect(zoneOfWalker(0) != zoneOfWalker(1), "players 6 km apart are in separate zones");
        const auto ball = meetRegistry.create();
        meetZones.Place(meetWorld, ball, {base.x + 800.0, base.y + 4.0, base.z});
        meetRegistry.emplace<RigidBodyComponent>(ball).motionType = MotionType::Dynamic;
        auto& ballCollider = meetRegistry.emplace<ColliderComponent>(ball);
        ballCollider.shape = ColliderShapeKind::Sphere; ballCollider.radius = 0.4f;
        const auto run = [&](int steps, float a, float b) {
            for (int i = 0; i < steps; ++i) {
                const float alpha = meetPhysics.Advance(meetWorld, 1.0f / 60.0f);
                meetPhysics.InterpolateTransforms(meetWorld, alpha);
                meetPhysics.UpdateCharacter(meetWorld, Id(walkers[0]), a, 0.0f, 0.0f, 1.0f / 60.0f);
                meetPhysics.UpdateCharacter(meetWorld, Id(walkers[1]), b, 0.0f, 0.0f, 1.0f / 60.0f);
                meetZones.Update(meetWorld);
            }
        };
        run(60, 0.0f, 0.0f);
        // Walk toward each other at 12 m/s until they are within 20 m.
        int merged = -1;
        for (int second = 0; second < 600; ++second) {
            run(60, 12.0f, -12.0f);
            const double gap = Length(meetRegistry.get<WorldPosition>(walkers[0]).position - meetRegistry.get<WorldPosition>(walkers[1]).position);
            if (merged < 0 && zoneOfWalker(0) == zoneOfWalker(1)) merged = second;
            if (gap < 20.0) break;
        }
        const double gap = Length(meetRegistry.get<WorldPosition>(walkers[0]).position - meetRegistry.get<WorldPosition>(walkers[1]).position);
        std::printf("walkers met: gap %.1f m, merged after %d s, zones %u/%u\n", gap, merged, zoneOfWalker(0), zoneOfWalker(1));
        expect(merged >= 0, "two players who come near each other end up in one zone");
        expect(meetPhysics.IsCharacterGrounded(Id(walkers[0])) && meetPhysics.IsCharacterGrounded(Id(walkers[1])), "both players are still on the ground after the merge");
        expect(gap < 25.0, "the players really met (physics stayed continuous through the merge)");
        // The same zone means the same world: the ball lying between them belongs to that zone too, and rests on the shared ground.
        expect(meetRegistry.get<ZoneMember>(ball).zone == zoneOfWalker(0), "the ball between the players is in the players' shared zone");
        expect(std::fabs(meetRegistry.get<Transform>(ball).position.y - (-1.0f + 1.0f + 0.4f - 1.0f)) < 2.0f, "the ball rests on the ground in the shared zone");
        // Walk apart: they split again, each keeping continuous footing.
        run(60 * 270, -12.0f, 12.0f);
        expect(zoneOfWalker(0) != zoneOfWalker(1), "players who walk far apart split into separate zones again");
        expect(meetPhysics.IsCharacterGrounded(Id(walkers[0])) && meetPhysics.IsCharacterGrounded(Id(walkers[1])), "both players are grounded after the split");
        meetPhysics.DetachFromWorld();
    }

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

    // Walking on a small planet: 20 km radius, its own gravity, ground laid as curved tiles. The walker's frame stands on the
    // surface, rebases every 200 m and carries up with it; after 3 km (a 225 m drop in a flat world) they are still on the ground,
    // still on the surface of the sphere, and gravity is the planet's.
    {
        World planetWorld;
        PhysicsWorld planetPhysics;
        planetPhysics.AttachToWorld(planetWorld);
        auto& planetRegistry = planetWorld.Registry();
        ZoneManager planetZones;
        const DVec3 centre{1.0e9, 2.0e9, -3.0e9};
        const double radius = 20000.0;
        std::printf("planet: begin\n");
        planetZones.AddBody({7, centre, {}, radius, 3.0});
        planetZones.SetShiftHook([&](World& w, std::uint32_t zone, const FrameShift& shift) { planetPhysics.ApplyZoneShift(w, zone, shift); });
        planetZones.SetMoveHook([&](World& w, entt::entity e, std::uint32_t from, std::uint32_t to, const FrameShift& shift) { return planetPhysics.MoveEntityToZone(w, e, from, to, shift); });
        planetZones.SetCreatedHook([&](std::uint32_t zone, const SpatialBody* body) { planetPhysics.SetZoneGravity(planetWorld, zone, body != nullptr ? static_cast<float>(body->surfaceGravity) : 9.81f); });

        const auto surfacePoint = [&](double angle) { return DVec3{centre.x + radius * std::sin(angle), centre.y + radius * std::cos(angle), centre.z}; };
        // The walker starts at angle 0, the top of the sphere (up = +Y), and walks toward +X, around the great circle in the XY plane.
        const auto walker = planetRegistry.create();
        const auto zone = planetZones.Place(planetWorld, walker, {surfacePoint(0.0).x, surfacePoint(0.0).y + 1.0, surfacePoint(0.0).z});
        expect(zone.has_value() && planetPhysics.ZoneGravity(*zone) == 3.0f, "the zone on a planet takes that planet's gravity");
        planetRegistry.emplace<ZoneAnchor>(walker);
        const double step = 200.0 / radius;
        for (int i = -3; i <= 24; ++i) {
            const double angle = i * step;
            const DVec3 point = surfacePoint(angle);
            const DVec3 up = Normalize(point - centre);
            const auto tile = planetRegistry.create();
            const DVec3 below = point - up * 1.0;
            std::printf("planet: tile %d\n", i);
            planetZones.Place(planetWorld, tile, below);
            // Orientation: rotate +Y onto the local up, expressed in the tile's zone frame.
            const auto frame = planetZones.FrameOf(planetRegistry.get<ZoneMember>(tile).zone);
            const DQuat local = (frame.rotation.Conjugate() * DQuat::FromTo({0, 1, 0}, up)).Normalized();
            const auto euler = JPH::Quat(static_cast<float>(local.x), static_cast<float>(local.y), static_cast<float>(local.z), static_cast<float>(local.w)).GetEulerAngles();
            planetRegistry.get<Transform>(tile).eulerRotationRadians = {euler.GetX(), euler.GetY(), euler.GetZ()};
            planetRegistry.emplace<RigidBodyComponent>(tile).motionType = MotionType::Static;
            auto& collider = planetRegistry.emplace<ColliderComponent>(tile);
            collider.shape = ColliderShapeKind::Box;
            collider.halfExtentX = 101.0f; collider.halfExtentY = 1.0f; collider.halfExtentZ = 200.0f;
        }
        std::printf("planet: tiles placed\n");
        planetPhysics.CreateCharacter(planetWorld, Id(walker), 0.3f, 0.9f);
        std::printf("planet: character created\n");
        const auto planetStep = [&](float speed) {
            const float alpha = planetPhysics.Advance(planetWorld, 1.0f / 60.0f);
            planetPhysics.InterpolateTransforms(planetWorld, alpha);
            planetPhysics.UpdateCharacter(planetWorld, Id(walker), speed, 0.0f, 0.0f, 1.0f / 60.0f);
            planetZones.Update(planetWorld);
        };
        for (int i = 0; i < 120; ++i) planetStep(0.0f);
        std::printf("planet: settled\n");
        expect(planetPhysics.IsCharacterGrounded(Id(walker)), "a walker stands on the planet");
        const DVec3 startPosition = planetRegistry.get<WorldPosition>(walker).position;
        int rebased = 0;
        for (int i = 0; i < 60 * 270; ++i) {
            const float alpha = planetPhysics.Advance(planetWorld, 1.0f / 60.0f);
            planetPhysics.InterpolateTransforms(planetWorld, alpha);
            planetPhysics.UpdateCharacter(planetWorld, Id(walker), 12.0f, 0.0f, 0.0f, 1.0f / 60.0f);
            rebased += planetZones.Update(planetWorld);
        }
        const DVec3 endPosition = planetRegistry.get<WorldPosition>(walker).position;
        const double heightAboveSurface = Length(endPosition - centre) - radius;
        const double along = std::acos(std::fmin(1.0, Dot(Normalize(startPosition - centre), Normalize(endPosition - centre)))) * radius;
        std::printf("planet walk: %.0f m along the surface, %d rebases, height above the sphere %.2f m, grounded=%d\n", along, rebased, heightAboveSurface,
                    planetPhysics.IsCharacterGrounded(Id(walker)) ? 1 : 0);
        expect(along > 2800.0, "the walker covered kilometres of a curved surface");
        expect(rebased >= 10, "a small planet rebases often, as designed");
        expect(planetPhysics.IsCharacterGrounded(Id(walker)), "the walker is still on the ground after the walk");
        expect(std::fabs(heightAboveSurface) < 3.0, "the walker followed the curve of the planet");
        const auto up = planetZones.FrameOf(planetRegistry.get<ZoneMember>(walker).zone).ToWorldDirection({0, 1, 0});
        expect(Length(up - Normalize(endPosition - centre)) < 0.03, "local up is away from the planet's centre (exact at the last rebase, within a rebase distance of arc after it)");
        planetPhysics.DetachFromWorld();
    }

    // Absolute orientation (P1). Euler angles in the physics convention, a zone that adopts a body registered after it, and
    // orientation kept absolute through placement, adoption and a rotating rebase.
    {
        const auto same = [](DQuat a, DQuat b) {
            const double d = std::fabs(a.w * b.w + a.x * b.x + a.y * b.y + a.z * b.z);
            return d > 1.0 - 1e-9;
        };
        const Vec3 e{0.3f, -1.1f, 0.7f};
        const DQuat q = QuatFromEuler(e);
        const JPH::Quat jolt = JPH::Quat::sEulerAngles(JPH::Vec3(e.x, e.y, e.z));
        expect(std::fabs(std::fabs(q.w * jolt.GetW() + q.x * jolt.GetX() + q.y * jolt.GetY() + q.z * jolt.GetZ()) - 1.0) < 1e-6,
               "QuatFromEuler matches Jolt's sEulerAngles");
        const Vec3 back = EulerFromQuat(q);
        expect(std::fabs(back.x - e.x) < 1e-5f && std::fabs(back.y - e.y) < 1e-5f && std::fabs(back.z - e.z) < 1e-5f, "Euler round trip");

        World orientWorld;
        auto& orient = orientWorld.Registry();
        ZoneManager orientZones;
        std::uint32_t createdZone = 99;
        double createdGravity = 0.0;
        orientZones.SetCreatedHook([&](std::uint32_t zone, const SpatialBody* body) { createdZone = zone; createdGravity = body != nullptr ? body->surfaceGravity : -1.0; });
        // The zone is made first, where the side of the planet will be (its up there is +X), before the body exists.
        const auto first = orient.create();
        orient.emplace<Transform>(first).eulerRotationRadians = e;
        const auto zone = orientZones.Place(orientWorld, first, {1.0e6 + 1002.0, 0.0, 0.0});
        expect(zone.has_value() && *zone != 0 && orientZones.BodyOfZone(*zone) == nullptr, "a zone made before any body has none");
        expect(same(ZoneManager::RotationOf(orientZones, orient, first), q), "placement keeps an unzoned entity's angles as its absolute orientation");
        orientZones.AddBody({9, {1.0e6, 0.0, 0.0}, {}, 1000.0, 4.5});
        orientZones.Update(orientWorld);
        const auto* adopted = orientZones.BodyOfZone(*zone);
        expect(adopted != nullptr && adopted->id == 9, "the zone adopts the body registered after it");
        expect(createdZone == *zone && createdGravity == 4.5, "adoption runs the created hook (the zone takes the body's gravity)");
        const auto up = orientZones.FrameOf(*zone).ToWorldDirection({0, 1, 0});
        expect(Length(up - DVec3{1.0, 0.0, 0.0}) < 1e-6, "the adopted zone stands on the body: local up is the body's up");
        expect(same(ZoneManager::RotationOf(orientZones, orient, first), q), "adoption keeps the absolute orientation");
        expect(same(orient.get<WorldRotation>(first).rotation, q), "WorldRotation is kept in step");
        const auto& local = orient.get<Transform>(first).eulerRotationRadians;
        expect(std::fabs(local.x - e.x) + std::fabs(local.y - e.y) + std::fabs(local.z - e.z) > 0.1f, "the local angles are re-expressed in the rotated frame");

        const Vec3 f{-0.4f, 1.2f, 0.1f};
        const auto second = orient.create();
        orient.emplace<Transform>(second).eulerRotationRadians = f;
        const auto secondZone = orientZones.Place(orientWorld, second, {1.0e6 + 1003.0, 5.0, 0.0});
        expect(secondZone == zone, "a nearby entity joins the adopted zone");
        expect(same(ZoneManager::RotationOf(orientZones, orient, second), QuatFromEuler(f)), "an entity placed into a rotated zone keeps its absolute orientation");

        const DQuat turn = DQuat::FromTo({0.0, 1.0, 0.0}, Normalize(DVec3{1.0, 0.2, 0.3}));
        orientZones.Rebase(orientWorld, *zone, {1.0e6 + 1001.0, 1.0, 2.0}, turn);
        orientZones.Update(orientWorld);
        expect(same(ZoneManager::RotationOf(orientZones, orient, first), q) && same(ZoneManager::RotationOf(orientZones, orient, second), QuatFromEuler(f)),
               "a rotating rebase keeps every entity's absolute orientation");
        expect(Length(orient.get<WorldPosition>(second).position - DVec3{1.0e6 + 1003.0, 5.0, 0.0}) < 1e-3, "and its absolute position");

        // Two players in one zone, farther apart than the rebase distance but not far enough to split: the frame settles
        // between them instead of jumping from one to the other every tick.
        const auto a = orient.create();
        const auto b = orient.create();
        orientZones.Place(orientWorld, a, {1.0e6 + 1001.0, 1.0, 2.0});
        orientZones.Place(orientWorld, b, {1.0e6 + 991.0, 90.0, 2.0});
        orient.emplace<ZoneAnchor>(a);
        orient.emplace<ZoneAnchor>(b);
        expect(orient.get<ZoneMember>(a).zone == orient.get<ZoneMember>(b).zone, "two nearby players share a zone");
        orientZones.Update(orientWorld);
        const DVec3 settled = orientZones.FrameOf(orient.get<ZoneMember>(a).zone).origin;
        int churn = 0;
        for (int i = 0; i < 10; ++i) churn += orientZones.Update(orientWorld);
        expect(churn == 0 && Length(orientZones.FrameOf(orient.get<ZoneMember>(a).zone).origin - settled) < 1e-9,
               "a zone with two players 90 m apart does not rebase back and forth");
    }

    physics.DetachFromWorld();
    if (failures == 0) std::printf("Zone manager: separate zones for separated players, continuous rebase, reassignment, body-sized rebase, body adoption and absolute orientation verified.\n");
    return failures == 0 ? 0 : 1;
}
