#pragma once

#include <memory>
#include <vector>

#include "Render/Scene/Animation.h"
#include "Scene/Components.h"

namespace ce::character
{

// Generates the locomotion clips a possessed character needs (Idle, Walk,
// Run, Jump, Fall -- the exact names PossessedCharacter crossfades between)
// for a humanoid skeleton that ships without animation, such as the
// MakeHuman "Game_engine" rig used by the Editor characters.
//
// The clips are authored procedurally from joint names (pelvis, spine_*,
// clavicle_*, upperarm_*, lowerarm_*, thigh_*, calf_*, head, _l/_r suffixes)
// and the skeleton's own bind pose, so they work for any skeleton following
// that naming and need no per-asset data. Joint deltas are defined in the
// skeleton's source frame: +Z up, -Y forward, +X toward the character's left
// (the Blender convention the rig is authored in, which is the frame the
// joint chain is in once rootParentBindTransform is applied).
//
// Returns nullptr when the skeleton lacks the joints needed for locomotion,
// so callers can leave non-humanoid assets alone.
std::shared_ptr<std::vector<AnimationClip>> BuildHumanoidLocomotionClips(const scene::Skeleton& skeleton);

} // namespace ce::character
