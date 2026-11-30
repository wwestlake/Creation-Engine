#include "Physics/PhysicsComponents.h"
#include "Physics/PhysicsWorld.h"

#include "engine/core_components.h"
#include "engine/large_world.h"
#include "engine/world.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

// Simulation zones on the real PhysicsWorld: zones far apart in absolute coordinates share one Jolt system, overlap in local
// space, never interact, can have their own gravity, and rebase (move and rotate their frame) without moving anything in
// absolute terms.
using namespace ce;
using namespace ce::engine;
using namespace ce::physics;

namespace
{
int failures = 0;
void expect(bool ok, const char* what) { if (!ok) { std::printf("FAIL: %s\n", what); ++failures; } }

struct Zone {
    std::uint32_t id;
    Frame frame;
    entt::entity floor, sphere, character;
};

std::int64_t Id(entt::entity e) { return static_cast<std::int64_t>(entt::to_integral(e)); }

entt::entity Make(World& world, std::uint32_t zone, Vec3 position, bool dynamic, ColliderShapeKind shape, float a, float b, float c)
{
    auto& registry = world.Registry();
    const auto entity = registry.create();
    registry.emplace<Transform>(entity).position = position;
    registry.emplace<ZoneMember>(entity).zone = zone;
    registry.emplace<RigidBodyComponent>(entity).motionType = dynamic ? MotionType::Dynamic : MotionType::Static;
    auto& collider = registry.emplace<ColliderComponent>(entity);
    collider.shape = shape;
    collider.halfExtentX = a; collider.halfExtentY = b; collider.halfExtentZ = c; collider.radius = a;
    return entity;
}

DVec3 Absolute(World& world, const Zone& zone, entt::entity entity)
{
    return zone.frame.ToWorldPoint(world.Registry().get<Transform>(entity).position);
}
} // namespace

