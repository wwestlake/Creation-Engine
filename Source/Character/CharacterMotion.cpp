#include "Character/CharacterMotion.h"

#include "Physics/PhysicsWorld.h"
#include "Scene/AnimatorControl.h"
#include "Scene/Components.h"
#include "engine/world.h"

#include <entt/entt.hpp>

#include <algorithm>
#include <cmath>
#include <mutex>
#include <string>
#include <vector>

namespace ce::character
{
namespace
{
const AnimationClip* FindClip(const scene::Animator& animator, const char* name)
{
    if (animator.clips == nullptr) return nullptr;
    for (const auto& clip : *animator.clips)
        if (clip.name == name) return &clip;
    return nullptr;
}

const AnimationClip* ActiveClip(const scene::Animator& animator)
{
    if (animator.clips == nullptr || animator.activeClip < 0 || static_cast<std::size_t>(animator.activeClip) >= animator.clips->size())
        return nullptr;
    return &(*animator.clips)[static_cast<std::size_t>(animator.activeClip)];
}

// Horizontal metres per second the clip's root travels (from its retargeted root motion), or 0 when it has none.
float TravelSpeed(const AnimationClip& clip)
{
    if (!clip.rootMotion || clip.rootMotion->times.size() < 2 || clip.rootMotion->values.size() < 6) return 0.0f;
    const auto& root = *clip.rootMotion;
    const std::size_t last = root.times.size() - 1;
    const float dx = root.values[last * 3] - root.values[0];
    const float dz = root.values[last * 3 + 2] - root.values[2];
    const float seconds = root.times[last] - root.times[0];
    return seconds > 0.0f ? std::sqrt(dx * dx + dz * dz) / seconds : 0.0f;
}
} // namespace

void PresentCharacter(engine::World& world, physics::PhysicsWorld& physics, std::int64_t entity, float desiredVelocityX,
                      float desiredVelocityZ, float dt)
{
    // Face the direction of travel. Physics owns position only; the character's
    // yaw is turned toward the movement heading at a bounded rate so third-person
    // play shows the character walking away from the camera, not sliding sideways.
    if (desiredVelocityX * desiredVelocityX + desiredVelocityZ * desiredVelocityZ > 0.0f)
    {
        const float heading = std::atan2(desiredVelocityX, -desiredVelocityZ); // yaw whose forward is (sin, -cos)
        std::lock_guard<std::mutex> lock(world.RegistryMutex());
        auto& registry = world.Registry();
        const auto handle = static_cast<entt::entity>(entity);
        if (registry.valid(handle))
            if (auto* transform = registry.try_get<scene::Transform>(handle))
            {
                constexpr float kPi = 3.14159265358979f;
                const float target = -heading; // Transform yaw is the negative of the heading (see ToModelMatrix)
                float difference = std::fmod(target - transform->eulerRotationRadians.y + kPi, 2.0f * kPi);
                if (difference < 0.0f) difference += 2.0f * kPi;
                difference -= kPi;
                const float maxStep = 12.0f * dt;
                transform->eulerRotationRadians.y += std::fmax(-maxStep, std::fmin(maxStep, difference));
            }
    }

    // Animation follows the resolved Jolt state rather than desired input. This distinguishes jump/fall/land from a
    // player merely holding W.
    const auto motion = physics.GetCharacterMotionState(entity);
    const float horizontalSpeed = std::sqrt(motion.velocityX * motion.velocityX + motion.velocityZ * motion.velocityZ);

    std::lock_guard<std::mutex> lock(world.RegistryMutex());
    auto& registry = world.Registry();
    const auto entityHandle = static_cast<entt::entity>(entity);
    if (!registry.valid(entityHandle)) return;

    // A character is a root entity (the physics/possession subject) whose skinned mesh parts are its children, and each part
    // carries its own Animator over the shared skeleton. Drive the root's own Animator if it has one and every child part's,
    // so all parts stay in the same clip.
    std::vector<scene::Animator*> animators;
    if (auto* animator = registry.try_get<scene::Animator>(entityHandle)) animators.push_back(animator);
    for (const auto child : registry.view<scene::Animator, scene::Parent>())
        if (registry.get<scene::Parent>(child).value == entityHandle) animators.push_back(&registry.get<scene::Animator>(child));
    if (animators.empty()) return;

    const auto* reference = animators.front();
    const auto hasClip = [reference](const char* name) { return FindClip(*reference, name) != nullptr; };
    const auto* active = ActiveClip(*reference);
    const juce::String activeName = active != nullptr ? active->name : juce::String();
    const bool activeFinished = !reference->playing && active != nullptr && reference->time >= active->duration;
    const bool wasAirborne = activeName == "Jump" || activeName == "Fall";

    // Pick the clip, whether it loops, and how fast it plays.
    const char* clip = "Idle";
    bool loop = true;
    int blendMillis = 200;
    if (!motion.grounded)
    {
        if (activeName == "Jump" && !activeFinished) { clip = "Jump"; loop = false; blendMillis = 100; }
        else if (activeName != "Fall" && activeName != "Jump" && motion.velocityY > 0.25f && hasClip("Jump"))
        { clip = "Jump"; loop = false; blendMillis = 100; } // took off: play the take-off once
        else { clip = "Fall"; blendMillis = 150; }           // then hold the airborne loop
    }
    else if (wasAirborne && hasClip("Land"))
    { clip = "Land"; loop = false; blendMillis = 100; }    // ground contact
    else if (activeName == "Land" && !activeFinished && horizontalSpeed <= 0.10f)
    { clip = "Land"; loop = false; }                       // let the landing finish while standing
    else if (horizontalSpeed > 3.5f) clip = "Run";
    else if (horizontalSpeed > 0.10f) clip = "Walk";

    // Foot-planting: run the clip at the speed the controller is actually moving relative to the speed the clip travels.
    float rate = 1.0f;
    if (motion.grounded && (clip == std::string("Walk") || clip == std::string("Run")))
        if (const auto* travelling = FindClip(*reference, clip))
            if (const float travel = TravelSpeed(*travelling); travel > 0.2f)
                rate = std::clamp(horizontalSpeed / travel, 0.5f, 1.8f);

    for (auto* animator : animators)
    {
        // Only start a crossfade when the clip changes: CrossfadeAnimatorTo restarts a blend that is still in progress, so
        // asking for the clip that is already playing every tick would keep resetting it to its first frame.
        const auto* current = ActiveClip(*animator);
        if (current == nullptr || current->name != clip)
        {
            scene::CrossfadeAnimatorTo(*animator, clip, blendMillis);
            animator->playing = true; // a finished one-shot stops its animator; a new clip must run again
        }
        animator->loop = loop;
        animator->playbackSpeed = rate;
    }
}
} // namespace ce::character
