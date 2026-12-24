#pragma once

#include "Water/Water.h"
#include <functional>
#include "PhysicsComponents.h"
#include "engine/math.h"

#include <entt/entt.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace ce::engine { class World; struct FrameShift; }

namespace ce::scene { struct GeneratedCollider; }

namespace ce::physics
{

struct RaycastHit
{
    bool hit = false;
    std::int64_t hitEntity = -1;
    float normalX = 0.0f, normalY = 0.0f, normalZ = 0.0f;
    float distance = 0.0f;
};

struct CollisionEvent
{
    enum class Kind { Begin, Persist, End };
    Kind kind = Kind::Begin;
    std::int64_t entityA = -1;
    std::int64_t entityB = -1;
};

// A new contact between two bodies (the first touch of a pair), with what the hook needs to respond to it: where, the
// surface normal (pointing from B towards A, i.e. out of B), how fast they met along that normal, and the impulse that
// stopped them (approach speed times the pair's reduced mass; static bodies count as infinitely heavy).
struct ImpactEvent
{
    std::int64_t entityA = -1;
    std::int64_t entityB = -1;
    float pointX = 0.0f, pointY = 0.0f, pointZ = 0.0f;
    float normalX = 0.0f, normalY = 1.0f, normalZ = 0.0f;
    float speed = 0.0f;
    float impulse = 0.0f;
};

// Runtime facts read after CharacterVirtual has resolved its movement. They
// deliberately describe what Jolt produced, not the player input that asked
// for it, so animation and Pods can make the same grounded/airborne decision.
struct CharacterMotionState
{
    float velocityX = 0.0f;
    float velocityY = 0.0f;
    float velocityZ = 0.0f;
    bool grounded = false;
};

// Owns the entire Jolt simulation: allocators/job system, the broadphase/
// object-layer boilerplate Jolt requires even for the simplest world, and
// the PhysicsSystem itself. Constructed once, alongside ce::engine::World,
// and lives for the app's whole session -- NEVER owned by a dockable panel
// (Core Architectural Invariant 4: Docking/UI Lifecycle Isolation).
//
// No FRust/node awareness at this layer at all -- entities cross this API
// as plain entt::entity or std::int64_t (matching EngineFrustHost's own
// entity-id convention), never a FRust/PluginRuntime type. See the Jolt
// vendoring plan (Decisions 2-6) for the full rationale.
struct RestoredBodyMotion;

class PhysicsWorld
{
public:
    PhysicsWorld();
    ~PhysicsWorld();

    PhysicsWorld(const PhysicsWorld&) = delete;
    PhysicsWorld& operator=(const PhysicsWorld&) = delete;

    // Wires the entt::registry::on_destroy<RigidBodyComponent> safety hook
    // (Decision 6) -- call once, right after constructing both World and
    // PhysicsWorld. Safe to call only once; asserts otherwise.
    void AttachToWorld(ce::engine::World& world);
    // Mirrors replicated transforms into collision queries without stepping physics.
    void SyncRaycastBodies(ce::engine::World& world);
    void ResetTimeline();
    bool SetPosition(ce::engine::World& world, std::int64_t entity, float x, float y, float z);
    // Cooking a collision mesh (a Jolt triangle mesh or convex hull) is the expensive part of installing generated collision.
    // CookGeneratedCollision is pure and thread-safe, so a worker can cook while the simulation runs; the result is installed
    // later on the simulation thread. Returns null if the geometry cannot be cooked.
    struct CookedCollision;
    using CookedCollisionPtr = std::shared_ptr<const CookedCollision>;
    [[nodiscard]] static CookedCollisionPtr CookGeneratedCollision(const scene::GeneratedCollider& collision);

    // Installs generated collision on an entity. `cooked` must come from CookGeneratedCollision for the same collider; when it
    // is null the collider is cooked here.
    bool ReplaceGeneratedCollision(ce::engine::World& world, std::int64_t entity,
                                   const scene::GeneratedCollider* collision, CookedCollisionPtr cooked = {});

    // Disconnects registry callbacks and removes the registry context entry
    // before this PhysicsWorld is destroyed or moved to another World.
    void DetachFromWorld();

