#pragma once

#include <memory>
#include <vector>

#include <juce_core/juce_core.h>

#include "Render/Scene/Animation.h"
#include "Scene/AssetCatalog.h"
#include "Scene/Components.h"

namespace ce::character
{
// The locomotion clips (Idle, Walk, Run, Jump, Fall, ...) a character skeleton plays, resolved once per character asset and
// shared by every instance:
//   1. the clips the character asset itself ships, if any;
//   2. otherwise the animation library, retargeted onto this skeleton (Animation/AnimationRetarget, configured by the
//      library's own retarget sidecar);
//   3. otherwise generated procedural clips (Character/HumanoidLocomotionClips), only as a last resort.
// `cacheKey` identifies the character asset (and mesh node) the skeleton came from. Used by the editor and the
// standalone client alike, so both play the same animation.
std::shared_ptr<std::vector<AnimationClip>> ResolveLocomotionClips(
    const scene::AssetCatalog& catalog, const juce::String& cacheKey, const scene::Skeleton& skeleton,
    const juce::Matrix3D<float>& modelSpaceBasis, std::shared_ptr<std::vector<AnimationClip>> authoredClips,
    const juce::String& libraryAssetId = "UniversalAnimationLibrary");
} // namespace ce::character
