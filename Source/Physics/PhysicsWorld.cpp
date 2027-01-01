#include "Water/Water.h"
#include "Diagnostics/StartupCost.h"
#include "PhysicsWorld.h"
#include "Scene/GeneratedGeometry.h"

#include "engine/core_components.h"
#include "engine/large_world.h"
#include "engine/world.h"

#include <entt/entt.hpp>

#include <Jolt/Jolt.h>
#include <Jolt/RegisterTypes.h>
#include <Jolt/Core/Factory.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Core/JobSystemThreadPool.h>
#include <Jolt/Physics/PhysicsSettings.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyLock.h>
#include <Jolt/Physics/Collision/ObjectLayer.h>
#include <Jolt/Physics/Collision/BroadPhase/BroadPhaseLayer.h>
#include <Jolt/Physics/Collision/ContactListener.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/CollideShape.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>
#include <Jolt/Physics/Body/BodyFilter.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/ConvexHullShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/CylinderShape.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
#include <Jolt/Physics/Character/CharacterVirtual.h>
#include <Jolt/Physics/Collision/CollisionDispatch.h>
#include <Jolt/Physics/Collision/CollidePointResult.h>
#include <Jolt/Physics/Constraints/DistanceConstraint.h>
#include <Jolt/Physics/Constraints/FixedConstraint.h>
#include <Jolt/Physics/Constraints/HingeConstraint.h>
#include <Jolt/Physics/Constraints/PointConstraint.h>
#include <Jolt/Physics/Constraints/SliderConstraint.h>
#include <Jolt/Physics/Body/BodyLock.h>
#include <map>