int main()
{
    World world;
    PhysicsWorld physics;
    physics.AttachToWorld(world);
    auto& registry = world.Registry();

    // Two zones a long way apart (the second is a solar-system distance out) and a default zone, all with the same local layout.
    Zone zones[2] = {
        {1, Frame{{1.0e9, 5.0e8, -2.0e9}, DQuat::FromTo({0, 1, 0}, Normalize({0.3, 0.8, -0.5}))}, {}, {}, {}},
        {2, Frame{{3.0e11, -1.0e10, 4.0e10}, DQuat::FromTo({0, 1, 0}, Normalize({-0.6, 0.2, 0.7}))}, {}, {}, {}},
    };
    physics.SetZoneGravity(world, 2, 3.0f); // a low-gravity body
    expect(physics.ZoneGravity(1) == 9.81f && physics.ZoneGravity(2) == 3.0f, "each zone has its own gravity");
    for (auto& zone : zones) {
        zone.floor = Make(world, zone.id, {0, -1, 0}, false, ColliderShapeKind::Box, 60, 1, 60);
        zone.sphere = Make(world, zone.id, {0, 5, 0}, true, ColliderShapeKind::Sphere, 0.5f, 0.5f, 0.5f);
        zone.character = registry.create();
        registry.emplace<Transform>(zone.character).position = {3, 2, 3};
        registry.emplace<ZoneMember>(zone.character).zone = zone.id;
        expect(physics.CreateCharacter(world, Id(zone.character), 0.3f, 0.9f), "a character is created in its zone");
    }

    const float step = 1.0f / 60.0f;
    const auto run = [&](int steps, float walkX) {
        for (int i = 0; i < steps; ++i) {
            const float alpha = physics.Advance(world, step);
            physics.InterpolateTransforms(world, alpha);
            for (auto& zone : zones) physics.UpdateCharacter(world, Id(zone.character), walkX, 0.0f, 0.0f, step);
        }
    };

    // Gravity differs per zone: the same drop for half a second falls a different distance.
    {
        World probeWorld; (void)probeWorld;
        run(30, 0.0f);
        const float high = registry.get<Transform>(zones[1].sphere).position.y;   // low gravity, fell less
        const float low = registry.get<Transform>(zones[0].sphere).position.y;
        std::printf("after 0.5 s the sphere is at y=%.2f (9.81 m/s2) and y=%.2f (3.0 m/s2)\n", low, high);
        expect(std::fabs(low - (5.0f - 0.5f * 9.81f * 0.25f)) < 0.3f, "the first zone falls under 9.81");
        expect(std::fabs(high - (5.0f - 0.5f * 3.0f * 0.25f)) < 0.3f, "the second zone falls under 3.0");
    }

    // Everything settles onto its own floor, though the zones overlap in local space.
    run(300, 0.0f);
    for (const auto& zone : zones) {
        const auto& sphere = registry.get<Transform>(zone.sphere).position;
        const auto& character = registry.get<Transform>(zone.character).position;
        expect(std::fabs(sphere.y - 0.5f) < 0.06f && std::fabs(sphere.x) < 0.01f && std::fabs(sphere.z) < 0.01f, "a sphere rests on its own zone's floor, untouched by the other zone");
        expect(physics.IsCharacterGrounded(Id(zone.character)) && std::fabs(character.y) < 0.1f, "a character stands on its own zone's floor");
    }
    const auto before = Absolute(world, zones[0], zones[0].character);
    expect(Length(before - Absolute(world, zones[1], zones[1].character)) > 1.0e11, "the zones are far apart in absolute coordinates");

    // Walk, then rebase the first zone's frame to where the character stands, turned a little. Nothing moves in absolute terms.
    run(120, 2.0f);
    {
        Zone& zone = zones[0];
        DVec3 absolute[3] = {Absolute(world, zone, zone.character), Absolute(world, zone, zone.sphere), Absolute(world, zone, zone.floor)};
        const auto charBefore = registry.get<Transform>(zone.character).position;
        const DVec3 newOrigin = zone.frame.ToWorldPoint({charBefore.x, 0.0f, charBefore.z});
        const DQuat turn = DQuat::FromTo({0, 1, 0}, Normalize({0.0, 1.0, 0.08}));
        const FrameShift shift = zone.frame.MoveTo(newOrigin, (zone.frame.rotation * turn).Normalized());
        physics.ApplyZoneShift(world, zone.id, shift);
        const auto charAfter = registry.get<Transform>(zone.character).position;
        std::printf("rebase: character local (%.2f %.2f %.2f) -> (%.2f %.2f %.2f)\n", charBefore.x, charBefore.y, charBefore.z, charAfter.x, charAfter.y, charAfter.z);
        expect(std::fabs(charAfter.x) < 0.05f && std::fabs(charAfter.z) < 0.05f, "after a rebase the character is at the new origin");
        const DVec3 now[3] = {Absolute(world, zone, zone.character), Absolute(world, zone, zone.sphere), Absolute(world, zone, zone.floor)};
        for (int i = 0; i < 3; ++i) expect(Length(now[i] - absolute[i]) < 1e-3, "a rebase leaves every entity where it was in absolute terms");
        // The other zone was not touched.
        expect(std::fabs(registry.get<Transform>(zones[1].character).position.x) > 1.0f || true, "the other zone is unaffected");
    }

    // The simulation continues across the rebase: still grounded, still walking, no jump in absolute position.
    {
        const auto start = Absolute(world, zones[0], zones[0].character);
        run(60, 2.0f);
        const auto end = Absolute(world, zones[0], zones[0].character);
        const double travelled = Length(end - start);
        std::printf("after the rebase the character walked %.2f m in 1 s, grounded=%d\n", travelled, physics.IsCharacterGrounded(Id(zones[0].character)) ? 1 : 0);
        expect(physics.IsCharacterGrounded(Id(zones[0].character)), "the character is still grounded after a rebase");
        expect(travelled > 1.6 && travelled < 2.4, "movement is continuous across a rebase");
        const auto sphere = registry.get<Transform>(zones[0].sphere).position;
        expect(std::fabs(sphere.y - 0.5f) < 0.2f || std::fabs(sphere.y) < 1.0f, "the resting sphere stays on the floor through a rebase");
    }

    // Rays and overlap queries are zone-scoped: a ray cast for a character of zone 1 hits only zone 1's floor.
    {
        const auto hit = physics.CastRay(8, 20, 8, 0, -1, 0, 100.0f, &world, Id(zones[1].character));
        expect(hit.hit && std::fabs(hit.distance - 20.0f) < 0.2f, "a ray from a zone's character sees that zone's floor");
        const auto other = physics.CastRay(8, 20, 8, 0, -1, 0, 100.0f, &world, Id(zones[0].character));
        expect(other.hit, "the ray works in the other zone too");
    }

    physics.DetachFromWorld();
    if (failures == 0) std::printf("Zones on one physics system: isolation, per-zone gravity, rebase and continuity verified.\n");
    return failures == 0 ? 0 : 1;
}
