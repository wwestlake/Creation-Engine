#pragma once

#include <cstdint>

namespace ce::engine { class World; }
namespace ce::physics { class PhysicsWorld; }

namespace ce::character
{
// Locomotion tuning shared by every way a character is driven (Play in Editor through PossessedCharacter, and the standalone
// client through gameplay::WorldSession), so both behave identically.
inline constexpr float kWalkSpeed = 2.0f;  // m/s
inline constexpr float kRunSpeed = 5.5f;   // m/s
inline constexpr float kJumpSpeed = 4.5f;  // m/s, initial upward velocity

// Presentation half of a character step, run after PhysicsWorld::UpdateCharacter by whoever drives the character: turns the
// character toward its movement heading (physics owns position only) and crossfades its Animators to the clip that matches
// the resolved Jolt motion state. `desiredVelocityX/Z` is the horizontal velocity that was requested this step.
void PresentCharacter(engine::World& world, physics::PhysicsWorld& physics, std::int64_t entity, float desiredVelocityX,
                      float desiredVelocityZ, float dt);
} // namespace ce::character
