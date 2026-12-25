#pragma once

#include "Character/MorphCatalogueIo.h"
#include "Render/Scene/Vertex.h"

#include <vector>

// A garment authored as a clothing proxy (docs/PLAYER_BODY.md §4b): its vertices are bound to body vertices
// (ClothingFit.h), so it is cut to the body it is worn on instead of to a body surface. Drawn as one more body part, it is
// skinned by the same skeleton and carries the body's bone weights blended over its three bound vertices.
namespace ce::character
{
// Area-weighted vertex normals for indexed triangles.
// Like RecomputeNormals, then averages the normal over vertices that share a position (the duplicates a UV or hard-edge seam
// makes), so a seam does not show a lighting step after a morph. Position match is within 1e-5.
void RecomputeNormalsWelded(std::vector<Vertex>& vertices, const std::vector<unsigned int>& indices);
void RecomputeNormals(std::vector<Vertex>& vertices, const std::vector<unsigned int>& indices);

// Builds the garment's vertices and indices on a body. `rest` and `morphed` are the body's vertices (rest = as authored,
// morphed = as drawn; the same array when the body is not morphed on the CPU). Positions are ClothingFit's; bone indices
// and weights are the bound vertices' weights, blended and reduced to the four strongest; UVs are the document's times
// `uvScale`. Returns false (with a sentence) for a proxy that does not fit the body (a bad binding or index).
bool BuildProxyGarmentSurface(const ProxyGarmentDocument& garment, const std::vector<Vertex>& rest, const std::vector<Vertex>& morphed,
                              float uvScale, std::vector<Vertex>& vertices, std::vector<unsigned int>& indices, juce::String& error);
} // namespace ce::character
