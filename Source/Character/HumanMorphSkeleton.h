#pragma once

#include "Character/HumanMorph.h"
#include "Scene/Components.h"

#include <juce_opengl/juce_opengl.h>

// Adaptive skeleton for the built-in human morphs (docs/PLAYER_BODY.md §4).
// The shaders reshape the mesh in bind space; the same shape function, run on
// the CPU at each joint, moves the joints with it. Joint rotations stay as
// authored. Every consumer of the skeleton (animation sampling, IK chain
// lengths, look-at, hit boxes, the eye point and anything anchored to a joint)
// then works on the customized proportions instead of the original anatomy.
namespace ce::character
{
// The imported, unmorphed skeleton of one body part, kept so a new or cleared
// morph always starts from the original anatomy.
struct HumanMorphRestSkeleton
{
    scene::Skeleton original;
};

// CPU twin of MorphHumanVertex (Shaders/library/human_morph.glsl), mesh bind space in and out.
[[nodiscard]] juce::Vector3D<float> MorphHumanPoint(const HumanMorph& morph, juce::Vector3D<float> p);

// `adapted` = `original` with every joint moved to MorphHumanPoint of its bind position. The hair crop is ignored
// (all parts of one body share one skeleton). Bind skinning matrices are unchanged, so the bind pose draws exactly
// the morphed mesh; animation translations are offset by the change in rest length (Joint::animatedTranslationOffset).
// Returns how many joints moved by more than a tenth of a millimetre.
int AdaptSkeletonToHumanMorph(const scene::Skeleton& original, const HumanMorph& morph, scene::Skeleton& adapted);

// The same adaptation for any body shape: meshDelta[j] is how far joint j's bind position moves in mesh bind space (one
// entry per joint of `original`). Returns how many joints moved by more than a tenth of a millimetre; 0 and `adapted` =
// `original` when the sizes disagree.
int AdaptSkeletonToMeshDeltas(const scene::Skeleton& original, const std::vector<juce::Vector3D<float>>& meshDelta, scene::Skeleton& adapted);
} // namespace ce::character
