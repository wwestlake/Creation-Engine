#pragma once

#include "Character/MorphCatalogue.h"
#include "Character/ProxyGarment.h"
#include "Render/Scene/Mesh.h"
#include "Render/Scene/Vertex.h"
#include "Scene/Components.h"

#include <entt/entt.hpp>
#include <juce_core/juce_core.h>
#include <juce_opengl/juce_opengl.h>

#include <map>
#include <memory>
#include <string>
#include <vector>

// Morph catalogue on a character's body parts (docs/PLAYER_BODY.md §4a). The viewport decision: a part morphed by a
// catalogue draws a CPU-morphed copy of its rest mesh (positions from MorphCatalogue::Apply, normals recomputed), staged
// as an ordinary Mesh like a garment surface, so no shader or renderer path changes. The part's original mesh is kept
// (MorphCatalogueBody) so clearing the profile restores it exactly. The nine legacy sliders keep their shader path; a part
// with a catalogue profile is not also given the shader morph. Morphed vertex arrays are cached by profile key and part in a
// bounded MorphMeshCache. A part with several surfaces (MeshRenderer.sections) is morphed as one: the catalogue's vertex
// indices address the first surface, then each section in order, so a catalogue authored for the whole part works unchanged.
namespace ce::character
{
// Runtime-only, in the registry's context: the catalogues installed in the world and the bounded cache.
struct MorphCatalogueContext
{
    std::vector<std::shared_ptr<const MorphCatalogue>> catalogues;
    MorphMeshCache cache{ 16 };
};

// Runtime-only, on a body part drawn from a catalogue-morphed mesh.
struct MorphCatalogueBody
{
    std::shared_ptr<Mesh> original;
    std::vector<scene::MeshRenderer::Section> originalSections; // the part's other surfaces, restored with `original`
    std::uint64_t key = 0;
};

// Installs (or replaces the one for the same part) a catalogue; clears the cache. False for a catalogue with no part.
bool InstallMorphCatalogue(entt::registry& registry, std::shared_ptr<const MorphCatalogue> catalogue);
[[nodiscard]] const MorphCatalogue* FindMorphCatalogue(const entt::registry& registry, const juce::String& partNode);

// Named proxy garment documents loaded from game content (a garment layer's "proxy" may name one instead of embedding it, which
// keeps the replicated garments text small). Bounded; load before the garments that name it are set.
bool InstallProxyGarment(entt::registry& registry, const std::string& name, const juce::var& document);
[[nodiscard]] juce::var FindProxyGarment(const entt::registry& registry, const std::string& name);

// What MorphPart did.
enum class MorphPartResult
{
    notApplicable, // no catalogue names this part, or the part has no mesh
    notReady,      // the part's mesh is not yet uploaded (its vertices are kept once it is); try again on a later refresh
    applied,
};

// Morphs `part`'s mesh by `profile` with the catalogue that names `node`; a mesh already morphed by this exact profile is
// left. `landmarkDelta` receives, per landmark joint name, how far its landmark moved in mesh bind space.
MorphPartResult MorphPart(entt::registry& registry, entt::entity part, const juce::String& node, const MorphProfile& profile,
                          std::map<std::string, juce::Vector3D<float>>& landmarkDelta);
// Puts the part's original mesh back. True when it had been morphed.
bool RestorePartMesh(entt::registry& registry, entt::entity part);

// Per joint of `skeleton` (in order): the landmark's move if the joint has one, else its parent's, else zero.
[[nodiscard]] std::vector<juce::Vector3D<float>> JointDeltasFromLandmarks(const scene::Skeleton& skeleton,
                                                                          const std::map<std::string, juce::Vector3D<float>>& landmarkDelta);

} // namespace ce::character