#include <algorithm>
#include <cassert>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace ce::physics
{
namespace
{
// Two broadphase/object layers -- matches the smoke test's own minimal
// setup (PhysicsJoltLinkSmoke.cpp). Static bodies never move so they never
// need to be found by a moving-object broadphase sweep; that's the whole
// reason engines split these two layers rather than using one for
// everything.
// Simulation zones share this one Jolt system. The object layer encodes the zone (zone * 2 + moving); the pair filter lets
// only layers of the same zone collide and every query passes a zone filter, so zones whose local spaces overlap never see
// each other. tests/PhysicsZoneIsolationSpike.cpp proves the mechanism. Zone 0 is the default zone.
namespace Layers
{
    constexpr JPH::ObjectLayer For(std::uint32_t zone, bool moving) { return static_cast<JPH::ObjectLayer>(zone * 2u + (moving ? 1u : 0u)); }
    constexpr std::uint32_t ZoneOf(JPH::ObjectLayer layer) { return layer >> 1; }
    constexpr std::uint32_t maximumZones = 32768; // ObjectLayer is 16 bits
}
namespace BroadPhaseLayers
{
    const JPH::BroadPhaseLayer NON_MOVING(0);
    const JPH::BroadPhaseLayer MOVING(1);
    constexpr JPH::uint NUM_LAYERS = 2;
}

class BPLayerInterfaceImpl final : public JPH::BroadPhaseLayerInterface
{
public:
    JPH::uint GetNumBroadPhaseLayers() const override { return BroadPhaseLayers::NUM_LAYERS; }
    JPH::BroadPhaseLayer GetBroadPhaseLayer(JPH::ObjectLayer inLayer) const override
    {
        return (inLayer & 1) != 0 ? BroadPhaseLayers::MOVING : BroadPhaseLayers::NON_MOVING;
    }
};

class ObjectVsBroadPhaseLayerFilterImpl final : public JPH::ObjectVsBroadPhaseLayerFilter
{
public:
    bool ShouldCollide(JPH::ObjectLayer, JPH::BroadPhaseLayer) const override { return true; }
};

class ObjectLayerPairFilterImpl final : public JPH::ObjectLayerPairFilter
{
public:
    bool ShouldCollide(JPH::ObjectLayer a, JPH::ObjectLayer b) const override { return Layers::ZoneOf(a) == Layers::ZoneOf(b); }
};

// Restricts a query to one zone's bodies.
class ZoneLayerFilter final : public JPH::ObjectLayerFilter
{
public:
    explicit ZoneLayerFilter(std::uint32_t zone) : zone_(zone) {}
    bool ShouldCollide(JPH::ObjectLayer layer) const override { return Layers::ZoneOf(layer) == zone_; }
private:
    std::uint32_t zone_;
};

std::uint32_t ZoneOfEntity(const entt::registry& registry, entt::entity entity)
{
    const auto* member = registry.valid(entity) ? registry.try_get<ce::engine::ZoneMember>(entity) : nullptr;
    return member != nullptr ? member->zone : 0u;
}

constexpr float kFixedStepSeconds = 1.0f / 60.0f;
constexpr float kMaxAccumulatedSeconds = 0.25f; // avoids a spiral of death after a long stall.

JPH::RefConst<JPH::Shape> MakeShape(const ColliderComponent& collider)
{
    switch (collider.shape)
    {
    case ColliderShapeKind::Sphere:
        return JPH::SphereShapeSettings(collider.radius).Create().Get();
    case ColliderShapeKind::Capsule:
        return JPH::CapsuleShapeSettings(collider.halfHeight, collider.radius).Create().Get();
    case ColliderShapeKind::Box:
    default:
        return JPH::BoxShapeSettings(
            JPH::Vec3(collider.halfExtentX, collider.halfExtentY, collider.halfExtentZ)).Create().Get();
    }
}

struct CookedGeneratedCollider { JPH::RefConst<JPH::Shape> shape; };

JPH::RefConst<JPH::Shape> CookGenerated(const scene::GeneratedCollider& collider)
{
    if (!collider.data) return {};
    const auto& data = *collider.data;
    if (data.vertices.size() < 3 || data.vertices.size() > scene::maximumGeneratedVertices
        || data.indices.empty() || data.indices.size() > scene::maximumGeneratedIndices || data.indices.size() % 3 != 0
        || std::any_of(data.indices.begin(), data.indices.end(), [&](auto index) { return index >= data.vertices.size(); }))
        return {};
    if (collider.kind == scene::GeneratedCollisionKind::dynamicConvex) {
        JPH::Array<JPH::Vec3> points;
        std::vector<bool> used(data.vertices.size());
        for (const auto index : data.indices) {
            if (index >= data.vertices.size()) return {};
            if (used[index]) continue;
            used[index] = true;
            const auto& v = data.vertices[index].position;
            points.emplace_back(v[0], v[1], v[2]);
        }
        if (points.size() < 4 || points.size() > 256) return {};
        auto shape = JPH::ConvexHullShapeSettings(points, 0.0f).Create();
        return shape.HasError() ? JPH::RefConst<JPH::Shape>{} : JPH::RefConst<JPH::Shape>(shape.Get());
    }

    JPH::VertexList points;
    for (const auto& vertex : data.vertices)
        points.emplace_back(vertex.position[0], vertex.position[1], vertex.position[2]);
    JPH::IndexedTriangleList triangles;
    for (std::size_t i = 0; i < data.indices.size(); i += 3)
        triangles.emplace_back(data.indices[i], data.indices[i + 1], data.indices[i + 2], 0);
    auto shape = JPH::MeshShapeSettings(std::move(points), std::move(triangles)).Create();
    return shape.HasError() ? JPH::RefConst<JPH::Shape>{} : JPH::RefConst<JPH::Shape>(shape.Get());
}

JPH::EMotionType ToJoltMotionType(MotionType motionType)
{
    switch (motionType)
    {
    case MotionType::Static: return JPH::EMotionType::Static;
    case MotionType::Kinematic: return JPH::EMotionType::Kinematic;
    case MotionType::Dynamic:
    default: return JPH::EMotionType::Dynamic;
    }
}
} // namespace

struct PhysicsWorld::Impl final : public JPH::ContactListener
{
    Impl()
        : jobSystem(JPH::cMaxPhysicsJobs, JPH::cMaxPhysicsBarriers,
                    std::max(1, static_cast<int>(std::thread::hardware_concurrency()) - 1))
        , tempAllocator(10 * 1024 * 1024)
    {
        physicsSystem.Init(
            /* inMaxBodies */ static_cast<JPH::uint>(maximumBodies),
            /* inNumBodyMutexes */ 0,
            /* inMaxBodyPairs */ 4096,
            /* inMaxContactConstraints */ 4096,
            broadPhaseLayerInterface,
            objectVsBroadPhaseLayerFilter,
            objectLayerPairFilter);
        physicsSystem.SetContactListener(this);
    }

    // --- JPH::ContactListener -----------------------------------------
    // Contact callbacks fire from Jolt's own job threads with all bodies
    // locked (see ContactListener.h's class comment) -- no locking calls
    // allowed here, just queue the event under our own small mutex for
    // DrainCollisionEvents() to hand to EngineFrustHost::tick() later.
    JPH::ValidateResult OnContactValidate(const JPH::Body&, const JPH::Body&, JPH::RVec3Arg,
                                          const JPH::CollideShapeResult&) override
    {
        return JPH::ValidateResult::AcceptAllContactsForThisBodyPair;
    }

    void OnContactAdded(const JPH::Body& body1, const JPH::Body& body2, const JPH::ContactManifold& manifold,
                        JPH::ContactSettings&) override
    {
        QueueEvent(CollisionEvent::Kind::Begin, body1.GetID(), body2.GetID());
        if (body1.IsSensor() || body2.IsSensor() || manifold.mRelativeContactPointsOn1.empty()) return;
        // Bodies are locked for us here: reading their state is allowed.
        const JPH::RVec3 point = manifold.GetWorldSpaceContactPointOn1(0);
        const JPH::Vec3 normal = manifold.mWorldSpaceNormal;   // from body 1 towards body 2
        const JPH::Vec3 relative = body1.GetPointVelocity(point) - body2.GetPointVelocity(point);
        const float speed = relative.Dot(normal);   // positive while body 1 moves into body 2
        const auto inverseMass = [](const JPH::Body& b) {
            return b.IsDynamic() && b.GetMotionPropertiesUnchecked() != nullptr ? b.GetMotionPropertiesUnchecked()->GetInverseMass() : 0.0f;
        };
        const float inverse = inverseMass(body1) + inverseMass(body2);
        ImpactEvent impact;
        impact.pointX = static_cast<float>(point.GetX());
        impact.pointY = static_cast<float>(point.GetY());
        impact.pointZ = static_cast<float>(point.GetZ());
        impact.normalX = -normal.GetX();
        impact.normalY = -normal.GetY();
        impact.normalZ = -normal.GetZ();
        impact.speed = std::max(0.0f, speed);
        impact.impulse = inverse > 0.0f ? impact.speed / inverse : 0.0f;
        std::lock_guard<std::mutex> lock(eventMutex);
        const auto entity1 = bodyToEntity.find(body1.GetID());
        const auto entity2 = bodyToEntity.find(body2.GetID());
        impact.entityA = entity1 != bodyToEntity.end() ? static_cast<std::int64_t>(entt::to_integral(entity1->second)) : -1;
        impact.entityB = entity2 != bodyToEntity.end() ? static_cast<std::int64_t>(entt::to_integral(entity2->second)) : -1;
        if (pendingImpacts.size() < 1024) pendingImpacts.push_back(impact);
    }

    void OnContactPersisted(const JPH::Body& body1, const JPH::Body& body2, const JPH::ContactManifold&,
                            JPH::ContactSettings&) override
    {
        QueueEvent(CollisionEvent::Kind::Persist, body1.GetID(), body2.GetID());
    }

    void OnContactRemoved(const JPH::SubShapeIDPair& subShapePair) override
    {
        // No live Body& here (the body may already be destroyed by the time
        // this fires, see ContactListener.h) -- entity ids must come from
        // our own bodyToEntity map, populated/erased at create/destroy
        // time, not from Jolt's own user-data lookup.
        QueueEvent(CollisionEvent::Kind::End, subShapePair.GetBody1ID(), subShapePair.GetBody2ID());
    }

    void QueueEvent(CollisionEvent::Kind kind, JPH::BodyID bodyId1, JPH::BodyID bodyId2)
    {
        std::lock_guard<std::mutex> lock(eventMutex);
        const auto entity1 = bodyToEntity.find(bodyId1);
        const auto entity2 = bodyToEntity.find(bodyId2);
        CollisionEvent event;
        event.kind = kind;
        event.entityA = entity1 != bodyToEntity.end() ? static_cast<std::int64_t>(entt::to_integral(entity1->second)) : -1;
        event.entityB = entity2 != bodyToEntity.end() ? static_cast<std::int64_t>(entt::to_integral(entity2->second)) : -1;
        pendingEvents.push_back(event);
    }

    // --- Joints and attachments (Order 005, Phase 1) --------------------------------------------------------------------
    // Live constraints, keyed by the entity that owns the JointSpec and the spec's id. The specs themselves are components;
    // these are rebuilt from them whenever both bodies exist.
    std::map<std::pair<entt::entity, int>, JPH::Ref<JPH::TwoBodyConstraint>> joints;
    EntityIdentity identity;
    void Index(entt::registry& registry, std::unordered_map<std::string, entt::entity>& byId) const { if (identity.index) identity.index(registry, byId); }

    void RemoveJointsOf(JPH::BodyID body)
    {
        for (auto it = joints.begin(); it != joints.end();) {
            const auto& c = it->second;
            if (c->GetBody1()->GetID() == body || c->GetBody2()->GetID() == body) {
                physicsSystem.RemoveConstraint(c.GetPtr());
                it = joints.erase(it);
            } else ++it;
        }
    }

    void ApplyMotor(JPH::TwoBodyConstraint* constraint, const JointSpec& spec)
    {
        const auto mode = spec.motor == JointMotorMode::Velocity ? JPH::EMotorState::Velocity
            : spec.motor == JointMotorMode::Position ? JPH::EMotorState::Position : JPH::EMotorState::Off;
        const float force = std::max(0.0f, spec.motorForce);
        if (constraint->GetSubType() == JPH::EConstraintSubType::Hinge) {
            auto* hinge = static_cast<JPH::HingeConstraint*>(constraint);
            hinge->GetMotorSettings().SetTorqueLimit(force);
            if (spec.servoSpeed > 0.0f) hinge->GetMotorSettings().mSpringSettings.mFrequency = 20.0f; // a servo holds its position under load
            hinge->SetTargetAngularVelocity(spec.motorTarget);
            hinge->SetTargetAngle(spec.motorTarget);
            hinge->SetMotorState(mode);
        } else if (constraint->GetSubType() == JPH::EConstraintSubType::Slider) {
            auto* slider = static_cast<JPH::SliderConstraint*>(constraint);
            slider->GetMotorSettings().SetForceLimit(force);
            if (spec.servoSpeed > 0.0f) slider->GetMotorSettings().mSpringSettings.mFrequency = 20.0f;
            slider->SetTargetVelocity(spec.motorTarget);
            slider->SetTargetPosition(spec.motorTarget);
            slider->SetMotorState(mode);
        } else return;
        auto& bodies = physicsSystem.GetBodyInterface();
        bodies.ActivateBody(constraint->GetBody1()->GetID());
        bodies.ActivateBody(constraint->GetBody2()->GetID());
    }

    // Creates the Jolt constraint for a spec once both bodies exist; true when a constraint now exists.
    bool BuildJoint(entt::registry& registry, entt::entity entity, const JointSpec& spec,
                    const std::unordered_map<std::string, entt::entity>& byId)
    {
        const auto other = byId.find(spec.other);
        if (other == byId.end()) return false;
        const auto* bodyA = registry.try_get<RigidBodyComponent>(entity);
        const auto* bodyB = registry.try_get<RigidBodyComponent>(other->second);
        if (bodyA == nullptr || bodyB == nullptr || bodyA->jphBody.IsInvalid() || bodyB->jphBody.IsInvalid()) return false;
        if (bodyA->motionType == MotionType::Static && bodyB->motionType == MotionType::Static) return false;
        auto& lock = physicsSystem.GetBodyLockInterfaceNoLock();
        JPH::Body* a = lock.TryGetBody(bodyA->jphBody);
        JPH::Body* b = lock.TryGetBody(bodyB->jphBody);
        if (a == nullptr || b == nullptr) return false;
        const JPH::RVec3 anchorA = a->GetPosition() + a->GetRotation() * JPH::Vec3(spec.anchorAX, spec.anchorAY, spec.anchorAZ);
        const JPH::RVec3 anchorB = b->GetPosition() + b->GetRotation() * JPH::Vec3(spec.anchorBX, spec.anchorBY, spec.anchorBZ);
        const JPH::Vec3 axis = (a->GetRotation() * JPH::Vec3(spec.axisX, spec.axisY, spec.axisZ)).NormalizedOr(JPH::Vec3::sAxisY());
        const bool limited = spec.limitMin <= spec.limitMax;
        JPH::Ref<JPH::TwoBodyConstraint> made;
        switch (spec.kind) {
        case JointKind::Fixed: {
            JPH::FixedConstraintSettings s;
            s.mSpace = JPH::EConstraintSpace::WorldSpace;
            s.mAutoDetectPoint = true;
            made = s.Create(*a, *b);
            break;
        }
        case JointKind::Hinge: {
            JPH::HingeConstraintSettings s;
            s.mSpace = JPH::EConstraintSpace::WorldSpace;
            s.mPoint1 = anchorA;
            s.mPoint2 = anchorB;
            s.mHingeAxis1 = s.mHingeAxis2 = axis;
            s.mNormalAxis1 = s.mNormalAxis2 = axis.GetNormalizedPerpendicular();
            if (limited) {
                s.mLimitsMin = std::clamp(std::min(spec.limitMin, 0.0f), -JPH::JPH_PI, 0.0f);
                s.mLimitsMax = std::clamp(std::max(spec.limitMax, 0.0f), 0.0f, JPH::JPH_PI);
            }
            made = s.Create(*a, *b);
            break;
        }
        case JointKind::Slider: {
            JPH::SliderConstraintSettings s;
            s.mSpace = JPH::EConstraintSpace::WorldSpace;
            s.mAutoDetectPoint = true;
            s.SetSliderAxis(axis);
            if (limited) {
                s.mLimitsMin = std::min(spec.limitMin, 0.0f);
                s.mLimitsMax = std::max(spec.limitMax, 0.0f);
            }
            made = s.Create(*a, *b);
            break;
        }
        case JointKind::Distance: {
            JPH::DistanceConstraintSettings s;
            s.mSpace = JPH::EConstraintSpace::WorldSpace;
            s.mPoint1 = anchorA;
            s.mPoint2 = anchorB;
            if (limited) { s.mMinDistance = spec.limitMin; s.mMaxDistance = spec.limitMax; }
            made = s.Create(*a, *b);
            break;
        }
        case JointKind::Point: {
            JPH::PointConstraintSettings s;
            s.mSpace = JPH::EConstraintSpace::WorldSpace;
            s.mPoint1 = anchorA;
            s.mPoint2 = anchorB;
            made = s.Create(*a, *b);
            break;
        }
        }
        if (made == nullptr) return false;
        physicsSystem.AddConstraint(made.GetPtr());
        joints[{entity, spec.id}] = made;
        ApplyMotor(made.GetPtr(), spec);
        return true;
    }

    // Creates missing constraints, drops those whose spec or entity is gone, and keeps motors in step with their specs.
    void ReconcileJoints(entt::registry& registry, float dt)
    {
        for (auto it = joints.begin(); it != joints.end();) {
            const auto entity = it->first.first;
            bool keep = false;
            if (registry.valid(entity))
                if (const auto* set = registry.try_get<JointComponent>(entity))
                    keep = std::any_of(set->joints.begin(), set->joints.end(), [&](const auto& s) { return s.id == it->first.second; });
            if (!keep) { physicsSystem.RemoveConstraint(it->second.GetPtr()); it = joints.erase(it); } else ++it;
        }
        const auto view = registry.view<JointComponent>();
        if (view.begin() == view.end()) return;
        std::unordered_map<std::string, entt::entity> byId;
        Index(registry, byId);
        for (const auto entity : view)
            for (auto& spec : view.get<JointComponent>(entity).joints) {
                const auto live = joints.find({entity, spec.id});
                if (spec.servoSpeed > 0.0f) {
                    const float step = spec.servoSpeed * dt;
                    spec.servoCommand += std::clamp(spec.servoGoal - spec.servoCommand, -step, step);
                    spec.motorTarget = spec.servoCommand;
                }
                if (live != joints.end()) ApplyMotor(live->second.GetPtr(), spec);
                else BuildJoint(registry, entity, spec, byId);
            }
    }

    // Writes each attached entity's Transform from its parent's pose. Parents are processed before their children.
    void UpdateAttachments(entt::registry& registry)
    {
        const auto view = registry.view<AttachedComponent, ce::engine::Transform>();
        if (view.begin() == view.end()) return;
        std::unordered_map<std::string, entt::entity> byId;
        Index(registry, byId);
        std::vector<std::pair<int, entt::entity>> order;
        for (const auto entity : view) {
            int depth = 0;
            auto current = entity;
            while (depth < 16) {
                const auto* attached = registry.try_get<AttachedComponent>(current);
                if (attached == nullptr) break;
                const auto parent = byId.find(attached->parentInstanceId);
                if (parent == byId.end()) break;
                current = parent->second;
                ++depth;
            }
            order.emplace_back(depth, entity);
        }
        std::sort(order.begin(), order.end(), [](const auto& l, const auto& r) { return l.first < r.first; });
        auto& bodies = physicsSystem.GetBodyInterface();
        for (const auto& [depth, entity] : order) {
            (void)depth;
            const auto& attached = view.get<AttachedComponent>(entity);
            const auto parent = byId.find(attached.parentInstanceId);
            if (parent == byId.end() || parent->second == entity || !registry.valid(parent->second)) continue;
            const auto* parentTransform = registry.try_get<ce::engine::Transform>(parent->second);
            if (parentTransform == nullptr) continue;
            const auto parentRotation = JPH::Quat::sEulerAngles(JPH::Vec3(parentTransform->eulerRotationRadians.x,
                parentTransform->eulerRotationRadians.y, parentTransform->eulerRotationRadians.z));
            const auto localRotation = JPH::Quat::sEulerAngles(JPH::Vec3(attached.localRotX, attached.localRotY, attached.localRotZ));
            const JPH::Vec3 offset = parentRotation * JPH::Vec3(attached.localX, attached.localY, attached.localZ);
            auto& transform = view.get<ce::engine::Transform>(entity);
            transform.position = {parentTransform->position.x + offset.GetX(), parentTransform->position.y + offset.GetY(),
                                  parentTransform->position.z + offset.GetZ()};
            const auto euler = (parentRotation * localRotation).GetEulerAngles();
            transform.eulerRotationRadians = {euler.GetX(), euler.GetY(), euler.GetZ()};
            if (auto* state = registry.try_get<PhysicsRenderState>(entity)) {
                state->previousX = state->currentX = transform.position.x;
                state->previousY = state->currentY = transform.position.y;
                state->previousZ = state->currentZ = transform.position.z;
                state->previousRotX = state->currentRotX = transform.eulerRotationRadians.x;
                state->previousRotY = state->currentRotY = transform.eulerRotationRadians.y;
                state->previousRotZ = state->currentRotZ = transform.eulerRotationRadians.z;
            }
            (void)bodies;
        }
    }

    BPLayerInterfaceImpl broadPhaseLayerInterface;
    ObjectVsBroadPhaseLayerFilterImpl objectVsBroadPhaseLayerFilter;
    ObjectLayerPairFilterImpl objectLayerPairFilter;
    // Gravity strength per zone (m/s^2). The system gravity stays 9.81 down; a zone scales it through each body gravity factor.
    std::unordered_map<std::uint32_t, float> zoneGravity;
    float GravityOf(std::uint32_t zone) const { const auto found = zoneGravity.find(zone); return found == zoneGravity.end() ? 9.81f : found->second; }
    PhysicsWorld::UpField upField;
    JPH::Vec3 UpOf(std::uint32_t zone, JPH::Vec3Arg local) const
    {
        ce::engine::Vec3 up{0.0f, 1.0f, 0.0f};
        if (!upField || !upField(zone, {local.GetX(), local.GetY(), local.GetZ()}, up)) return JPH::Vec3::sAxisY();
        return JPH::Vec3(up.x, up.y, up.z).NormalizedOr(JPH::Vec3::sAxisY());
    }
    JPH::JobSystemThreadPool jobSystem;
    JPH::TempAllocatorImpl tempAllocator;
    JPH::PhysicsSystem physicsSystem;

    float accumulatorSeconds = 0.0f;
    static constexpr std::size_t maximumBodies = 4096;
    std::unordered_map<std::uint64_t, JPH::BodyID> staticCylinders;   // vegetation trunks: bodies with no entity
    std::uint64_t nextStaticCylinder = 1;
    std::unordered_map<JPH::BodyID, entt::entity> bodyToEntity;
    std::mutex eventMutex;
    std::vector<CollisionEvent> pendingEvents;
    std::vector<ImpactEvent> pendingImpacts;

    // Possessable Designer Character plan, Phase 1 -- deliberately separate
    // from bodyToEntity/RigidBodyComponent above: a character is not a
    // rigid body, it's a manually-driven kinematic controller Jolt itself
    // does not track.
    std::unordered_map<entt::entity, JPH::Ref<JPH::CharacterVirtual>> characters;
    // CharacterVirtual has its own separate contact system
    // (GetActiveContacts()), NOT the rigid-body ContactListener above --
    // this tracks which bodies each character was touching last tick, so
    // Begin/End can be derived and pushed into the SAME pendingEvents queue
    // rigid-body contacts use, so a Pod reacts identically either way.
    std::unordered_map<entt::entity, std::unordered_set<JPH::BodyID>> characterContactsLastTick;
};

PhysicsWorld::PhysicsWorld()
{
    const diagnostics::StartupCost::Scope startupCost("physics setup");
    // Jolt's type registry is process-wide. Each world owns all simulation state.
    static std::once_flag registration;
    std::call_once(registration, [] {
        JPH::RegisterDefaultAllocator();
        JPH::Factory::sInstance = new JPH::Factory();
        JPH::RegisterTypes();
    });

    impl_ = std::make_unique<Impl>();
}

PhysicsWorld::~PhysicsWorld()
{
    DetachFromWorld();
}

void PhysicsWorld::AttachToWorld(ce::engine::World& world)
{
    assert(attachedWorld_ == nullptr);
    if (attachedWorld_ != nullptr)
        return;
    // Dangling-handle safety (Decision 6): an entity's RigidBodyComponent
    // can be removed by ANY path (explicit component removal, or the whole
    // entity being destroyed) -- entt's on_destroy fires for all of them,
    // unlike a single call site like notifyObjectDestroyed would. Removes
    // and destroys the Jolt body immediately so a gone entity never leaves
    // a "ghost" body still simulating.
    rigidBodyDestroyConnection_ = world.Registry().on_destroy<RigidBodyComponent>().connect<[](entt::registry& registry, entt::entity entity)
    {
        // Static connect-time lambda can't capture `this` -- reads the
        // owning PhysicsWorld::Impl back out of the registry's own
        // context, stashed there once below.
        auto* impl = registry.ctx().find<PhysicsWorld::Impl*>();
        if (impl == nullptr || *impl == nullptr)
            return;
        auto& rigidBody = registry.get<RigidBodyComponent>(entity);
        if (rigidBody.jphBody.IsInvalid())
            return;
        auto& bodyInterface = (*impl)->physicsSystem.GetBodyInterface();
        (*impl)->RemoveJointsOf(rigidBody.jphBody);
        bodyInterface.RemoveBody(rigidBody.jphBody);
        bodyInterface.DestroyBody(rigidBody.jphBody);
        {
            std::lock_guard<std::mutex> lock((*impl)->eventMutex);
            (*impl)->bodyToEntity.erase(rigidBody.jphBody);
        }
    }>();

    // Same safety, for characters (Possessable Designer Character plan,
    // Phase 1) -- a separate map, not a component field, since
    // CharacterVirtual is heavier than a BodyID (see CharacterControllerTag's
    // own comment).
    characterDestroyConnection_ = world.Registry().on_destroy<CharacterControllerTag>().connect<[](entt::registry& registry, entt::entity entity)
    {
        auto* impl = registry.ctx().find<PhysicsWorld::Impl*>();
        if (impl != nullptr && *impl != nullptr)
        {
            (*impl)->characters.erase(entity);
            std::lock_guard<std::mutex> eventLock((*impl)->eventMutex);
            (*impl)->characterContactsLastTick.erase(entity);
        }
    }>();

    world.Registry().ctx().emplace<PhysicsWorld::Impl*>(impl_.get());
    attachedWorld_ = &world;
}

void PhysicsWorld::DetachFromWorld()
{
    if (attachedWorld_ == nullptr)
        return;

    std::lock_guard<std::mutex> lock(attachedWorld_->RegistryMutex());
    auto& registry = attachedWorld_->Registry();
    rigidBodyDestroyConnection_.release();
    characterDestroyConnection_.release();
    if (auto* registeredImpl = registry.ctx().find<PhysicsWorld::Impl*>();
        registeredImpl != nullptr && *registeredImpl == impl_.get())
    {
        registry.ctx().erase<PhysicsWorld::Impl*>();
    }
    attachedWorld_ = nullptr;
}

void PhysicsWorld::ResetTimeline()
{
    impl_->accumulatorSeconds = 0.0f;
    std::lock_guard lock(impl_->eventMutex);
    impl_->pendingEvents.clear();
}

bool PhysicsWorld::SetPosition(ce::engine::World& world, std::int64_t entity, float x, float y, float z)
{
    std::lock_guard lock(world.RegistryMutex());
    auto& registry = world.Registry();
    const auto handle = static_cast<entt::entity>(entity);
    if (!registry.valid(handle)) return false;
    auto* transform = registry.try_get<ce::engine::Transform>(handle);
    if (transform == nullptr) return false;
    transform->position = {x, y, z};
    if (const auto* body = registry.try_get<RigidBodyComponent>(handle); body && !body->jphBody.IsInvalid())
        impl_->physicsSystem.GetBodyInterface().SetPosition(body->jphBody, JPH::RVec3(x, y, z), JPH::EActivation::Activate);
    if (auto* state = registry.try_get<PhysicsRenderState>(handle)) {
        state->previousX = state->currentX = x;
        state->previousY = state->currentY = y;
        state->previousZ = state->currentZ = z;
    }
    return true;
}

struct PhysicsWorld::CookedCollision { JPH::RefConst<JPH::Shape> shape; };

PhysicsWorld::CookedCollisionPtr PhysicsWorld::CookGeneratedCollision(const scene::GeneratedCollider& collision)
{
    auto shape = CookGenerated(collision);
    if (shape == nullptr) return {};
    auto cooked = std::make_shared<CookedCollision>();
    cooked->shape = std::move(shape);
    return cooked;
}

bool PhysicsWorld::ReplaceGeneratedCollision(ce::engine::World& world, std::int64_t entity,
                                            const scene::GeneratedCollider* collision, CookedCollisionPtr cooked)
{
    auto shape = collision == nullptr ? JPH::RefConst<JPH::Shape>{} : cooked ? cooked->shape : CookGenerated(*collision);
    if (collision != nullptr && shape == nullptr) return false;
    auto motion = CaptureBodyMotion(world, entity);
    std::lock_guard lock(world.RegistryMutex());
    auto& registry = world.Registry();
    const auto handle = static_cast<entt::entity>(entity);
    if (!registry.valid(handle) || !registry.all_of<ce::engine::Transform>(handle)) return false;
    auto body = registry.try_get<RigidBodyComponent>(handle) != nullptr
        ? registry.get<RigidBodyComponent>(handle) : RigidBodyComponent{};
    registry.remove<RigidBodyComponent, PhysicsRenderState, RestoredBodyMotion, CookedGeneratedCollider>(handle);
    registry.remove<scene::GeneratedCollider>(handle);
    if (collision == nullptr) {
        registry.remove<ColliderComponent>(handle);
        return true;
    }
    body.jphBody = JPH::BodyID();
    body.motionType = collision->kind == scene::GeneratedCollisionKind::dynamicConvex
        ? MotionType::Dynamic : MotionType::Static;
    registry.emplace<RigidBodyComponent>(handle, body);
    (void)registry.get_or_emplace<ColliderComponent>(handle);
    registry.emplace<RestoredBodyMotion>(handle, motion);
    registry.emplace<scene::GeneratedCollider>(handle, *collision);
    registry.emplace<CookedGeneratedCollider>(handle, std::move(shape));
    return true;
}

void PhysicsWorld::ReconcileRigidBodies(entt::registry& registry)
{
    auto& bodyInterface = impl_->physicsSystem.GetBodyInterface();
    auto view = registry.view<RigidBodyComponent, ColliderComponent, ce::engine::Transform>();
    for (const auto entity : view)
    {
        auto& rigidBody = view.get<RigidBodyComponent>(entity);
        if (!rigidBody.jphBody.IsInvalid())
            continue;

        const auto& collider = view.get<ColliderComponent>(entity);
        const auto& transform = view.get<ce::engine::Transform>(entity);
        JPH::RefConst<JPH::Shape> shape;
        if (const auto* generated = registry.try_get<scene::GeneratedCollider>(entity)) {
            auto* cooked = registry.try_get<CookedGeneratedCollider>(entity);
            if (cooked == nullptr) {
                cooked = &registry.emplace<CookedGeneratedCollider>(entity, CookGenerated(*generated));
            }
            shape = cooked->shape;
        } else {
            shape = MakeShape(collider);
        }
        if (shape == nullptr) continue;
        const JPH::ObjectLayer objectLayer =
            Layers::For(ZoneOfEntity(registry, entity), rigidBody.motionType != MotionType::Static);

        JPH::BodyCreationSettings settings(
            shape.GetPtr(),
            JPH::RVec3(transform.position.x, transform.position.y, transform.position.z),
            JPH::Quat::sEulerAngles(JPH::Vec3(transform.eulerRotationRadians.x,
                                              transform.eulerRotationRadians.y,
                                              transform.eulerRotationRadians.z)),
            ToJoltMotionType(rigidBody.motionType),
            objectLayer);
        settings.mGravityFactor = impl_->GravityOf(ZoneOfEntity(registry, entity)) / 9.81f;
        settings.mFriction = rigidBody.friction;
        settings.mRestitution = rigidBody.restitution;
        settings.mLinearDamping = rigidBody.linearDamping;
        settings.mAngularDamping = rigidBody.angularDamping;
        settings.mUserData = static_cast<JPH::uint64>(entt::to_integral(entity));
        settings.mIsSensor = collider.isSensor;
        if (rigidBody.motionType == MotionType::Dynamic)
        {
            if (const auto* motion = registry.try_get<RestoredBodyMotion>(entity)) {
                settings.mLinearVelocity = {motion->linearX, motion->linearY, motion->linearZ};
                settings.mAngularVelocity = {motion->angularX, motion->angularY, motion->angularZ};
            }
            settings.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
            settings.mMassPropertiesOverride.mMass = rigidBody.mass;
        }

        const auto activation = rigidBody.motionType == MotionType::Static
            ? JPH::EActivation::DontActivate : JPH::EActivation::Activate;
        rigidBody.jphBody = bodyInterface.CreateAndAddBody(settings, activation);
        if (rigidBody.jphBody.IsInvalid()) continue;
        registry.remove<RestoredBodyMotion>(entity);

        {
            std::lock_guard<std::mutex> eventLock(impl_->eventMutex);
            impl_->bodyToEntity[rigidBody.jphBody] = entity;
        }

        if (!registry.all_of<PhysicsRenderState>(entity))
        {
            auto& renderState = registry.emplace<PhysicsRenderState>(entity);
            renderState.previousX = renderState.currentX = transform.position.x;
            renderState.previousY = renderState.currentY = transform.position.y;
            renderState.previousZ = renderState.currentZ = transform.position.z;
            renderState.previousRotX = renderState.currentRotX = transform.eulerRotationRadians.x;
            renderState.previousRotY = renderState.currentRotY = transform.eulerRotationRadians.y;
            renderState.previousRotZ = renderState.currentRotZ = transform.eulerRotationRadians.z;
        }
    }
}

void PhysicsWorld::SyncRaycastBodies(ce::engine::World& world)
{
    const diagnostics::StartupCost::Scope startupCost("physics bodies");
    const std::lock_guard lock(world.RegistryMutex());
    auto& registry = world.Registry();
    ReconcileRigidBodies(registry);
    auto& bodies = impl_->physicsSystem.GetBodyInterface();
    for (const auto [entity, body, transform] : registry.view<const RigidBodyComponent, const ce::engine::Transform>().each()) {
        if (body.jphBody.IsInvalid() || body.motionType == MotionType::Static) continue;
        const auto& p = transform.position;
        const auto& r = transform.eulerRotationRadians;
        bodies.SetPositionAndRotationWhenChanged(body.jphBody, JPH::RVec3(p.x,p.y,p.z),
            JPH::Quat::sEulerAngles(JPH::Vec3(r.x,r.y,r.z)), JPH::EActivation::DontActivate);
    }
}

float PhysicsWorld::Advance(ce::engine::World& world, float realElapsedSeconds)
{
    if (realElapsedSeconds <= 0.0f)
        return impl_->accumulatorSeconds / kFixedStepSeconds;

    std::lock_guard<std::mutex> lock(world.RegistryMutex());
    auto& registry = world.Registry();
    auto& bodyInterface = impl_->physicsSystem.GetBodyInterface();

    ReconcileRigidBodies(registry);

    // Joints need both bodies to exist; attachments write the followers' transforms before kinematic bodies are pushed below.
    impl_->ReconcileJoints(registry, std::min(realElapsedSeconds, 0.1f));
    impl_->UpdateAttachments(registry);

    // --- Pre-tick: kinematic bodies are driven externally -- always push
    // whatever Transform currently says into Jolt (Core Architectural
    // Invariant 1: entt owns the hierarchy, Jolt just simulates). ---
    {
        auto view = registry.view<RigidBodyComponent, ce::engine::Transform>();
        for (const auto entity : view)
        {
            const auto& rigidBody = view.get<RigidBodyComponent>(entity);
            if (rigidBody.motionType != MotionType::Kinematic || rigidBody.jphBody.IsInvalid())
                continue;
            const auto& transform = view.get<ce::engine::Transform>(entity);
            bodyInterface.SetPositionAndRotation(
                rigidBody.jphBody,
                JPH::RVec3(transform.position.x, transform.position.y, transform.position.z),
                JPH::Quat::sEulerAngles(JPH::Vec3(transform.eulerRotationRadians.x,
                                                  transform.eulerRotationRadians.y,
                                                  transform.eulerRotationRadians.z)),
                JPH::EActivation::Activate);
        }
    }

    // --- Fixed-step accumulator (Core Architectural Invariant 2). ---
    impl_->accumulatorSeconds = std::min(impl_->accumulatorSeconds + realElapsedSeconds, kMaxAccumulatedSeconds);
    auto dynamicView = registry.view<RigidBodyComponent, PhysicsRenderState>();
    while (impl_->accumulatorSeconds >= kFixedStepSeconds)
    {
        // Shift current -> previous for every simulated body before this
        // step, so InterpolateTransforms() always blends "last step's
        // result" -> "this step's result," regardless of how many fixed
        // steps ran inside this one Advance() call.
        for (const auto entity : dynamicView)
        {
            auto& renderState = dynamicView.get<PhysicsRenderState>(entity);
            renderState.previousX = renderState.currentX;
            renderState.previousY = renderState.currentY;
            renderState.previousZ = renderState.currentZ;
            renderState.previousRotX = renderState.currentRotX;
            renderState.previousRotY = renderState.currentRotY;
            renderState.previousRotZ = renderState.currentRotZ;
        }

        // Jolt applies each zone's gravity along the zone's -Y. Where up differs (a spatial body's surface away from the zone
        // origin), the difference is added to every awake dynamic body, so the total is radial at the body's own position.
        if (impl_->upField) {
            for (const auto entity : dynamicView) {
                const auto& rigidBody = dynamicView.get<RigidBodyComponent>(entity);
                if (rigidBody.jphBody.IsInvalid() || rigidBody.motionType != MotionType::Dynamic || !bodyInterface.IsActive(rigidBody.jphBody)) continue;
                const std::uint32_t zone = ZoneOfEntity(registry, entity);
                const JPH::Vec3 up = impl_->UpOf(zone, JPH::Vec3(bodyInterface.GetCenterOfMassPosition(rigidBody.jphBody)));
                const JPH::Vec3 correction = (JPH::Vec3::sAxisY() - up) * (impl_->GravityOf(zone) * kFixedStepSeconds);
                if (correction.LengthSq() > 1e-12f) bodyInterface.AddLinearVelocity(rigidBody.jphBody, correction);
            }
        }
        // Water (docs/WATER.md): every dynamic body whose centre of mass is in a water body floats or sinks by its physical
        // material and is slowed by the water's drag (Jolt's buoyancy impulse over the body's submerged part).
        {
            water::WaterSampler sampler;
            if (waterSource_) sampler.SetBodies(waterSource_(registry));
            waterBodies_ = 0;
            if (!sampler.Bodies().empty()) {
                for (const auto entity : dynamicView) {
                    const auto& rigidBody = dynamicView.get<RigidBodyComponent>(entity);
                    if (rigidBody.jphBody.IsInvalid() || rigidBody.motionType != MotionType::Dynamic) continue;
                    const JPH::RVec3 centre = bodyInterface.GetCenterOfMassPosition(rigidBody.jphBody);
                    // Sampled a little above the centre, so a body resting on the surface still feels it.
                    const auto sample = sampler.At(static_cast<float>(centre.GetX()), static_cast<float>(centre.GetY()) - 0.5f,
                                                   static_cast<float>(centre.GetZ()));
                    if (!sample.inWater) continue;
                    const auto& body = sampler.Bodies()[static_cast<std::size_t>(sample.body)];
                    const auto* collider = registry.try_get<const ColliderComponent>(entity);
                    const float buoyancy = body.buoyancy * water::MaterialBuoyancy(collider ? collider->material : std::string{});
                    const std::uint32_t zone = ZoneOfEntity(registry, entity);
                    bodyInterface.ActivateBody(rigidBody.jphBody);
                    JPH::BodyLockWrite lock(impl_->physicsSystem.GetBodyLockInterface(), rigidBody.jphBody);
                    if (!lock.Succeeded()) continue;
                    if (lock.GetBody().ApplyBuoyancyImpulse(JPH::RVec3(centre.GetX(), sample.surface, centre.GetZ()), JPH::Vec3::sAxisY(), buoyancy,
                                                            body.drag, body.drag * 0.5f, JPH::Vec3::sZero(),
                                                            JPH::Vec3(0.0f, -impl_->GravityOf(zone), 0.0f), kFixedStepSeconds))
                        ++waterBodies_;
                }
            }
        }
        impl_->physicsSystem.Update(kFixedStepSeconds, 1, &impl_->tempAllocator, &impl_->jobSystem);
        impl_->accumulatorSeconds -= kFixedStepSeconds;

        for (const auto entity : dynamicView)
        {
            auto& rigidBody = dynamicView.get<RigidBodyComponent>(entity);
            auto& renderState = dynamicView.get<PhysicsRenderState>(entity);
            if (rigidBody.jphBody.IsInvalid())
                continue;
            JPH::RVec3 position; JPH::Quat rotation;
            bodyInterface.GetPositionAndRotation(rigidBody.jphBody, position, rotation);
            const auto euler = rotation.GetEulerAngles();
            renderState.currentX = static_cast<float>(position.GetX());
            renderState.currentY = static_cast<float>(position.GetY());
            renderState.currentZ = static_cast<float>(position.GetZ());
            renderState.currentRotX = euler.GetX();
            renderState.currentRotY = euler.GetY();
            renderState.currentRotZ = euler.GetZ();
        }
    }

    return impl_->accumulatorSeconds / kFixedStepSeconds;
}

void PhysicsWorld::InterpolateTransforms(ce::engine::World& world, float alpha) const
{
    alpha = std::clamp(alpha, 0.0f, 1.0f);
    auto view = world.Registry().view<PhysicsRenderState, ce::engine::Transform>();
    for (const auto entity : view)
    {
        const auto& renderState = view.get<PhysicsRenderState>(entity);
        auto& transform = view.get<ce::engine::Transform>(entity);
        transform.position.x = renderState.previousX + (renderState.currentX - renderState.previousX) * alpha;
        transform.position.y = renderState.previousY + (renderState.currentY - renderState.previousY) * alpha;
        transform.position.z = renderState.previousZ + (renderState.currentZ - renderState.previousZ) * alpha;
        transform.eulerRotationRadians.x = renderState.previousRotX + (renderState.currentRotX - renderState.previousRotX) * alpha;
        transform.eulerRotationRadians.y = renderState.previousRotY + (renderState.currentRotY - renderState.previousRotY) * alpha;
        transform.eulerRotationRadians.z = renderState.previousRotZ + (renderState.currentRotZ - renderState.previousRotZ) * alpha;
    }
}

std::vector<ImpactEvent> PhysicsWorld::DrainImpactEvents()
{
    std::lock_guard<std::mutex> lock(impl_->eventMutex);
    std::vector<ImpactEvent> drained;
    drained.swap(impl_->pendingImpacts);
    return drained;
}

std::vector<CollisionEvent> PhysicsWorld::DrainCollisionEvents()
{
    std::lock_guard<std::mutex> lock(impl_->eventMutex);
    std::vector<CollisionEvent> drained;
    drained.swap(impl_->pendingEvents);
    return drained;
}

namespace
{
struct SolidBodyFilter final : JPH::BodyFilter {
    JPH::BodyID excluded;
    bool ignoreSensors{},dynamicOnly{};
    bool ShouldCollide(const JPH::BodyID& id) const override { return id!=excluded; }
    bool ShouldCollideLocked(const JPH::Body& body) const override
    {
        return (!ignoreSensors || !body.IsSensor()) && (!dynamicOnly || body.IsDynamic());
    }
};
JPH::BodyID BodyToExclude(const ce::engine::World& world,std::int64_t id)
{
    const auto entity=static_cast<entt::entity>(id);
    const auto& registry=world.Registry();
    const auto* body=registry.valid(entity) ? registry.try_get<RigidBodyComponent>(entity) : nullptr;
    return body ? body->jphBody : JPH::BodyID{};
}
}
RaycastHit PhysicsWorld::CastRay(float originX, float originY, float originZ,
                                 float dirX, float dirY, float dirZ, float maxDistance,ce::engine::World* world,std::int64_t exclude,
                                 std::uint32_t zone)
{
    RaycastHit result;
    const JPH::RVec3 origin(originX, originY, originZ);
    const JPH::Vec3 direction = JPH::Vec3(dirX, dirY, dirZ).NormalizedOr(JPH::Vec3::sZero()) * maxDistance;
    const JPH::RRayCast ray(origin, direction);

    JPH::RayCastResult hit;
    SolidBodyFilter filter;
    if (world) {
        std::lock_guard lock(world->RegistryMutex());
        filter.excluded=BodyToExclude(*world,exclude);
        filter.ignoreSensors=true;
        if (exclude >= 0) zone = ZoneOfEntity(world->Registry(), static_cast<entt::entity>(exclude));
    }
    if (!impl_->physicsSystem.GetNarrowPhaseQuery().CastRay(ray,hit,{},ZoneLayerFilter(zone),filter))
        return result;

    result.hit = true;
    result.distance = hit.mFraction * maxDistance;

    {
        std::lock_guard<std::mutex> lock(impl_->eventMutex);
        const auto found = impl_->bodyToEntity.find(hit.mBodyID);
        result.hitEntity = found != impl_->bodyToEntity.end()
            ? static_cast<std::int64_t>(entt::to_integral(found->second)) : -1;
    }

    JPH::BodyLockRead bodyLock(impl_->physicsSystem.GetBodyLockInterface(), hit.mBodyID);
    if (bodyLock.Succeeded())
    {
        const auto hitPosition = ray.GetPointOnRay(hit.mFraction);
        const auto normal = bodyLock.GetBody().GetWorldSpaceSurfaceNormal(hit.mSubShapeID2, hitPosition);
        result.normalX = normal.GetX();
        result.normalY = normal.GetY();
        result.normalZ = normal.GetZ();
    }

    return result;
}

std::int64_t PhysicsWorld::FindInInteractionSphere(ce::engine::World& world,ce::engine::Vec3 center,float radius,
                                                   std::int64_t exclude,bool dynamicOnly) const
{
    SolidBodyFilter filter;
    std::uint32_t zone = 0;
    {
        std::lock_guard lock(world.RegistryMutex());
        filter.excluded=BodyToExclude(world,exclude);
        zone = ZoneOfEntity(world.Registry(), static_cast<entt::entity>(exclude));
    }
    filter.ignoreSensors=true;
    filter.dynamicOnly=dynamicOnly;
    const JPH::SphereShape sphere(radius);
    const JPH::RVec3 position(center.x,center.y,center.z);
    JPH::ClosestHitCollisionCollector<JPH::CollideShapeCollector> overlap;
    impl_->physicsSystem.GetNarrowPhaseQuery().CollideShape(&sphere,JPH::Vec3::sReplicate(1.0f),
        JPH::RMat44::sTranslation(position),{},position,overlap,{},ZoneLayerFilter(zone),filter);
    if (!overlap.HadHit()) return -1;
    std::lock_guard lock(impl_->eventMutex);
    const auto found=impl_->bodyToEntity.find(overlap.mHit.mBodyID2);
    return found!=impl_->bodyToEntity.end() ? static_cast<std::int64_t>(entt::to_integral(found->second)) : -1;
}

bool PhysicsWorld::TeleportWithClearance(ce::engine::World& world,std::int64_t entity,ce::engine::Vec3 feet)
{
    const auto handle=static_cast<entt::entity>(entity);
    SolidBodyFilter filter;
    std::uint32_t zone = 0;
    {
        std::lock_guard lock(world.RegistryMutex());
        if (!world.Registry().valid(handle)) return false;
        filter.excluded=BodyToExclude(world,entity);
        filter.ignoreSensors=true;
        zone = ZoneOfEntity(world.Registry(), handle);
    }
    auto character=impl_->characters.find(handle);
    JPH::RefConst<JPH::Shape> shape;
    JPH::Vec3 offset(0,0,0);
    if (character!=impl_->characters.end()) {
        shape=character->second->GetShape();
        offset=shape->GetCenterOfMass();
    } else {
        shape=JPH::CapsuleShapeSettings(0.5f,0.30f).Create().Get();
        offset=JPH::Vec3(0,0.80f,0);
    }
    if (!shape) return false;
    const JPH::RVec3 position(feet.x,feet.y+0.045f,feet.z);
    JPH::AnyHitCollisionCollector<JPH::CollideShapeCollector> overlap;
    impl_->physicsSystem.GetNarrowPhaseQuery().CollideShape(shape,JPH::Vec3::sReplicate(1.0f),
        JPH::RMat44::sTranslation(position+JPH::RVec3(offset)),{},position,overlap,{},ZoneLayerFilter(zone),filter);
    if (overlap.HadHit()) return false;
    if (!SetPosition(world,entity,feet.x,feet.y+0.045f,feet.z)) return false;
    if (character!=impl_->characters.end()) {
        character->second->SetPosition(position);
        character->second->SetLinearVelocity(JPH::Vec3::sZero());
    } else SetLinearVelocity(world,entity,0,0,0);
    return true;
}

namespace
{
// Shared lookup used by every per-entity method below: validates the
// entity id and returns its live JPH::BodyID, or an invalid BodyID if the
// entity doesn't exist, has no RigidBodyComponent, or its body hasn't been
// created yet by the reconciliation pass in Advance().
JPH::BodyID FindBodyId(ce::engine::World& world, std::int64_t entity)
{
    const auto entityHandle = static_cast<entt::entity>(entity);
    auto& registry = world.Registry();
    if (!registry.valid(entityHandle))
        return {};
    if (const auto* rigidBody = registry.try_get<RigidBodyComponent>(entityHandle))
        return rigidBody->jphBody;
    return {};
}
} // namespace

void PhysicsWorld::ApplyForce(ce::engine::World& world, std::int64_t entity, float x, float y, float z)
{
    std::lock_guard<std::mutex> lock(world.RegistryMutex());
    const auto bodyId = FindBodyId(world, entity);
    if (bodyId.IsInvalid())
        return;
    impl_->physicsSystem.GetBodyInterface().AddForce(bodyId, JPH::Vec3(x, y, z));
}

void PhysicsWorld::ApplyImpulse(ce::engine::World& world, std::int64_t entity, float x, float y, float z)
{
    std::lock_guard<std::mutex> lock(world.RegistryMutex());
    const auto bodyId = FindBodyId(world, entity);
    if (bodyId.IsInvalid())
        return;
    impl_->physicsSystem.GetBodyInterface().AddImpulse(bodyId, JPH::Vec3(x, y, z));
}

void PhysicsWorld::SetLinearVelocity(ce::engine::World& world, std::int64_t entity, float x, float y, float z)
{
    std::lock_guard<std::mutex> lock(world.RegistryMutex());
    const auto bodyId = FindBodyId(world, entity);
    if (bodyId.IsInvalid())
        return;
    impl_->physicsSystem.GetBodyInterface().SetLinearVelocity(bodyId, JPH::Vec3(x, y, z));
}

void PhysicsWorld::GetLinearVelocity(ce::engine::World& world, std::int64_t entity, float& outX, float& outY, float& outZ) const
{
    outX = outY = outZ = 0.0f;
    std::lock_guard<std::mutex> lock(world.RegistryMutex());
    const auto bodyId = FindBodyId(world, entity);
    if (bodyId.IsInvalid())
        return;
    const auto velocity = impl_->physicsSystem.GetBodyInterface().GetLinearVelocity(bodyId);
    outX = velocity.GetX();
    outY = velocity.GetY();
    outZ = velocity.GetZ();
}

void PhysicsWorld::SetAngularVelocity(ce::engine::World& world, std::int64_t entity, float x, float y, float z)
{
    std::lock_guard<std::mutex> lock(world.RegistryMutex());
    const auto bodyId = FindBodyId(world, entity);
    if (bodyId.IsInvalid())
        return;
    impl_->physicsSystem.GetBodyInterface().SetAngularVelocity(bodyId, JPH::Vec3(x, y, z));
}

bool PhysicsWorld::GetBodyRotation(ce::engine::World& world, std::int64_t entity, float outXyzw[4]) const
{
    std::lock_guard<std::mutex> lock(world.RegistryMutex());
    const auto bodyId = FindBodyId(world, entity);
    if (bodyId.IsInvalid())
        return false;
    const auto rotation = impl_->physicsSystem.GetBodyInterface().GetRotation(bodyId);
    outXyzw[0] = rotation.GetX(); outXyzw[1] = rotation.GetY(); outXyzw[2] = rotation.GetZ(); outXyzw[3] = rotation.GetW();
    return true;
}

bool PhysicsWorld::DriveBodyToPose(ce::engine::World& world, std::int64_t entity, ce::engine::Vec3 position, const float targetXyzw[4])
{
    std::lock_guard<std::mutex> lock(world.RegistryMutex());
    const auto bodyId = FindBodyId(world, entity);
    if (bodyId.IsInvalid())
        return false;
    auto& bodies = impl_->physicsSystem.GetBodyInterface();
    // Mass-aware limits: a light object keeps up with a fast hand, a heavy one lags (and is stopped by geometry as usual).
    float mass = 10.0f;
    {
        JPH::BodyLockRead lockBody(impl_->physicsSystem.GetBodyLockInterface(), bodyId);
        if (lockBody.Succeeded() && lockBody.GetBody().GetMotionProperties() != nullptr) {
            const float inverse = lockBody.GetBody().GetMotionProperties()->GetInverseMass();
            if (inverse > 1.0e-4f) mass = 1.0f / inverse;
        }
    }
    const float massScale = std::sqrt(10.0f / std::max(mass, 0.1f));
    const float maxLinear = std::clamp(12.0f * massScale, 2.0f, 15.0f);
    const float maxAngular = std::clamp(14.0f * massScale, 3.0f, 18.0f);
    const JPH::Vec3 delta = JPH::Vec3(position.x, position.y, position.z) - bodies.GetPosition(bodyId);
    const float distance = delta.Length();
    const float linearSpeed = std::min(maxLinear, distance * 14.0f);
    bodies.SetLinearVelocity(bodyId, distance > 1.0e-5f ? delta * (linearSpeed / distance) : JPH::Vec3::sZero());
    JPH::Quat target(targetXyzw[0], targetXyzw[1], targetXyzw[2], targetXyzw[3]);
    if (target.LengthSq() < 1.0e-6f) return true;
    target = target.Normalized();
    JPH::Quat difference = target * bodies.GetRotation(bodyId).Conjugated();
    if (difference.GetW() < 0.0f) difference = -difference;   // the short way round
    JPH::Vec3 axis;
    float angle;
    difference.GetAxisAngle(axis, angle);
    const float angularSpeed = std::min(maxAngular, angle * 14.0f);
    bodies.SetAngularVelocity(bodyId, angle > 1.0e-4f ? axis * angularSpeed : JPH::Vec3::sZero());
    return true;
}

RestoredBodyMotion PhysicsWorld::CaptureBodyMotion(ce::engine::World& world, std::int64_t entity) const
{
    std::lock_guard lock(world.RegistryMutex());
    const auto& registry = world.Registry();
    const auto handle = static_cast<entt::entity>(entity);
    if (!registry.valid(handle)) return {};
    const auto* body = registry.try_get<RigidBodyComponent>(handle);
    if (body == nullptr || body->motionType != MotionType::Dynamic) return {};
    if (body->jphBody.IsInvalid()) {
        if (const auto* restored = registry.try_get<RestoredBodyMotion>(handle)) return *restored;
        return {};
    }
    auto& bodies = impl_->physicsSystem.GetBodyInterface();
    const auto linear = bodies.GetLinearVelocity(body->jphBody);
    const auto angular = bodies.GetAngularVelocity(body->jphBody);
    return {linear.GetX(), linear.GetY(), linear.GetZ(), angular.GetX(), angular.GetY(), angular.GetZ()};
}

void PhysicsWorld::SetZoneGravity(ce::engine::World& world, std::uint32_t zone, float metersPerSecondSquared)
{
    if (!(metersPerSecondSquared >= 0.0f) || zone >= Layers::maximumZones) return;
    impl_->zoneGravity[zone] = metersPerSecondSquared;
    // The caller holds World::RegistryMutex(): the zone manager's created hook runs inside its locked placement and update.
    auto& registry = world.Registry();
    auto& bodies = impl_->physicsSystem.GetBodyInterface();
    for (const auto entity : registry.view<RigidBodyComponent>())
        if (ZoneOfEntity(registry, entity) == zone) {
            const auto& body = registry.get<RigidBodyComponent>(entity);
            if (!body.jphBody.IsInvalid()) bodies.SetGravityFactor(body.jphBody, metersPerSecondSquared / 9.81f);
        }
}

float PhysicsWorld::ZoneGravity(std::uint32_t zone) const { return impl_->GravityOf(zone); }

void PhysicsWorld::SetUpField(UpField field) { impl_->upField = std::move(field); }

ce::engine::Vec3 PhysicsWorld::UpAt(std::uint32_t zone, ce::engine::Vec3 local) const
{
    const JPH::Vec3 up = impl_->UpOf(zone, JPH::Vec3(local.x, local.y, local.z));
    return {up.GetX(), up.GetY(), up.GetZ()};
}

void PhysicsWorld::ShiftEntityFrame(entt::registry& registry, entt::entity entity, const ce::engine::FrameShift& shift)
{
    using ce::engine::Vec3;
    const JPH::Quat relative(shift.rotation[1], shift.rotation[2], shift.rotation[3], shift.rotation[0]);
    const auto position = [&](Vec3 local) {
        const JPH::Vec3 moved = relative * JPH::Vec3(local.x - shift.translation.x, local.y - shift.translation.y, local.z - shift.translation.z);
        return Vec3{moved.GetX(), moved.GetY(), moved.GetZ()};
    };
    const auto euler = [&](float x, float y, float z) {
        return (relative * JPH::Quat::sEulerAngles(JPH::Vec3(x, y, z))).GetEulerAngles();
    };
    auto& bodies = impl_->physicsSystem.GetBodyInterface();
    auto& transform = registry.get<ce::engine::Transform>(entity);
    transform.position = position(transform.position);
    const auto rotation = euler(transform.eulerRotationRadians.x, transform.eulerRotationRadians.y, transform.eulerRotationRadians.z);
    transform.eulerRotationRadians = {rotation.GetX(), rotation.GetY(), rotation.GetZ()};
    if (auto* state = registry.try_get<PhysicsRenderState>(entity)) {
        const auto previous = position({state->previousX, state->previousY, state->previousZ});
        const auto current = position({state->currentX, state->currentY, state->currentZ});
        state->previousX = previous.x; state->previousY = previous.y; state->previousZ = previous.z;
        state->currentX = current.x; state->currentY = current.y; state->currentZ = current.z;
        const auto previousRotation = euler(state->previousRotX, state->previousRotY, state->previousRotZ);
        const auto currentRotation = euler(state->currentRotX, state->currentRotY, state->currentRotZ);
        state->previousRotX = previousRotation.GetX(); state->previousRotY = previousRotation.GetY(); state->previousRotZ = previousRotation.GetZ();
        state->currentRotX = currentRotation.GetX(); state->currentRotY = currentRotation.GetY(); state->currentRotZ = currentRotation.GetZ();
    }
    if (const auto* body = registry.try_get<RigidBodyComponent>(entity); body != nullptr && !body->jphBody.IsInvalid()) {
        JPH::RVec3 bodyPosition; JPH::Quat bodyRotation;
        bodies.GetPositionAndRotation(body->jphBody, bodyPosition, bodyRotation);
        const auto moved = position({static_cast<float>(bodyPosition.GetX()), static_cast<float>(bodyPosition.GetY()), static_cast<float>(bodyPosition.GetZ())});
        const bool moving = body->motionType != MotionType::Static;
        const JPH::Vec3 linear = relative * bodies.GetLinearVelocity(body->jphBody);
        const JPH::Vec3 angular = relative * bodies.GetAngularVelocity(body->jphBody);
        bodies.SetPositionAndRotation(body->jphBody, JPH::RVec3(moved.x, moved.y, moved.z), (relative * bodyRotation).Normalized(),
                                      moving ? JPH::EActivation::Activate : JPH::EActivation::DontActivate);
        if (moving) { bodies.SetLinearVelocity(body->jphBody, linear); bodies.SetAngularVelocity(body->jphBody, angular); }
    }
    if (const auto character = impl_->characters.find(entity); character != impl_->characters.end()) {
        const auto feet = character->second->GetPosition();
        const auto moved = position({static_cast<float>(feet.GetX()), static_cast<float>(feet.GetY()), static_cast<float>(feet.GetZ())});
        character->second->SetPosition(JPH::RVec3(moved.x, moved.y, moved.z));
        character->second->SetLinearVelocity(relative * character->second->GetLinearVelocity());
    }
}

void PhysicsWorld::ApplyZoneShift(ce::engine::World& world, std::uint32_t zone, const ce::engine::FrameShift& shift)
{
    std::lock_guard lock(world.RegistryMutex());
    auto& registry = world.Registry();
    for (const auto entity : registry.view<ce::engine::Transform>())
        if (ZoneOfEntity(registry, entity) == zone) ShiftEntityFrame(registry, entity, shift);
}

bool PhysicsWorld::MoveEntityToZone(ce::engine::World& world, entt::entity entity, std::uint32_t, std::uint32_t to, const ce::engine::FrameShift& shift)
{
    std::lock_guard lock(world.RegistryMutex());
    auto& registry = world.Registry();
    ShiftEntityFrame(registry, entity, shift);
    if (const auto character = impl_->characters.find(entity); character != impl_->characters.end()) {
        // A character is simulated through its inner body, which carries the zone in its object layer.
        const auto inner = character->second->GetInnerBodyID();
        if (!inner.IsInvalid()) impl_->physicsSystem.GetBodyInterface().SetObjectLayer(inner, Layers::For(to, true));
        return true;
    }
    const auto* body = registry.try_get<RigidBodyComponent>(entity);
    if (body != nullptr && !body->jphBody.IsInvalid()) {
        auto& bodies = impl_->physicsSystem.GetBodyInterface();
        bodies.SetObjectLayer(body->jphBody, Layers::For(to, body->motionType != MotionType::Static));
        bodies.SetGravityFactor(body->jphBody, impl_->GravityOf(to) / 9.81f);
    }
    return true;
}

bool PhysicsWorld::CreateCharacter(ce::engine::World& world, std::int64_t entity,
                                   float capsuleRadius, float capsuleHalfHeight,
                                   float maxSlopeAngleDegrees)
{
    const auto entityHandle = static_cast<entt::entity>(entity);
    if (impl_->characters.contains(entityHandle))
        return false;

    JPH::RVec3 startPosition(0, 0, 0);
    std::uint32_t zone = 0;
    {
        std::lock_guard<std::mutex> lock(world.RegistryMutex());
        auto& registry = world.Registry();
        if (!registry.valid(entityHandle))
            return false;
        if (const auto* transform = registry.try_get<ce::engine::Transform>(entityHandle))
            startPosition = JPH::RVec3(transform->position.x, transform->position.y, transform->position.z);
        zone = ZoneOfEntity(registry, entityHandle);
        registry.emplace_or_replace<CharacterControllerTag>(entityHandle);
    }

    // Jolt's own documented convention: "make sure the shape is made so that
    // the bottom of the shape is at (0, 0, 0)" -- a CapsuleShape is centered
    // on its own origin, so it's shifted up by its own half-extent
    // (halfHeight + radius) via RotatedTranslatedShape.
    const auto capsule = JPH::CapsuleShapeSettings(capsuleHalfHeight, capsuleRadius).Create().Get();
    const auto offsetCapsule = JPH::RotatedTranslatedShapeSettings(
        JPH::Vec3(0, capsuleHalfHeight + capsuleRadius, 0), JPH::Quat::sIdentity(), capsule).Create().Get();

    JPH::CharacterVirtualSettings settings;
    settings.mShape = offsetCapsule;
    settings.mMaxSlopeAngle = JPH::DegreesToRadians(maxSlopeAngleDegrees);
    settings.mInnerBodyLayer = Layers::For(zone, true);

    auto character = new JPH::CharacterVirtual(&settings, startPosition, JPH::Quat::sIdentity(),
                                               static_cast<JPH::uint64>(entt::to_integral(entityHandle)),
                                               &impl_->physicsSystem);
    impl_->characters[entityHandle] = character;
    return true;
}

void PhysicsWorld::DestroyCharacter(std::int64_t entity)
{
    const auto entityHandle = static_cast<entt::entity>(entity);
    impl_->characters.erase(entityHandle);
    std::lock_guard<std::mutex> lock(impl_->eventMutex);
    impl_->characterContactsLastTick.erase(entityHandle);
}

void PhysicsWorld::UpdateCharacter(ce::engine::World& world, std::int64_t entity,
                                   float desiredHorizontalX, float desiredHorizontalZ,
                                   float jumpSpeed, float dt)
{
    const auto entityHandle = static_cast<entt::entity>(entity);
    const auto found = impl_->characters.find(entityHandle);
    if (found == impl_->characters.end() || dt <= 0.0f)
        return;
    auto& character = *found->second;
    std::uint32_t characterZone = 0;
    {
        std::lock_guard lock(world.RegistryMutex());
        characterZone = ZoneOfEntity(world.Registry(), entityHandle);
    }

    // Up at the character itself (radial on a spatial body). The capsule stands along it, gravity pulls against it, and the
    // walking intent, given in the zone's horizontal plane, is tilted into the plane the character stands on.
    const JPH::Vec3 up = impl_->UpOf(characterZone, JPH::Vec3(character.GetPosition()));
    const JPH::Quat tilt = JPH::Quat::sFromTo(JPH::Vec3::sAxisY(), up);
    character.SetUp(up);
    character.SetRotation(tilt);
    const JPH::Vec3 gravity = up * -impl_->GravityOf(characterZone);
    const JPH::Vec3 horizontalIntent = tilt * JPH::Vec3(desiredHorizontalX, 0.0f, desiredHorizontalZ);
    JPH::Vec3 newVelocity;
    if (character.IsSupported())
    {
        // Matches Jolt's own documented ExtendedUpdate usage pattern exactly
        // (CharacterVirtual.h's comment above the function): ground velocity
        // (so the character rides moving platforms correctly) plus player
        // intent plus optional jump plus one tick of gravity.
        newVelocity = character.GetGroundVelocity() + horizontalIntent + dt * gravity;
        if (jumpSpeed > 0.0f)
            newVelocity += up * jumpSpeed;
    }
    else
    {
        // Airborne: keep the vertical velocity Jolt is already tracking
        // (falling/jump arc), replace horizontal with fresh player intent.
        const auto currentVelocity = character.GetLinearVelocity();
        newVelocity = horizontalIntent + up * currentVelocity.Dot(up) + dt * gravity;
    }
    character.SetLinearVelocity(newVelocity);

    JPH::CharacterVirtual::ExtendedUpdateSettings updateSettings;
    character.ExtendedUpdate(dt, gravity, updateSettings,
                             JPH::BroadPhaseLayerFilter{}, ZoneLayerFilter(characterZone),
                             JPH::BodyFilter{}, JPH::ShapeFilter{}, impl_->tempAllocator);

    // Derive Begin/End collision events for this character from Jolt's own
    // GetActiveContacts() (its separate contact system -- see
    // characterContactsLastTick's comment) and push them into the same
    // queue rigid-body contacts use, so a Pod reacts identically either way.
    {
        std::unordered_set<JPH::BodyID> currentContacts;
        for (const auto& contact : character.GetActiveContacts())
            if (contact.mHadCollision)
                currentContacts.insert(contact.mBodyB);

        std::lock_guard<std::mutex> eventLock(impl_->eventMutex);
        auto& lastContacts = impl_->characterContactsLastTick[entityHandle];
        const auto otherEntityFor = [this](const JPH::BodyID& bodyId) -> std::int64_t
        {
            const auto found = impl_->bodyToEntity.find(bodyId);
            return found != impl_->bodyToEntity.end() ? static_cast<std::int64_t>(entt::to_integral(found->second)) : -1;
        };
        for (const auto& bodyId : currentContacts)
        {
            if (!lastContacts.contains(bodyId))
            {
                CollisionEvent event;
                event.kind = CollisionEvent::Kind::Begin;
                event.entityA = entity;
                event.entityB = otherEntityFor(bodyId);
                impl_->pendingEvents.push_back(event);
            }
        }
        for (const auto& bodyId : lastContacts)
        {
            if (!currentContacts.contains(bodyId))
            {
                CollisionEvent event;
                event.kind = CollisionEvent::Kind::End;
                event.entityA = entity;
                event.entityB = otherEntityFor(bodyId);
                impl_->pendingEvents.push_back(event);
            }
        }
        lastContacts = std::move(currentContacts);
    }

    std::lock_guard<std::mutex> lock(world.RegistryMutex());
    auto& registry = world.Registry();
    if (registry.valid(entityHandle))
    {
        if (auto* transform = registry.try_get<ce::engine::Transform>(entityHandle))
        {
            const auto position = character.GetPosition();
            transform->position.x = static_cast<float>(position.GetX());
            transform->position.y = static_cast<float>(position.GetY());
            transform->position.z = static_cast<float>(position.GetZ());
        }
    }
}

bool PhysicsWorld::IsCharacterGrounded(std::int64_t entity) const
{
    const auto found = impl_->characters.find(static_cast<entt::entity>(entity));
    return found != impl_->characters.end() && found->second->IsSupported();
}

CharacterMotionState PhysicsWorld::GetCharacterMotionState(std::int64_t entity) const
{
    const auto found = impl_->characters.find(static_cast<entt::entity>(entity));
    if (found == impl_->characters.end())
        return {};

    const auto velocity = found->second->GetLinearVelocity();
    return { velocity.GetX(), velocity.GetY(), velocity.GetZ(), found->second->IsSupported() };
}

// ---------------------------------------------------------------------------------------------------------------------------
// Overlap queries, attachments and joints (Order 005, Phase 1).
// ---------------------------------------------------------------------------------------------------------------------------
namespace
{
JPH::RefConst<JPH::Shape> MakeQueryShape(PhysicsWorld::QueryShape shape, float a, float b, float c)
{
    switch (shape) {
    case PhysicsWorld::QueryShape::Sphere: return JPH::SphereShapeSettings(std::max(a, 0.001f)).Create().Get();
    case PhysicsWorld::QueryShape::Capsule: return JPH::CapsuleShapeSettings(std::max(b, 0.001f), std::max(a, 0.001f)).Create().Get();
    case PhysicsWorld::QueryShape::Box:
    default: return JPH::BoxShapeSettings(JPH::Vec3(std::max(a, 0.001f), std::max(b, 0.001f), std::max(c, 0.001f))).Create().Get();
    }
}
} // namespace

std::vector<std::int64_t> PhysicsWorld::Overlap(ce::engine::World& world, QueryShape shape, ce::engine::Vec3 center, float a, float b, float c,
                                                float yaw, std::uint32_t zone, bool includeSensors, std::size_t limit) const
{
    std::vector<std::int64_t> result;
    if (limit == 0 || !std::isfinite(center.x + center.y + center.z + a + b + c + yaw)) return result;
    const auto query = MakeQueryShape(shape, a, b, c);
    if (query == nullptr) return result;
    const JPH::RVec3 position(center.x, center.y, center.z);
    const auto transform = JPH::RMat44::sRotationTranslation(JPH::Quat::sRotation(JPH::Vec3::sAxisY(), yaw), position);
    SolidBodyFilter filter;
    filter.ignoreSensors = !includeSensors;
    JPH::AllHitCollisionCollector<JPH::CollideShapeCollector> hits;
    impl_->physicsSystem.GetNarrowPhaseQuery().CollideShape(query.GetPtr(), JPH::Vec3::sReplicate(1.0f), transform, JPH::CollideShapeSettings(),
                                                           position, hits, {}, ZoneLayerFilter(zone), filter);
    {
        std::lock_guard eventLock(impl_->eventMutex);
        for (const auto& hit : hits.mHits) {
            const auto found = impl_->bodyToEntity.find(hit.mBodyID2);
            if (found == impl_->bodyToEntity.end()) continue;
            const auto handle = static_cast<std::int64_t>(entt::to_integral(found->second));
            if (std::find(result.begin(), result.end(), handle) == result.end() && result.size() < limit) result.push_back(handle);
        }
    }
    // Character controllers are not bodies in the system, so test them against the shape directly.
    JPH::CollideShapeSettings settings;
    for (const auto& [entity, character] : impl_->characters) {
        const auto handle = static_cast<std::int64_t>(entt::to_integral(entity));
        if (result.size() >= limit || std::find(result.begin(), result.end(), handle) != result.end()) continue;
        std::uint32_t characterZone = 0;
        {
            std::lock_guard lock(world.RegistryMutex());
            characterZone = ZoneOfEntity(world.Registry(), entity);
        }
        if (characterZone != zone) continue;
        JPH::AnyHitCollisionCollector<JPH::CollideShapeCollector> any;
        JPH::CollisionDispatch::sCollideShapeVsShape(query.GetPtr(), character->GetShape(), JPH::Vec3::sReplicate(1.0f), JPH::Vec3::sReplicate(1.0f),
            JPH::Mat44(transform), JPH::Mat44(character->GetWorldTransform()), JPH::SubShapeIDCreator(), JPH::SubShapeIDCreator(), settings, any);
        if (any.HadHit()) result.push_back(handle);
    }
    return result;
}

std::vector<std::int64_t> PhysicsWorld::Contents(ce::engine::World& world, std::int64_t entity, bool includeSensors, std::size_t limit) const
{
    std::vector<std::int64_t> result;
    const auto handle = static_cast<entt::entity>(entity);
    JPH::BodyID self;
    JPH::RefConst<JPH::Shape> shape;
    JPH::RVec3 position;
    JPH::Quat rotation;
    std::uint32_t zone = 0;
    {
        std::lock_guard lock(world.RegistryMutex());
        auto& registry = world.Registry();
        if (!registry.valid(handle)) return result;
        const auto* body = registry.try_get<RigidBodyComponent>(handle);
        const auto* collider = registry.try_get<ColliderComponent>(handle);
        const auto* transform = registry.try_get<ce::engine::Transform>(handle);
        if (body == nullptr || collider == nullptr || transform == nullptr) return result;
        self = body->jphBody;
        shape = MakeShape(*collider);
        zone = ZoneOfEntity(registry, handle);
        position = JPH::RVec3(transform->position.x, transform->position.y, transform->position.z);
        rotation = JPH::Quat::sEulerAngles(JPH::Vec3(transform->eulerRotationRadians.x, transform->eulerRotationRadians.y, transform->eulerRotationRadians.z));
        if (!self.IsInvalid()) impl_->physicsSystem.GetBodyInterface().GetPositionAndRotation(self, position, rotation);
    }
    if (shape == nullptr) return result;
    SolidBodyFilter filter;
    filter.excluded = self;
    filter.ignoreSensors = !includeSensors;
    JPH::AllHitCollisionCollector<JPH::CollideShapeCollector> hits;
    impl_->physicsSystem.GetNarrowPhaseQuery().CollideShape(shape.GetPtr(), JPH::Vec3::sReplicate(1.0f), JPH::RMat44::sRotationTranslation(rotation, position),
                                                           JPH::CollideShapeSettings(), position, hits, {}, ZoneLayerFilter(zone), filter);
    std::lock_guard eventLock(impl_->eventMutex);
    for (const auto& hit : hits.mHits) {
        const auto found = impl_->bodyToEntity.find(hit.mBodyID2);
        if (found == impl_->bodyToEntity.end()) continue;
        const auto other = static_cast<std::int64_t>(entt::to_integral(found->second));
        if (other != entity && std::find(result.begin(), result.end(), other) == result.end() && result.size() < limit) result.push_back(other);
    }
    return result;
}

bool PhysicsWorld::Contains(ce::engine::World& world, std::int64_t container, std::int64_t inner) const
{
    JPH::BodyID body;
    JPH::RVec3 point;
    std::uint32_t zone = 0;
    {
        std::lock_guard lock(world.RegistryMutex());
        auto& registry = world.Registry();
        const auto c = static_cast<entt::entity>(container), i = static_cast<entt::entity>(inner);
        if (!registry.valid(c) || !registry.valid(i)) return false;
        const auto* rigidBody = registry.try_get<RigidBodyComponent>(c);
        const auto* transform = registry.try_get<ce::engine::Transform>(i);
        if (rigidBody == nullptr || transform == nullptr || rigidBody->jphBody.IsInvalid()) return false;
        body = rigidBody->jphBody;
        point = JPH::RVec3(transform->position.x, transform->position.y, transform->position.z);
        zone = ZoneOfEntity(registry, c);
    }
    JPH::AllHitCollisionCollector<JPH::CollidePointCollector> hits;
    impl_->physicsSystem.GetNarrowPhaseQuery().CollidePoint(point, hits, {}, ZoneLayerFilter(zone));
    return std::any_of(hits.mHits.begin(), hits.mHits.end(), [&](const auto& hit) { return hit.mBodyID == body; });
}

void PhysicsWorld::SetEntityIdentity(EntityIdentity identity) { impl_->identity = std::move(identity); }

bool PhysicsWorld::Attach(ce::engine::World& world, std::int64_t child, std::int64_t parent, ce::engine::Vec3 localPosition, ce::engine::Vec3 localEuler)
{
    std::lock_guard lock(world.RegistryMutex());
    auto& registry = world.Registry();
    const auto c = static_cast<entt::entity>(child), p = static_cast<entt::entity>(parent);
    if (c == p || !registry.valid(c) || !registry.valid(p)) return false;
    const std::string parentId = impl_->identity.idOf ? impl_->identity.idOf(registry, p) : std::string{};
    if (parentId.empty() || !registry.all_of<ce::engine::Transform>(c) || !registry.all_of<ce::engine::Transform>(p)) return false;
    // Refuse a cycle: the parent must not already follow the child.
    {
        std::unordered_map<std::string, entt::entity> byId;
        impl_->Index(registry, byId);
        auto current = p;
        for (int depth = 0; depth < 32; ++depth) {
            if (current == c) return false;
            const auto* attached = registry.try_get<AttachedComponent>(current);
            if (attached == nullptr) break;
            const auto next = byId.find(attached->parentInstanceId);
            if (next == byId.end()) break;
            current = next->second;
        }
    }
    const bool wasAttached = registry.all_of<AttachedComponent>(c);
    AttachedComponent attached = wasAttached ? registry.get<AttachedComponent>(c) : AttachedComponent{};
    attached.parentInstanceId = parentId;
    attached.localX = localPosition.x; attached.localY = localPosition.y; attached.localZ = localPosition.z;
    attached.localRotX = localEuler.x; attached.localRotY = localEuler.y; attached.localRotZ = localEuler.z;
    if (auto* body = registry.try_get<RigidBodyComponent>(c); body != nullptr && !wasAttached) {
        attached.hadBody = true;
        attached.restoreMotion = body->motionType;
        body->motionType = MotionType::Kinematic;
        if (!body->jphBody.IsInvalid()) {
            auto& bodies = impl_->physicsSystem.GetBodyInterface();
            bodies.SetObjectLayer(body->jphBody, Layers::For(ZoneOfEntity(registry, c), true));
            bodies.SetMotionType(body->jphBody, JPH::EMotionType::Kinematic, JPH::EActivation::Activate);
        }
    }
    registry.emplace_or_replace<AttachedComponent>(c, attached);
    return true;
}

bool PhysicsWorld::Detach(ce::engine::World& world, std::int64_t child)
{
    std::lock_guard lock(world.RegistryMutex());
    auto& registry = world.Registry();
    const auto c = static_cast<entt::entity>(child);
    if (!registry.valid(c) || !registry.all_of<AttachedComponent>(c)) return false;
    const auto attached = registry.get<AttachedComponent>(c);
    registry.remove<AttachedComponent>(c);
    if (auto* body = registry.try_get<RigidBodyComponent>(c); body != nullptr && attached.hadBody) {
        body->motionType = attached.restoreMotion;
        if (!body->jphBody.IsInvalid()) {
            auto& bodies = impl_->physicsSystem.GetBodyInterface();
            bodies.SetObjectLayer(body->jphBody, Layers::For(ZoneOfEntity(registry, c), body->motionType != MotionType::Static));
            bodies.SetMotionType(body->jphBody, ToJoltMotionType(body->motionType), JPH::EActivation::Activate);
            if (body->motionType == MotionType::Dynamic) bodies.SetLinearAndAngularVelocity(body->jphBody, JPH::Vec3::sZero(), JPH::Vec3::sZero());
        }
    }
    return true;
}

std::int64_t PhysicsWorld::CreateJoint(ce::engine::World& world, std::int64_t a, std::int64_t b, JointKind kind, ce::engine::Vec3 anchor,
                                       ce::engine::Vec3 axis, float limitMin, float limitMax)
{
    std::lock_guard lock(world.RegistryMutex());
    auto& registry = world.Registry();
    const auto ea = static_cast<entt::entity>(a), eb = static_cast<entt::entity>(b);
    if (ea == eb || !registry.valid(ea) || !registry.valid(eb)) return -1;
    const std::string idB = impl_->identity.idOf ? impl_->identity.idOf(registry, eb) : std::string{};
    const auto* ta = registry.try_get<ce::engine::Transform>(ea);
    const auto* tb = registry.try_get<ce::engine::Transform>(eb);
    if (idB.empty() || ta == nullptr || tb == nullptr || !registry.all_of<RigidBodyComponent, ColliderComponent>(ea)
        || !registry.all_of<RigidBodyComponent, ColliderComponent>(eb)) return -1;
    if (!std::isfinite(anchor.x + anchor.y + anchor.z + axis.x + axis.y + axis.z + limitMin + limitMax)) return -1;
    JPH::Vec3 axisWorld(axis.x, axis.y, axis.z);
    if ((kind == JointKind::Hinge || kind == JointKind::Slider) && axisWorld.LengthSq() < 1e-8f) return -1;
    axisWorld = axisWorld.NormalizedOr(JPH::Vec3::sAxisY());
    // The bodies' current poses (from the live body when there is one, otherwise the transform).
    const auto pose = [&](entt::entity entity, const ce::engine::Transform& transform, JPH::RVec3& position, JPH::Quat& rotation) {
        position = JPH::RVec3(transform.position.x, transform.position.y, transform.position.z);
        rotation = JPH::Quat::sEulerAngles(JPH::Vec3(transform.eulerRotationRadians.x, transform.eulerRotationRadians.y, transform.eulerRotationRadians.z));
        const auto& body = registry.get<RigidBodyComponent>(entity);
        if (!body.jphBody.IsInvalid()) impl_->physicsSystem.GetBodyInterface().GetPositionAndRotation(body.jphBody, position, rotation);
    };
    JPH::RVec3 posA, posB;
    JPH::Quat rotA, rotB;
    pose(ea, *ta, posA, rotA);
    pose(eb, *tb, posB, rotB);
    const JPH::Vec3 anchorWorld(anchor.x, anchor.y, anchor.z);
    const auto localA = rotA.Conjugated() * (anchorWorld - JPH::Vec3(posA));
    const auto localB = rotB.Conjugated() * (anchorWorld - JPH::Vec3(posB));
    const auto axisLocal = rotA.Conjugated() * axisWorld;

    auto& set = registry.get_or_emplace<JointComponent>(ea);
    if (set.joints.size() >= 32) return -1;
    JointSpec spec;
    spec.id = set.nextId++;
    spec.kind = kind;
    spec.other = idB;
    spec.anchorAX = localA.GetX(); spec.anchorAY = localA.GetY(); spec.anchorAZ = localA.GetZ();
    spec.anchorBX = localB.GetX(); spec.anchorBY = localB.GetY(); spec.anchorBZ = localB.GetZ();
    spec.axisX = axisLocal.GetX(); spec.axisY = axisLocal.GetY(); spec.axisZ = axisLocal.GetZ();
    spec.limitMin = limitMin;
    spec.limitMax = limitMax;
    set.joints.push_back(spec);
    return spec.id;
}

bool PhysicsWorld::DestroyJoint(ce::engine::World& world, std::int64_t a, int id)
{
    std::lock_guard lock(world.RegistryMutex());
    auto& registry = world.Registry();
    const auto ea = static_cast<entt::entity>(a);
    if (!registry.valid(ea)) return false;
    auto* set = registry.try_get<JointComponent>(ea);
    if (set == nullptr) return false;
    const auto it = std::find_if(set->joints.begin(), set->joints.end(), [&](const auto& spec) { return spec.id == id; });
    if (it == set->joints.end()) return false;
    set->joints.erase(it);
    if (const auto live = impl_->joints.find({ea, id}); live != impl_->joints.end()) {
        impl_->physicsSystem.RemoveConstraint(live->second.GetPtr());
        impl_->joints.erase(live);
    }
    if (set->joints.empty()) registry.remove<JointComponent>(ea);
    return true;
}

bool PhysicsWorld::SetJointMotor(ce::engine::World& world, std::int64_t a, int id, JointMotorMode mode, float target, float force)
{
    if (!std::isfinite(target) || !std::isfinite(force) || force < 0.0f) return false;
    std::lock_guard lock(world.RegistryMutex());
    auto& registry = world.Registry();
    const auto ea = static_cast<entt::entity>(a);
    if (!registry.valid(ea)) return false;
    auto* set = registry.try_get<JointComponent>(ea);
    if (set == nullptr) return false;
    const auto it = std::find_if(set->joints.begin(), set->joints.end(), [&](const auto& spec) { return spec.id == id; });
    if (it == set->joints.end() || (it->kind != JointKind::Hinge && it->kind != JointKind::Slider)) return false;
    it->motor = mode;
    it->motorTarget = target;
    it->motorForce = force;
    if (const auto live = impl_->joints.find({ea, id}); live != impl_->joints.end()) impl_->ApplyMotor(live->second.GetPtr(), *it);
    return true;
}

bool PhysicsWorld::SetJointServo(ce::engine::World& world, std::int64_t a, int id, float goal, float speed, float force)
{
    if (!std::isfinite(goal) || !std::isfinite(speed) || !std::isfinite(force) || force < 0.0f) return false;
    std::lock_guard lock(world.RegistryMutex());
    auto& registry = world.Registry();
    const auto ea = static_cast<entt::entity>(a);
    if (!registry.valid(ea)) return false;
    auto* set = registry.try_get<JointComponent>(ea);
    if (set == nullptr) return false;
    const auto it = std::find_if(set->joints.begin(), set->joints.end(), [&](const auto& spec) { return spec.id == id; });
    if (it == set->joints.end() || (it->kind != JointKind::Hinge && it->kind != JointKind::Slider)) return false;
    if (speed <= 0.0f) { it->servoSpeed = 0.0f; it->motor = JointMotorMode::Off; return true; }
    // A servo that was not already running starts from where the joint is, so enabling it never snaps the mechanism.
    if (it->servoSpeed <= 0.0f) it->servoCommand = JointPosition(a, id);
    it->servoGoal = goal;
    it->servoSpeed = speed;
    it->motor = JointMotorMode::Position;
    it->motorForce = force;
    return true;
}

bool PhysicsWorld::JointAtGoal(ce::engine::World& world, std::int64_t a, int id, float tolerance) const
{
    std::lock_guard lock(world.RegistryMutex());
    auto& registry = world.Registry();
    const auto ea = static_cast<entt::entity>(a);
    if (!registry.valid(ea)) return false;
    const auto* set = registry.try_get<JointComponent>(ea);
    if (set == nullptr) return false;
    const auto it = std::find_if(set->joints.begin(), set->joints.end(), [&](const auto& spec) { return spec.id == id; });
    return it != set->joints.end() && it->servoSpeed > 0.0f && JointLive(a, id) && std::fabs(JointPosition(a, id) - it->servoGoal) <= tolerance;
}

float PhysicsWorld::JointPosition(std::int64_t a, int id) const
{
    const auto live = impl_->joints.find({static_cast<entt::entity>(a), id});
    if (live == impl_->joints.end()) return 0.0f;
    if (live->second->GetSubType() == JPH::EConstraintSubType::Hinge) return static_cast<JPH::HingeConstraint*>(live->second.GetPtr())->GetCurrentAngle();
    if (live->second->GetSubType() == JPH::EConstraintSubType::Slider) return static_cast<JPH::SliderConstraint*>(live->second.GetPtr())->GetCurrentPosition();
    return 0.0f;
}

bool PhysicsWorld::JointLive(std::int64_t a, int id) const
{
    return impl_->joints.contains({static_cast<entt::entity>(a), id});
}

PhysicsWorld::StaticCylinderHandle PhysicsWorld::AddStaticCylinder(ce::engine::Vec3 base, float radius, float height, std::uint32_t zone)
{
    if (!std::isfinite(base.x) || !std::isfinite(base.y) || !std::isfinite(base.z) || !(radius >= 0.06f) || !(height >= 0.2f)
        || radius > 100.0f || height > 1000.0f || zone >= Layers::maximumZones)
        return 0;
    const float half = height * 0.5f;
    // Jolt's cylinder rejects a radius larger than its half height (a stump wider than it is tall): widen it to be valid.
    const JPH::CylinderShapeSettings shapeSettings(half, std::min(radius, half));
    const auto shape = shapeSettings.Create();
    if (shape.HasError()) return 0;
    auto& bodies = impl_->physicsSystem.GetBodyInterface();
    JPH::BodyCreationSettings settings(shape.Get(), JPH::RVec3(base.x, base.y + half, base.z), JPH::Quat::sIdentity(),
                                       JPH::EMotionType::Static, Layers::For(zone, false));
    settings.mUserData = ~static_cast<JPH::uint64>(0);   // no entity
    const auto id = bodies.CreateAndAddBody(settings, JPH::EActivation::DontActivate);
    if (id.IsInvalid()) return 0;
    const auto handle = impl_->nextStaticCylinder++;
    impl_->staticCylinders.emplace(handle, id);
    return handle;
}

bool PhysicsWorld::RemoveStaticCylinder(StaticCylinderHandle handle)
{
    const auto found = impl_->staticCylinders.find(handle);
    if (found == impl_->staticCylinders.end()) return false;
    auto& bodies = impl_->physicsSystem.GetBodyInterface();
    bodies.RemoveBody(found->second);
    bodies.DestroyBody(found->second);
    impl_->staticCylinders.erase(found);
    return true;
}

std::size_t PhysicsWorld::StaticCylinderCount() const { return impl_->staticCylinders.size(); }

std::size_t PhysicsWorld::MaximumBodies() noexcept { return Impl::maximumBodies; }

} // namespace ce::physics