    // Accumulator-driven fixed step (Core Architectural Invariant 2): call
    // once per UI-timer callback with the REAL elapsed seconds since the
    // last call -- never a hardcoded literal. Internally: runs the body-
    // creation reconciliation pass (Decision 3), pushes kinematic Transform
    // changes into Jolt, steps the fixed 1/60s rate zero or more times
    // (carrying remainder forward), and pulls dynamic results into each
    // entity's PhysicsRenderState double buffer. Returns the leftover
    // accumulator fraction (0..1), the render pass's alpha-interpolation
    // factor between the previous and current physics buffer.
    // Where the water bodies come from (the scene's WaterBody entities); none set = no water. Called once per fixed step.
    using WaterSource = std::function<std::vector<water::Body>(const entt::registry&)>;
    void SetWaterSource(WaterSource source) { waterSource_ = std::move(source); }
    // Dynamic bodies the water held up or slowed in the last fixed step (docs/WATER.md).
    [[nodiscard]] int WaterBodiesLastStep() const noexcept { return waterBodies_; }
    float Advance(ce::engine::World& world, float realElapsedSeconds);

    // Simulation zones (engine/large_world.h). Every body, character and query belongs to the zone of its entity's
    // engine::ZoneMember, and zones never interact. A zone's gravity strength is configured here (default 9.81 m/s^2 down
    // in the zone's local frame, whose +Y points away from the ground).
    // Caller must hold world.RegistryMutex() (the zone manager's created hook does).
    void SetZoneGravity(ce::engine::World& world, std::uint32_t zone, float metersPerSecondSquared);
    [[nodiscard]] float ZoneGravity(std::uint32_t zone) const;
    // Which way is up at a point of a zone, in the zone's local frame: on a spatial body, away from its centre at that point,
    // so gravity is radial for every character and dynamic body, not one direction for the whole zone (a zone on a small body
    // spans a large arc of it). Returns false where up is the zone's +Y. Called on the simulation thread; must not take the
    // registry lock. Unset: +Y everywhere.
    using UpField = std::function<bool(std::uint32_t zone, ce::engine::Vec3 local, ce::engine::Vec3& up)>;
    void SetUpField(UpField field);
    // Up (unit, zone-local) at a point, and the gravity there: -up times the zone's gravity strength.
    [[nodiscard]] ce::engine::Vec3 UpAt(std::uint32_t zone, ce::engine::Vec3 local) const;
    // Applies a frame change to everything in a zone in one step: transforms, interpolation buffers, bodies (with
    // velocities) and characters. Absolute positions do not change; only the zone's local coordinates do.
    // Moves an entity's body into another zone: layer, gravity and position (its Transform is already in the new frame).
    // Returns false for entities that cannot change zone (characters), which then stay where they are.
    bool MoveEntityToZone(ce::engine::World& world, entt::entity entity, std::uint32_t from, std::uint32_t to, const ce::engine::FrameShift& shift);
    // Re-expresses one entity's transform, body, character and render state in a shifted frame. The registry lock must be held.
    void ShiftEntityFrame(entt::registry& registry, entt::entity entity, const ce::engine::FrameShift& shift);
    void ApplyZoneShift(ce::engine::World& world, std::uint32_t zone, const ce::engine::FrameShift& shift);

    // Writes every entity's Transform as an alpha-interpolated blend of its
    // PhysicsRenderState previous/current buffer (Decision 4) -- call once
    // per render frame, after Advance(), passing the alpha it returned.
    // Caller already holds World::RegistryMutex() for its own draw pass;
    // this does not lock it itself.
    void InterpolateTransforms(ce::engine::World& world, float alpha) const;

    // Drains this tick's queued collision begin/persist/end events
    // (Decision 5 / OnCollisionEvent) -- called once per frame by
    // EngineFrustHost::tick(), same cadence as its existing fired-input-
    // combo drain.
    std::vector<CollisionEvent> DrainCollisionEvents();
    // The new contacts since the last drain (rigid bodies only; a character controller's touches carry no impact data).
    std::vector<ImpactEvent> DrainImpactEvents();

