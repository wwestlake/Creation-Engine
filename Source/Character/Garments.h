#pragma once

#include <vector>

#include <juce_core/juce_core.h>

#include "Render/Scene/Vertex.h"

// Body-fitted garments (docs/EQUIPMENT.md, "Worn garments"). A garment is built from a part of the character it is worn
// by: the surface of that part (the skin, or a clothing layer such as a suit) where the named joints carry the skin, pushed
// out along its normals by the garment's thickness. Each garment vertex keeps its source vertex's bone weights and bind
// position, so the garment is skinned by the same skeleton and shaped by the same body morphs as the part it covers: it
// follows height, mass, muscle, animation, crouching and the VR arms exactly, and it never sinks into the body.
namespace ce::character
{
// One layer of a garment, as an item definition's `garment.layers[]` gives it:
//   source    the character part it is built from (a part name contains it, case ignored), e.g. "casualsuit", "editor_main"
//   joints    joint name fragments (case ignored): a triangle is taken when, at each of its corners, the weights of the
//             matching joints add up to at least minWeight
//   exclude   joint name fragments whose weight is subtracted first (a sleeve without the hand)
//   minWeight 0..1, default 0.5
//   offset    metres pushed out along the source normals, default 0.004
//   uvScale   multiplies the source UVs (tiled cloth materials), default 1
//   material  the material asset drawn on it (by name); default the source part's own
struct GarmentLayer {
    juce::String source;
    juce::StringArray joints;
    juce::StringArray exclude;
    float minWeight = 0.5f;
    float offset = 0.004f;
    float uvScale = 1.0f;
    juce::String material;
    // A clothing proxy document (MorphCatalogueIo.h): the layer is then bound to `source` by the proxy, not cut from it, and
    // names no joints.
    juce::var proxy;
};

// Reads one layer; false (with a sentence) for a layer that names no source or no joints, or has values out of range.
bool ParseGarmentLayer(const juce::var& json, GarmentLayer& layer, juce::String& error);
// Reads a definition's `garment` ({"layers":[...]}); false for anything that is not one.
bool ParseGarment(const juce::var& json, std::vector<GarmentLayer>& layers, juce::String& error);

// Builds the layer's surface from a source part's skinned vertices and triangles. jointNames are the source skeleton's
// joint names (bone index i names jointNames[i]); unitsPerMeter converts the offset into the source's bind units. Returns
// false when nothing of the source is covered.
bool BuildGarmentSurface(const std::vector<Vertex>& sourceVertices, const std::vector<unsigned int>& sourceIndices,
                         const juce::StringArray& jointNames, const GarmentLayer& layer, float unitsPerMeter,
                         std::vector<Vertex>& vertices, std::vector<unsigned int>& indices);
} // namespace ce::character
