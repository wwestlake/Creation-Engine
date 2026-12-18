#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include <Jolt/Jolt.h>
#include <Jolt/Physics/Body/BodyID.h>

namespace ce::physics
{

enum class MotionType : std::uint8_t { Static, Kinematic, Dynamic };
enum class ColliderShapeKind : std::uint8_t { Box, Sphere, Capsule };

// Pure configuration data -- a Pod sets this (and ColliderComponent) via
// Schematic nodes; PhysicsWorld's own reconciliation pass (Advance())
// notices an entity carrying both this and ColliderComponent with no live
// Jolt body yet and creates one, writing its handle back into jphBody.
// Replaces the old, dead ce::engine::RigidBody placeholder (never actually
// attached to any entity, see EngineCore/include/engine/gameplay_components.h) --
// that component and its naive gravity/bounce integration in
// FoundationGameplay::Step are removed, not left alongside this.
struct RigidBodyComponent
{
    MotionType motionType = MotionType::Dynamic;
    float mass = 1.0f;
    float friction = 0.5f;
    float restitution = 0.0f;
    float linearDamping = 0.05f;
    float angularDamping = 0.05f;

    // Invalid (default JPH::BodyID()) until PhysicsWorld's reconciliation
    // pass creates the real Jolt body for this entity.
    JPH::BodyID jphBody;
};

struct ColliderComponent
{
    ColliderShapeKind shape = ColliderShapeKind::Box;
    float halfExtentX = 0.5f;
    float halfExtentY = 0.5f;
    float halfExtentZ = 0.5f;
    float radius = 0.5f;
    float halfHeight = 0.5f;
    std::uint16_t collisionLayer = 0;
    // Possessable Designer Character plan, Phase 2: a sensor collider still
    // fires the existing on_collision* Pod hooks (PhysicsWorld's
    // ContactListener) but applies no physical collision response -- Jolt's
    // own BodyCreationSettings::mIsSensor, threaded straight through by
    // PhysicsWorld's reconciliation pass. "Hit the button, don't get
    // physically blocked by it."
    bool isSensor = false;
    // Solid for VR rays, with no trigger or grip action of its own.
    bool vrOccluder = false;
    // Physical material id (wood, metal, stone, glass, flesh, ...): what the surface is made of. Contacts report it to
    // FRust and pick the impact response (scene ImpactResponse entities). Empty is "default".
    std::string material;
};

// Possessable Designer Character plan, Phase 1: a marker so
// PhysicsWorld::AttachToWorld's on_destroy hook can also clean up a live
// JPH::CharacterVirtual (a separate map, keyed by entity, not stored on this
// component itself -- unlike RigidBodyComponent's jphBody, a
// CharacterVirtual is heavier-weight and owned entirely inside PhysicsWorld's
// own Impl). Emplaced by PhysicsWorld::CreateCharacter, never by a Pod
// directly.
struct CharacterControllerTag
{
};

// Runtime attachment (Order 005, Phase 1). The entity follows `parent` at a fixed offset in the parent's frame: every physics
// step writes the entity's Transform from the parent's pose, and a body the entity has is made kinematic so it carries its
// collision with it. Detaching restores the body's motion type. The parent is named by instance id so the relation persists
// and replicates like any other component; `parentEntity` is the resolved handle (entt::null until resolved).
struct AttachedComponent
{
    std::string parentInstanceId;
    float localX = 0.0f, localY = 0.0f, localZ = 0.0f;
    float localRotX = 0.0f, localRotY = 0.0f, localRotZ = 0.0f;
    // The body's motion type before it was attached (restored on detach).
    MotionType restoreMotion = MotionType::Dynamic;
    bool hadBody = false;
    // Equipment (docs/EQUIPMENT.md): this entity shows item `item` at body socket `socket` of the parent character, at
    // `item*` (the item's grip or stow offset, in the socket's frame; radians). The local offset above is the server's
    // estimate; a viewer places the entity from the character's posed joint instead.
    std::int64_t item = 0;
    std::string socket;
    float itemX = 0.0f, itemY = 0.0f, itemZ = 0.0f, itemRotX = 0.0f, itemRotY = 0.0f, itemRotZ = 0.0f;
};

// A physical constraint between this entity's body and another's (Order 005, Phase 1), made through Jolt. Pure data: the
// constraint itself lives in PhysicsWorld and is (re)created whenever both bodies exist, so joints persist and survive a region
// streaming out and back. Anchors and axes are in each body's own local frame, so they stay correct wherever the bodies are.
enum class JointKind : std::uint8_t { Fixed, Hinge, Slider, Distance, Point };
enum class JointMotorMode : std::uint8_t { Off, Velocity, Position };

struct JointSpec
{
    int id = 0;
    JointKind kind = JointKind::Hinge;
    std::string other;                   // instance id of the other entity
    float anchorAX = 0, anchorAY = 0, anchorAZ = 0; // local to this entity
    float anchorBX = 0, anchorBY = 0, anchorBZ = 0; // local to the other entity
    float axisX = 0, axisY = 1, axisZ = 0;          // hinge or slider axis, local to this entity
    // Hinge: radians. Slider: metres. Distance: metres from min to max. min > max means unlimited.
    float limitMin = 1.0f, limitMax = -1.0f;
    JointMotorMode motor = JointMotorMode::Off;
    float motorTarget = 0.0f;           // velocity (rad/s or m/s) or position (rad or m)
    float motorForce = 100.0f;          // the most torque (N m) or force (N) the motor applies
    // Servo (Order 005, Phase 7): a position motor whose command moves toward the goal at no more than servoSpeed (rad/s or m/s)
    // per second, so a mechanism swings or extends smoothly instead of snapping. servoSpeed 0 means no servo.
    float servoGoal = 0.0f;
    float servoSpeed = 0.0f;
    float servoCommand = 0.0f;
};

struct JointComponent
{
    std::vector<JointSpec> joints;
    int nextId = 1;
};

// A restored body receives these velocities when Jolt creates it.
struct RestoredBodyMotion
{
    float linearX = 0.0f, linearY = 0.0f, linearZ = 0.0f;
    float angularX = 0.0f, angularY = 0.0f, angularZ = 0.0f;
};

// Post-tick, double-buffered simulation result -- PhysicsWorld::Advance()
// writes here every fixed physics step; PhysicsWorld::InterpolateTransforms()
// reads an alpha-blend of previous/current into the entity's ordinary
// ce::engine::Transform for drawing (Core Architectural Invariant 2: fixed
// 60 Hz physics decoupled from the variable-rate render/UI timer). A Pod
// never reads or writes this directly.
struct PhysicsRenderState
{
    float previousX = 0.0f, previousY = 0.0f, previousZ = 0.0f;
    float previousRotX = 0.0f, previousRotY = 0.0f, previousRotZ = 0.0f;
    float currentX = 0.0f, currentY = 0.0f, currentZ = 0.0f;
    float currentRotX = 0.0f, currentRotY = 0.0f, currentRotZ = 0.0f;
};

} // namespace ce::physics