    // A single, cached raycast query -- RaycastQuery's multiple Schematic
    // output pins (hit/entity/normal/distance) all read this same cached
    // result via separate getter calls, since one FFI call can only ever
    // return one scalar (Decision 5's note on the single-scalar-return
    // constraint).
    RaycastHit CastRay(float originX, float originY, float originZ,
                       float dirX, float dirY, float dirZ, float maxDistance,
                       ce::engine::World* world = nullptr, std::int64_t exclude = -1, std::uint32_t zone = 0);
    std::int64_t FindInInteractionSphere(ce::engine::World&,ce::engine::Vec3 center,float radius,
                                         std::int64_t exclude,bool dynamicOnly) const;
    bool TeleportWithClearance(ce::engine::World&,std::int64_t entity,ce::engine::Vec3 feet);

    // Each takes World& (not stored) purely to validate the entity id and
    // look up its RigidBodyComponent -- a no-op if the entity has no body
    // yet (matches the reconciliation pass in Advance() being the only
    // place a body actually comes into existence).
    void ApplyForce(ce::engine::World& world, std::int64_t entity, float x, float y, float z);
    void ApplyImpulse(ce::engine::World& world, std::int64_t entity, float x, float y, float z);
    void SetLinearVelocity(ce::engine::World& world, std::int64_t entity, float x, float y, float z);
    void GetLinearVelocity(ce::engine::World& world, std::int64_t entity, float& outX, float& outY, float& outZ) const;
    void SetAngularVelocity(ce::engine::World& world, std::int64_t entity, float x, float y, float z);
    // The body's orientation as x, y, z, w; false when the entity has no live body.
    bool GetBodyRotation(ce::engine::World& world, std::int64_t entity, float outXyzw[4]) const;
    // Steers a dynamic body toward a world pose by setting its linear and angular velocity (a held object following a hand).
    // The speed limits scale down with the body's mass (a heavy object follows slower), and the body stays a normal dynamic
    // body, so geometry still stops it. Returns false when the entity has no live body.
    bool DriveBodyToPose(ce::engine::World& world, std::int64_t entity, ce::engine::Vec3 position, const float targetXyzw[4]);

    RestoredBodyMotion CaptureBodyMotion(ce::engine::World& world, std::int64_t entity) const;

    // How attachments and joints name entities so they persist and stream: by the instance id the scene layer gives them. The
    // physics layer knows no scene types, so the host (RuntimeWorldRunner, or a test) supplies the two lookups. Without them
    // attachments and joints cannot be created.
    struct EntityIdentity
    {
        std::function<std::string(entt::registry&, entt::entity)> idOf;                                    // "" when it has none
        std::function<void(entt::registry&, std::unordered_map<std::string, entt::entity>&)> index;       // every id -> entity
    };
    void SetEntityIdentity(EntityIdentity identity);

    // Overlap queries (Order 005, Phase 1). Every body whose shape overlaps the query shape, as entity handles (no duplicates,
    // at most `limit`). Positions are in the zone's local frame. `yaw` turns a box or capsule about +Y. Sensors (trigger
    // volumes) are included only when `includeSensors` is set, so a query for solid objects does not report them.
    enum class QueryShape : std::uint8_t { Sphere, Box, Capsule };
    [[nodiscard]] std::vector<std::int64_t> Overlap(ce::engine::World& world, QueryShape shape, ce::engine::Vec3 center, float a, float b,
                                                    float c, float yaw, std::uint32_t zone, bool includeSensors, std::size_t limit) const;
    // What is inside a volume: every other body overlapping `entity`'s own collider at its current pose. Typically `entity`
    // is a sensor collider (a trigger or container volume).
    [[nodiscard]] std::vector<std::int64_t> Contents(ce::engine::World& world, std::int64_t entity, bool includeSensors, std::size_t limit) const;
    // True when `inner`'s centre lies inside `container`'s collider shape.
    [[nodiscard]] bool Contains(ce::engine::World& world, std::int64_t container, std::int64_t inner) const;

    // Attachments. The child follows the parent at a local offset until detached; a body the child has becomes kinematic.
    bool Attach(ce::engine::World& world, std::int64_t child, std::int64_t parent, ce::engine::Vec3 localPosition, ce::engine::Vec3 localEuler);
    // Detaches, leaving the child where it is and giving its body back its own motion type.
    bool Detach(ce::engine::World& world, std::int64_t child);

