#pragma once

#include <memory>
#include <utility>
#include <vector>

#include <juce_core/juce_core.h>

#include "Render/Scene/Animation.h"
#include "Scene/Components.h"

// Skeletal animation retargeting, done once when an animation library is bound to a character skeleton (never per frame).
//
// A library is a skeleton plus clips authored for it. Retargeting produces clips for a different humanoid skeleton:
//  - joints are paired through a configurable bone map (nothing here knows any particular rig's names),
//  - each rig is first brought into a common orientation using landmarks found in its own bind pose, so differences in
//    source up/forward axes, units and handedness-preserving conventions do not matter,
//  - rotations are transferred as model-space deltas from each rig's bind pose, with a per-bone correction when the two rest
//    poses point a bone in different directions (A-pose vs T-pose),
//  - the hips translation is scaled by the ratio of the two rigs' hip heights (proportions),
//  - the root joint's translation is taken out of the playback pose and kept as `AnimationClip::rootMotion` (model-space
//    metres, relative to the first frame) so the character controller stays authoritative over movement.
namespace ce::animation
{
struct RetargetConfig
{
    struct ClipMapping
    {
        juce::String source; // clip name in the library
        juce::String target; // clip name on the character (Idle, Walk, Run, ...)
    };

    // Explicit source joint -> target joint pairs. Joints not listed are paired by case-insensitive identical name when
    // matchByName is set.
    std::vector<std::pair<juce::String, juce::String>> boneMap;
    bool matchByName = true;

    // Landmarks, named as joints of the TARGET skeleton (looked up in the source through the bone map).
    juce::String hips = "pelvis";
    juce::String head = "head";
    juce::String leftShoulder = "clavicle_l";
    juce::String rightShoulder = "clavicle_r";
    juce::String foot = "foot_l";
    juce::String root = "root";

    bool inPlace = true;    // root translation leaves the playback pose and is kept in clip.rootMotion
    float sampleRate = 30.0f;
    std::vector<ClipMapping> clips; // empty: every library clip, under its own name

    static bool FromJson(const juce::String& text, RetargetConfig& config, juce::String& error);
};

struct Rig
{
    const scene::Skeleton* skeleton = nullptr;
    juce::Matrix3D<float> modelSpaceBasis; // applied after skeletal deformation, as the importer reports it
};

std::shared_ptr<std::vector<AnimationClip>> RetargetClips(const Rig& source, const std::vector<AnimationClip>& sourceClips,
                                                          const Rig& target, const RetargetConfig& config,
                                                          juce::String& error);
} // namespace ce::animation
