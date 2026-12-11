#include "Water/Water.h"
#include <vector>
#include "Physics/PhysicsWorld.h"
#include "Physics/PhysicsComponents.h"
#include "Scene/GeneratedGeometry.h"

#include "engine/core_components.h"
#include "engine/world.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>

// Phase 5 of the Jolt vendoring plan: a real, end-to-end proof, not just
// "it compiles" -- a static ground box and a dynamic sphere placed above
// it, both configured purely through the RigidBodyComponent/
// ColliderComponent pair a Schematic's config nodes would set (see
// PhysicsComponents.h), driven through many real PhysicsWorld::Advance()
// calls, asserting the sphere actually falls and settles to rest on the
// ground -- and that an OnCollisionEvent-shaped contact-begin event
// actually fires when it lands.

namespace {
void Fail(const char* message) {
    std::fprintf(stderr, "PhysicsWorldSmoke failure: %s\n", message);
    std::exit(1);
}
} // namespace

int main() {
    ce::engine::World world;
    ce::physics::PhysicsWorld physics;
    physics.AttachToWorld(world);

    // Static ground: a flat box centered at the origin, top surface at y=0.
    const auto ground = world.Registry().create();
    {
        auto& transform = world.Registry().emplace<ce::engine::Transform>(ground);
        transform.position = { 0.0f, -1.0f, 0.0f };
        auto& rigidBody = world.Registry().emplace<ce::physics::RigidBodyComponent>(ground);
        rigidBody.motionType = ce::physics::MotionType::Static;
        auto& collider = world.Registry().emplace<ce::physics::ColliderComponent>(ground);
        collider.shape = ce::physics::ColliderShapeKind::Box;
        collider.halfExtentX = 50.0f;
        collider.halfExtentY = 1.0f;
        collider.halfExtentZ = 50.0f;
    }

    // Dynamic sphere, dropped from well above the ground.
    const auto ballEntity = world.Registry().create();
    {
        auto& transform = world.Registry().emplace<ce::engine::Transform>(ballEntity);
        transform.position = { 0.0f, 10.0f, 0.0f };
        auto& rigidBody = world.Registry().emplace<ce::physics::RigidBodyComponent>(ballEntity);
        rigidBody.motionType = ce::physics::MotionType::Dynamic;
        rigidBody.mass = 1.0f;
        rigidBody.restitution = 0.1f; // low bounce -- settles quickly for a short, deterministic test.
        auto& collider = world.Registry().emplace<ce::physics::ColliderComponent>(ballEntity);
        collider.shape = ce::physics::ColliderShapeKind::Sphere;
        collider.radius = 0.5f;
    }

    bool sawCollisionBegin = false;
    // 5 real seconds of simulation, advanced in the same "real elapsed
    // seconds per callback" shape MainComponent::timerCallback will use --
    // several fixed 1/60s steps happen inside each Advance() call.
    for (int frame = 0; frame < 150; ++frame) {
        const float alpha = physics.Advance(world, 1.0f / 30.0f);
        (void) alpha;
        for (const auto& event : physics.DrainCollisionEvents()) {
            if (event.kind == ce::physics::CollisionEvent::Kind::Begin)
                sawCollisionBegin = true;
        }
    }
    physics.InterpolateTransforms(world, 1.0f);

    if (!sawCollisionBegin)
        Fail("expected the falling sphere to fire a collision-begin event against the ground.");

    const auto& transform = world.Registry().get<ce::engine::Transform>(ballEntity);
    // Expected resting height: ground top (y=0) + sphere radius (0.5).
    const float expectedRestY = 0.5f;
    const float error = std::fabs(transform.position.y - expectedRestY);
    if (error > 0.1f) {
        std::fprintf(stderr, "sphere did not settle at the expected height: got y=%.4f, expected ~%.4f\n",
                     transform.position.y, expectedRestY);
        return 1;
    }
    if (std::fabs(transform.position.x) > 0.01f || std::fabs(transform.position.z) > 0.01f) {
        Fail("sphere drifted horizontally with no lateral force ever applied -- unexpected.");
    }

    // A generated convex body falls against the same authored ground.
    const auto generated = world.Registry().create();
    world.Registry().emplace<ce::engine::Transform>(generated).position = {2.0f, 4.0f, 0.0f};
    auto data = std::make_shared<ce::scene::GeometryData>();
    data->vertices = {
        {{-0.4f, -0.4f, -0.4f}, {0, 1, 0}, {0, 0}},
        {{ 0.4f, -0.4f, -0.4f}, {0, 1, 0}, {0, 0}},
        {{ 0.0f, -0.4f,  0.4f}, {0, 1, 0}, {0, 0}},
        {{ 0.0f,  0.4f,  0.0f}, {0, 1, 0}, {0, 0}}
    };
    data->indices = {0, 1, 2, 0, 3, 1, 1, 3, 2, 2, 3, 0};
    const auto id = static_cast<std::int64_t>(entt::to_integral(generated));
    const ce::scene::GeneratedCollider hull{data, ce::scene::GeneratedCollisionKind::dynamicConvex};
    if (!physics.ReplaceGeneratedCollision(world, id, &hull)) Fail("generated convex geometry was rejected");
    for (int frame = 0; frame < 120; ++frame) physics.Advance(world, 1.0f / 30.0f);
    physics.InterpolateTransforms(world, 1.0f);
    const auto height = world.Registry().get<ce::engine::Transform>(generated).position.y;
    if (height < -0.1f || height > 0.8f) Fail("generated convex body did not settle on the authored ground");

    auto invalid = std::make_shared<ce::scene::GeometryData>(*data);
    invalid->indices[0] = 999;
    const ce::scene::GeneratedCollider invalidHull{invalid, ce::scene::GeneratedCollisionKind::dynamicConvex};
    if (physics.ReplaceGeneratedCollision(world, id, &invalidHull)
        || world.Registry().get<ce::scene::GeneratedCollider>(generated).data != data)
        Fail("invalid replacement modified the previous generated shape");
    if (!physics.ReplaceGeneratedCollision(world, id, nullptr)
        || world.Registry().any_of<ce::scene::GeneratedCollider, ce::physics::RigidBodyComponent>(generated))
        Fail("generated shape removal left a body or geometry descriptor");

    // Water (docs/WATER.md): a still lake 2 m deep over the ground; a wooden box floats at the surface, a stone box sinks to the
    // floor, and with the water gone the wooden one falls too. Then the volume ledger's conservation rules.
    {
        ce::engine::World pond;
        ce::physics::PhysicsWorld water;
        water.AttachToWorld(pond);
        bool lake = true;
        water.SetWaterSource([&lake](const entt::registry&) {
            std::vector<ce::water::Body> bodies;
            if (!lake) return bodies;
            ce::water::Body body;
            body.halfX = body.halfZ = 10.0f;
            body.bottom = 0.0f;
            body.top = 3.0f;
            body.volume = 800.0f;   // 20 x 20 floor, 2 m deep
            body.level = ce::water::LakeLevel(body.bottom, body.top, body.halfX, body.halfZ, body.volume);
            bodies.push_back(body);
            return bodies;
        });
        const auto floor = pond.Registry().create();
        pond.Registry().emplace<ce::engine::Transform>(floor).position = { 0.0f, -1.0f, 0.0f };
        pond.Registry().emplace<ce::physics::RigidBodyComponent>(floor).motionType = ce::physics::MotionType::Static;
        auto& floorShape = pond.Registry().emplace<ce::physics::ColliderComponent>(floor);
        floorShape.halfExtentX = floorShape.halfExtentZ = 50.0f;
        floorShape.halfExtentY = 1.0f;
        const auto box = [&](float x, const char* material) {
            const auto e = pond.Registry().create();
            pond.Registry().emplace<ce::engine::Transform>(e).position = { x, 4.0f, 0.0f };
            auto& rigid = pond.Registry().emplace<ce::physics::RigidBodyComponent>(e);
            rigid.motionType = ce::physics::MotionType::Dynamic;
            rigid.mass = 4.0f;
            auto& shape = pond.Registry().emplace<ce::physics::ColliderComponent>(e);
            shape.halfExtentX = shape.halfExtentY = shape.halfExtentZ = 0.2f;
            shape.material = material;
            return e;
        };
        const auto wood = box(-1.0f, "wood"), stone = box(1.0f, "stone");
        for (int frame = 0; frame < 300; ++frame) water.Advance(pond, 1.0f / 30.0f);
        water.InterpolateTransforms(pond, 1.0f);
        const float woodY = pond.Registry().get<ce::engine::Transform>(wood).position.y;
        const float stoneY = pond.Registry().get<ce::engine::Transform>(stone).position.y;
        std::printf("water: level 2, wood at y=%.3f, stone at y=%.3f, %d bodies in water\n", woodY, stoneY, water.WaterBodiesLastStep());
        if (!(woodY > 1.7f && woodY < 2.3f)) Fail("the wooden box does not float at the surface");
        if (!(stoneY < 0.4f)) Fail("the stone box does not sink to the floor");
        lake = false;
        for (int frame = 0; frame < 120; ++frame) water.Advance(pond, 1.0f / 30.0f);
        water.InterpolateTransforms(pond, 1.0f);
        if (!(pond.Registry().get<ce::engine::Transform>(wood).position.y < 0.4f)) Fail("with the water gone the wooden box should fall");
        ce::water::Ledger ledger;
        ledger.Set("a", 100.0);
        ledger.Set("b", 0.0);
        if (!ledger.Apply({ "a", "b", 40.0, 1 }) || ledger.Total() != 100.0 || ledger.Volume("b") != 40.0) Fail("ledger exchange");
        if (ledger.Apply({ "b", "a", 50.0, 2 }) || ledger.Volume("b") != 40.0) Fail("ledger must refuse an overdraw");
        if (!ledger.Apply({ "", "a", 10.0, 3 }) || ledger.External() != 10.0 || ledger.Total() != 110.0) Fail("ledger rain");
        if (ce::water::LakeLevel(0.0f, 1.0f, 1.0f, 1.0f, 8.0f) != 1.0f) Fail("a lake never rises above its rim");
    }

    std::printf("PhysicsWorldSmoke passed: sphere fell, collided (event fired), and settled at y=%.4f.\n",
                transform.position.y);
    return 0;
}