    // Joints (Jolt constraints). Anchor and axis are given in world space at the time of the call and stored in each body's own
    // frame. Returns the joint's id on `a` (> 0), or -1 when an entity has no collider or the joint is invalid. Limits: hinge in
    // radians, slider and distance in metres; limitMin > limitMax means unlimited.
    std::int64_t CreateJoint(ce::engine::World& world, std::int64_t a, std::int64_t b, JointKind kind, ce::engine::Vec3 anchor,
                             ce::engine::Vec3 axis, float limitMin, float limitMax);
    bool DestroyJoint(ce::engine::World& world, std::int64_t a, int id);
    bool SetJointMotor(ce::engine::World& world, std::int64_t a, int id, JointMotorMode mode, float target, float force);
    // A rate-limited position motor on a hinge or slider: the command travels toward `goal` at `speed` per second (limited by the
    // joint's own limits and `force`). speed <= 0 turns the servo off. The state is part of the joint and persists with it.
    bool SetJointServo(ce::engine::World& world, std::int64_t a, int id, float goal, float speed, float force);
    // True when the joint is within `tolerance` of its servo goal.
    [[nodiscard]] bool JointAtGoal(ce::engine::World& world, std::int64_t a, int id, float tolerance) const;
    // The joint's current hinge angle (rad) or slider position (m), or 0 when it has none or is not live yet.
    [[nodiscard]] float JointPosition(std::int64_t a, int id) const;
    [[nodiscard]] bool JointLive(std::int64_t a, int id) const;

    // Possessable Designer Character plan, Phase 1: JPH::CharacterVirtual --
    // a manually-driven kinematic controller, deliberately separate from
    // RigidBodyComponent/ColliderComponent above. Not tracked by
    // PhysicsSystem itself (Jolt's own design), so UpdateCharacter() must be
    // called once per tick for every live character, same discipline as
    // Advance() for rigid bodies but a fully separate code path -- replaces
    // FreeCamera's fake-gravity/hardcoded-box firstPersonMode_ placeholder.
    bool CreateCharacter(ce::engine::World& world, std::int64_t entity,
                        float capsuleRadius, float capsuleHalfHeight,
                        float maxSlopeAngleDegrees = 50.0f);
    void DestroyCharacter(std::int64_t entity);
    // desiredHorizontalX/Z: world-space horizontal move intent, already
    // scaled to the desired speed. jumpSpeed: positive to jump THIS call if
    // currently grounded, 0 otherwise. Writes the entity's Transform.position
    // (not rotation -- facing direction is the possessing Pod/camera's own
    // concern, not this controller's).
    void UpdateCharacter(ce::engine::World& world, std::int64_t entity,
                        float desiredHorizontalX, float desiredHorizontalZ,
                        float jumpSpeed, float dt);
    bool IsCharacterGrounded(std::int64_t entity) const;
    [[nodiscard]] CharacterMotionState GetCharacterMotionState(std::int64_t entity) const;

    // Static upright cylinders that are not entities: the trunks of vegetation copies (docs/VEGETATION.md). A handle names one
    // (0 = refused: not finite, or the world has no room); the caller keeps its pool bounded. They block characters and rays
    // and appear in no entity query or event. `base` is the centre of the bottom face.
    using StaticCylinderHandle = std::uint64_t;
    StaticCylinderHandle AddStaticCylinder(ce::engine::Vec3 base, float radius, float height, std::uint32_t zone = 0);
    bool RemoveStaticCylinder(StaticCylinderHandle handle);
    [[nodiscard]] std::size_t StaticCylinderCount() const;
    // Bodies the simulation can hold at all (entities, characters and these cylinders together).
    [[nodiscard]] static std::size_t MaximumBodies() noexcept;

private:
    void ReconcileRigidBodies(entt::registry& registry);
    struct Impl;
    int waterBodies_ = 0;
    WaterSource waterSource_;
    std::unique_ptr<Impl> impl_;
    ce::engine::World* attachedWorld_ = nullptr;
    entt::scoped_connection rigidBodyDestroyConnection_;
    entt::scoped_connection characterDestroyConnection_;
};

} // namespace ce::physics
