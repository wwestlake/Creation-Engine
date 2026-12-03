#include "Physics/PhysicsComponents.h"
#include "Physics/PhysicsWorld.h"

#include "engine/core_components.h"
#include "engine/world.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>

// Order 005, Phase 1: overlap queries, containment, runtime attachment and Jolt joints, driven through the real PhysicsWorld.
// Entities are named by a test-local component through PhysicsWorld::SetEntityIdentity, the way the runtime names them by
// instance id.

namespace {
using namespace ce;

struct Tag { std::string id; };

void Fail(const char* message)
{
    std::fprintf(stderr, "PhysicsInteractionSmoke failure: %s\n", message);
    std::exit(1);
}
void Expect(bool condition, const char* message) { if (!condition) Fail(message); }

std::int64_t Handle(entt::entity entity) { return static_cast<std::int64_t>(entt::to_integral(entity)); }

entt::entity Make(engine::World& world, const char* id, engine::Vec3 position, physics::MotionType motion,
                  physics::ColliderShapeKind shape, float size, bool sensor = false)
{
    auto& registry = world.Registry();
    const auto entity = registry.create();
    registry.emplace<Tag>(entity, Tag{id});
    registry.emplace<engine::Transform>(entity).position = position;
    registry.emplace<physics::RigidBodyComponent>(entity).motionType = motion;
    auto& collider = registry.emplace<physics::ColliderComponent>(entity);
    collider.shape = shape;
    collider.halfExtentX = collider.halfExtentY = collider.halfExtentZ = size;
    collider.radius = size;
    collider.halfHeight = size;
    collider.isSensor = sensor;
    return entity;
}

bool Has(const std::vector<std::int64_t>& found, entt::entity entity)
{
    return std::find(found.begin(), found.end(), Handle(entity)) != found.end();
}

float Distance(engine::Vec3 a, engine::Vec3 b)
{
    return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z));
}

void Run(engine::World& world, physics::PhysicsWorld& physics, int frames)
{
    for (int frame = 0; frame < frames; ++frame) physics.Advance(world, 1.0f / 30.0f);
    physics.InterpolateTransforms(world, 1.0f);
}
} // namespace

