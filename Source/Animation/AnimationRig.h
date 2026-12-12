#pragma once

#include <deque>
#include <optional>
#include <string>
#include <vector>

#include <entt/entt.hpp>
#include <juce_core/juce_core.h>
#include <juce_opengl/juce_opengl.h>

#include "Animation/ProceduralLocomotion.h"
#include "Scene/Components.h"

// Animation rig evaluation (docs/ANIMATION_RIG.md): the base clip with its crossfade (scene::Animator), then the rig's
// layers (clip or 1D blend tree, bone mask, override or additive, fading weight), animation events, IK chains and
// look-at, and hit boxes. One function per drawn skinned entity, under the registry lock.
namespace ce::scene
{
struct AnimationRigState
{
    struct LayerState
    {
        float time = 0.0f;          // seconds into the clip (single clip layers)
        float phase = 0.0f;         // 0..1 through the cycle (blend tree layers)
        float weight = -1.0f;       // current weight; below 0 until the first evaluation takes the authored one
        float target = 0.0f;
        float rate = 0.0f;          // weight per second while fading; 0 = at target
        std::vector<float> sampleWeights;
        bool finished = false;
    };
    struct IkState
    {
        float weight = -1.0f, target = 0.0f, rate = 0.0f;
        std::optional<engine::Vec3> targetOverride;   // world position set from FRust
        engine::Vec3 targetWorld{}, tipWorld{};
        float error = -1.0f;                           // metres from the tip to the target after solving; -1 = not solved
        juce::String problem;
        std::vector<animation::Vec3> lookAxis;         // look-at: each chain joint's forward in its own frame
    };
    struct HitBoxState
    {
        engine::Vec3 a{}, b{};
        float radius = 0.0f;
        bool valid = false;
    };
    struct FiredEvent
    {
        std::string name, clip;
        std::int64_t sequence = 0;
    };

    bool started = false;
    juce::String signature;                // the authored text the parsed indices below were made from
    std::vector<LayerState> layers;
    std::vector<IkState> iks;
    std::vector<HitBoxState> hitBoxes;
    std::deque<FiredEvent> pending;        // taken by engine_anim_event_next
    std::deque<FiredEvent> recent;         // the last few, for inspection
    std::int64_t eventsFired = 0;
    std::int64_t hitQueries = 0;
    juce::String lastHit;
    float baseTime = 0.0f;
    int baseClip = -1;
    std::vector<juce::String> problems;    // unknown clips or joints, reported by inspection

    // Parsed from the authored strings.
    struct ParsedLayer
    {
        int clip = -1;
        std::vector<std::pair<int, float>> samples;   // blend tree: clip index, parameter value
        std::vector<float> mask;                      // per joint 0..1
    };
    std::vector<ParsedLayer> parsed;
    struct ParsedIk
    {
        std::vector<int> chain;   // root .. tip
    };
    std::vector<ParsedIk> parsedIks;
    std::vector<std::pair<int, int>> parsedHitBoxes;
};
} // namespace ce::scene

namespace ce::animation
{
struct JointPose
{
    Vec3 t{};
    Quaternion r{};
    Vec3 s{ 1.0f, 1.0f, 1.0f };
};
using Pose = std::vector<JointPose>;

[[nodiscard]] Pose BindPose(const scene::Skeleton& skeleton);
void SampleClipPose(const AnimationClip& clip, float time, const scene::Skeleton& skeleton, Pose& pose);
// Per joint: pose = lerp(pose, other, weight * mask[joint]) (mask empty = 1).
void BlendPoses(Pose& pose, const Pose& other, float weight, const std::vector<float>& mask);
// Per joint: adds (sample relative to reference) on top of pose, scaled by weight * mask[joint].
void AddPose(Pose& pose, const Pose& sample, const Pose& reference, float weight, const std::vector<float>& mask);
// Model-space (skeleton space) transform of every joint, including the armature's own root transform.
[[nodiscard]] std::vector<juce::Matrix3D<float>> JointModelMatrices(const scene::Skeleton& skeleton, const Pose& pose);
[[nodiscard]] std::vector<juce::Matrix3D<float>> LocalMatrices(const Pose& pose);
[[nodiscard]] int FindJoint(const scene::Skeleton& skeleton, const juce::String& name);
// 1 for each named joint and its descendants. Unknown names are returned in `unknown`.
[[nodiscard]] std::vector<float> MaskFromRoots(const scene::Skeleton& skeleton, const juce::String& roots, juce::StringArray& unknown);

// Moves a chain (root .. tip joint indices) so the tip reaches `target` (skeleton space). Two bones solve exactly with
// the bend toward `pole`; longer chains use FABRIK. Rotations only: bones keep their length.
void SolveChain(const scene::Skeleton& skeleton, Pose& pose, const std::vector<int>& chain, Vec3 target, Vec3 pole, int iterations);
// Turns root .. tip so the tip's forward axis (`axes`, one per chain joint in its own frame) points at `target`, shared
// along the chain, at most `maxRadians` from where the animation pointed it.
void SolveLookAt(const scene::Skeleton& skeleton, Pose& pose, const std::vector<int>& chain, const std::vector<Vec3>& axes,
                 Vec3 target, float maxRadians);

// The whole per-frame evaluation of one skinned entity; returns the local transforms for ComputeSkinningMatrices.
// `model` is the entity's drawn model matrix (world * imported model basis), `entityWorld` its world matrix.
[[nodiscard]] std::vector<juce::Matrix3D<float>> EvaluateEntityAnimation(entt::registry& registry, entt::entity entity,
                                                                        const scene::Skeleton& skeleton, scene::Animator* animator,
                                                                        scene::AnimationRig* rig, float deltaSeconds,
                                                                        const juce::Matrix3D<float>& model,
                                                                        const juce::Matrix3D<float>& entityWorld);

// The entity itself when it carries an Animator, else its first descendant that does (a placed object's mesh part).
[[nodiscard]] entt::entity AnimatedEntity(const entt::registry& registry, entt::entity entity);

// FRust and inspection access, under the registry lock.
bool SetLayerWeight(scene::AnimationRig& rig, const juce::String& layer, float weight, float seconds);
bool SetLayerParameter(scene::AnimationRig& rig, const juce::String& layer, float value);
[[nodiscard]] float LayerWeight(const scene::AnimationRig& rig, const juce::String& layer);
bool SetIkWeight(scene::AnimationRig& rig, const juce::String& ik, float weight, float seconds);
bool SetIkTarget(scene::AnimationRig& rig, const juce::String& ik, std::optional<engine::Vec3> world);
[[nodiscard]] std::string TakeEvent(scene::AnimationRig& rig);
// Removes the pending events with this name and returns how many there were (a state machine's "did it happen?").
int TakeEvents(scene::AnimationRig& rig, const std::string& name);
// The nearest hit box any rig in the registry has along the ray, as "entityName:hitBox", or empty.
[[nodiscard]] std::string HitRay(entt::registry& registry, engine::Vec3 origin, engine::Vec3 direction, float maxDistance);
[[nodiscard]] juce::var Describe(const entt::registry& registry);
} // namespace ce::animation
