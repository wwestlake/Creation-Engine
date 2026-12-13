#pragma once

#include <vector>

#include <juce_core/juce_core.h>
#include <juce_opengl/juce_opengl.h>

#include "Render/Scene/Animation.h"
#include "Scene/Components.h"

namespace ce::scene {

// Samples one channel's raw component values (3 for Translation/Scale, 4
// for Rotation) at `time`, using the same STEP/LINEAR/CubicSpline rules
// (and the same CubicSpline-tangent-skipping, NLERP-not-SLERP
// simplifications) SampleLocalTransforms below applies per-joint --
// factored out as its own function because AI6's clip slicing needs the
// exact same "value at an arbitrary time" logic to compute correct
// boundary values at a slice's start/end, not just SampleLocalTransforms'
// internal use. Returns an empty vector if the channel has no keyframes.
std::vector<float> SampleChannelValues(const AnimationChannel& channel, float time);

// Samples `clip` at `time` (seconds) and returns one LOCAL transform per
// joint in `skeleton`, in the same order as skeleton.joints. A joint/path
// the clip doesn't animate keeps that joint's own bind-pose value (see
// Skeleton::Joint::bindTranslation/bindRotation/bindScale), so a clip
// that only animates a subset of joints -- or only some of a joint's
// three channels -- still produces a complete, correct pose rather than
// snapping the rest to identity.
//
// Rotation is interpolated with NLERP (normalized lerp), not a true
// SLERP -- a common real-time-playback simplification, visually
// indistinguishable from SLERP for the rotation deltas one keyframe
// interval usually spans. CubicSpline channels are sampled by lerping
// between each key's VALUE sample only, ignoring the in/out tangents
// glTF also stores for them -- a real Hermite evaluation is a
// straightforward follow-up if a cubic-spline-authored clip ever visibly
// needs it; every clip tested so far (including the vendored SimpleSkin
// animation) uses linear interpolation.
std::vector<juce::Matrix3D<float>> SampleLocalTransforms(const AnimationClip& clip, float time,
                                                          const Skeleton& skeleton);

// Crossfade support: samples `clipA` at `timeA` and `clipB` at `timeB`
// independently (same rules as SampleLocalTransforms above, including the
// bind-pose fallback per joint/path), then blends the two poses per joint
// at `weight` (0 = clipA exactly, 1 = clipB exactly) -- BEFORE composing
// to a matrix, not after. Translation/scale blend with a plain lerp,
// rotation with the same NLERP used for in-clip keyframe interpolation;
// blending the already-composed 4x4 matrices instead would not produce a
// valid rotation in general, so this samples both clips down to raw TRS
// first. Used by ViewportComponent while an Animator's blendFromClip is
// set (AI7 animation-control crossfade); once a blend completes the
// caller collapses back to plain SampleLocalTransforms.
std::vector<juce::Matrix3D<float>> SampleBlendedLocalTransforms(const AnimationClip& clipA, float timeA,
                                                                 const AnimationClip& clipB, float timeB,
                                                                 float weight, const Skeleton& skeleton);

// Walks skeleton.joints' parent-index hierarchy (any array order, not
// just parent-before-child -- glTF doesn't guarantee that) composing the
// given LOCAL transforms (from SampleLocalTransforms above, or the bind
// pose directly) into WORLD transforms per joint, then right-multiplies
// each by its own inverseBindMatrix to produce the final mesh-space
// skinning matrix -- the actual "bone matrix palette" the skinning
// shader indexes into.
std::vector<juce::Matrix3D<float>> ComputeSkinningMatrices(const Skeleton& skeleton,
                                                            const std::vector<juce::Matrix3D<float>>& localTransforms);

} // namespace ce::scene