int main()
{
    using physics::ColliderShapeKind;
    using physics::MotionType;
    engine::World world;
    physics::PhysicsWorld physics;
    physics.AttachToWorld(world);
    physics.SetEntityIdentity({
        [](entt::registry& registry, entt::entity entity) {
            const auto* tag = registry.try_get<Tag>(entity);
            return tag ? tag->id : std::string{};
        },
        [](entt::registry& registry, std::unordered_map<std::string, entt::entity>& index) {
            for (const auto entity : registry.view<Tag>()) index.emplace(registry.get<Tag>(entity).id, entity);
        }});
    auto& registry = world.Registry();

    // Overlap queries. Statics far from everything else.
    const auto crateA = Make(world, "crate-a", {0, 0, 0}, MotionType::Static, ColliderShapeKind::Box, 1.0f);
    const auto crateB = Make(world, "crate-b", {10, 0, 0}, MotionType::Static, ColliderShapeKind::Box, 1.0f);
    const auto trigger = Make(world, "trigger", {0, 0, 0}, MotionType::Static, ColliderShapeKind::Sphere, 1.5f, true);
    Run(world, physics, 2);
    using Shape = physics::PhysicsWorld::QueryShape;
    auto found = physics.Overlap(world, Shape::Sphere, {0, 0, 0}, 2.0f, 0, 0, 0, 0, false, 16);
    Expect(Has(found, crateA) && !Has(found, crateB) && !Has(found, trigger), "sphere overlap must report the near solid and skip sensors");
    found = physics.Overlap(world, Shape::Sphere, {0, 0, 0}, 2.0f, 0, 0, 0, 0, true, 16);
    Expect(Has(found, crateA) && Has(found, trigger), "sphere overlap with sensors must report the trigger volume");
    found = physics.Overlap(world, Shape::Box, {10, 0, 0}, 0.5f, 0.5f, 0.5f, 0.7f, 0, false, 16);
    Expect(Has(found, crateB) && !Has(found, crateA), "rotated box overlap must report only the far crate");
    found = physics.Overlap(world, Shape::Capsule, {10, 0, 0}, 0.3f, 0.5f, 0, 0, 0, false, 16);
    Expect(Has(found, crateB), "capsule overlap must report the far crate");
    found = physics.Overlap(world, Shape::Sphere, {50, 50, 50}, 1.0f, 0, 0, 0, 0, true, 16);
    Expect(found.empty(), "an empty region must report nothing");
    found = physics.Overlap(world, Shape::Sphere, {5, 0, 0}, 20.0f, 0, 0, 0, 0, true, 1);
    Expect(found.size() == 1, "the limit must cap the result");

    // Containment: a trigger volume and what is inside it.
    const auto volume = Make(world, "volume", {30, 0, 0}, MotionType::Static, ColliderShapeKind::Box, 3.0f, true);
    const auto inside = Make(world, "inside", {31, 0, 0}, MotionType::Static, ColliderShapeKind::Sphere, 0.25f);
    const auto outside = Make(world, "outside", {37, 0, 0}, MotionType::Static, ColliderShapeKind::Sphere, 0.25f);
    Run(world, physics, 2);
    found = physics.Contents(world, Handle(volume), false, 16);
    Expect(Has(found, inside) && !Has(found, outside) && !Has(found, volume), "contents must be what overlaps the volume, not the volume");
    Expect(physics.Contains(world, Handle(volume), Handle(inside)), "an object inside the volume must be contained");
    Expect(!physics.Contains(world, Handle(volume), Handle(outside)), "an object outside the volume must not be contained");

    // Attachment: the child follows a moving kinematic parent, then is released.
    const auto parent = Make(world, "parent", {0, 20, 0}, MotionType::Kinematic, ColliderShapeKind::Box, 0.5f);
    const auto child = Make(world, "child", {5, 20, 5}, MotionType::Dynamic, ColliderShapeKind::Sphere, 0.25f);
    Run(world, physics, 2);
    Expect(physics.Attach(world, Handle(child), Handle(parent), {1.0f, 0.0f, 0.0f}, {0, 0, 0}), "attach must succeed");
    Expect(!physics.Attach(world, Handle(parent), Handle(child), {0, 0, 0}, {0, 0, 0}), "attaching the parent to its own child must be refused");
    Run(world, physics, 6);
    auto childAt = registry.get<engine::Transform>(child).position;
    Expect(Distance(childAt, {1, 20, 0}) < 0.05f, "the child must hold its offset from the parent while attached");
    registry.get<engine::Transform>(parent).position = {5, 22, 0};
    Run(world, physics, 6);
    childAt = registry.get<engine::Transform>(child).position;
    Expect(Distance(childAt, {6, 22, 0}) < 0.05f, "the child must follow the parent when it moves");
    Expect(physics.Detach(world, Handle(child)), "detach must succeed");
    Run(world, physics, 30);
    childAt = registry.get<engine::Transform>(child).position;
    Expect(childAt.y < 21.0f, "a detached dynamic child must fall again");

    // Hinge joint with a velocity motor: B turns about the vertical axis at A.
    const auto anchor = Make(world, "anchor", {100, 10, 0}, MotionType::Static, ColliderShapeKind::Box, 0.5f);
    const auto arm = Make(world, "arm", {102, 10, 0}, MotionType::Dynamic, ColliderShapeKind::Box, 0.5f);
    Run(world, physics, 2);
    const auto hinge = physics.CreateJoint(world, Handle(anchor), Handle(arm), physics::JointKind::Hinge, {100, 10, 0}, {0, 1, 0}, 1.0f, -1.0f);
    Expect(hinge > 0, "a hinge between two bodies must be created");
    Run(world, physics, 2);
    Expect(physics.JointLive(Handle(anchor), static_cast<int>(hinge)), "the joint must be live once both bodies exist");
    Expect(physics.SetJointMotor(world, Handle(anchor), static_cast<int>(hinge), physics::JointMotorMode::Velocity, 1.0f, 1000.0f),
           "the motor must be set");
    Run(world, physics, 60);
    const auto angle = physics.JointPosition(Handle(anchor), static_cast<int>(hinge));
    Expect(std::fabs(angle) > 1.0f && std::fabs(angle) < 3.5f, "a 1 rad/s motor must turn the hinge by about 2 radians in 2 seconds");
    const auto armAt = registry.get<engine::Transform>(arm).position;
    Expect(std::fabs(Distance(armAt, {100, 10, 0}) - 2.0f) < 0.15f, "the arm must stay 2 m from the pivot");

    // A swinging hinge: gravity pulls the arm down in an arc about the pivot.
    const auto pivot = Make(world, "pivot", {200, 30, 0}, MotionType::Static, ColliderShapeKind::Box, 0.5f);
    const auto swing = Make(world, "swing", {202, 30, 0}, MotionType::Dynamic, ColliderShapeKind::Box, 0.5f);
    Run(world, physics, 2);
    const auto pendulum = physics.CreateJoint(world, Handle(pivot), Handle(swing), physics::JointKind::Hinge, {200, 30, 0}, {0, 0, 1}, 1.0f, -1.0f);
    Expect(pendulum > 0, "a pendulum hinge must be created");
    Run(world, physics, 20);
    auto swingAt = registry.get<engine::Transform>(swing).position;
    Expect(swingAt.y < 29.0f && std::fabs(Distance(swingAt, {200, 30, 0}) - 2.0f) < 0.15f, "the pendulum must swing on its pivot");
    Expect(physics.DestroyJoint(world, Handle(pivot), static_cast<int>(pendulum)), "a joint must be destroyable");
    Run(world, physics, 60);
    swingAt = registry.get<engine::Transform>(swing).position;
    Expect(Distance(swingAt, {200, 30, 0}) > 3.0f, "after the joint is destroyed the body must fall away from the pivot");

    // A joint dies with its body.
    const auto doomedA = Make(world, "doomed-a", {300, 10, 0}, MotionType::Static, ColliderShapeKind::Box, 0.5f);
    const auto doomedB = Make(world, "doomed-b", {302, 10, 0}, MotionType::Dynamic, ColliderShapeKind::Box, 0.5f);
    Run(world, physics, 2);
    const auto fragile = physics.CreateJoint(world, Handle(doomedA), Handle(doomedB), physics::JointKind::Fixed, {301, 10, 0}, {0, 1, 0}, 1.0f, -1.0f);
    Expect(fragile > 0, "a fixed joint must be created");
    Run(world, physics, 2);
    registry.destroy(doomedB);
    Run(world, physics, 2);
    Expect(!physics.JointLive(Handle(doomedA), static_cast<int>(fragile)), "a joint must not outlive its body");

    std::printf("PhysicsInteractionSmoke passed: overlap, containment, attachment and joints.\n");
    return 0;
}
