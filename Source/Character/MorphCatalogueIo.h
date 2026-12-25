#pragma once

#include "Character/ClothingFit.h"
#include "Character/MorphCatalogue.h"

#include <juce_core/juce_core.h>

// Documents for the morph catalogue and clothing proxies (docs/PLAYER_BODY.md §4a, §4b). JSON, so they can live in the
// project VFS beside other data assets and be read through whatever loads those.
//
// Catalogue:
//   { "part": "body",                         // body part (node name contains this) the targets index
//     "targets":   [ { "id": "taller", "index": [12, 40], "delta": [0,0,1, 0,0,1] } ],     // x y z per index, mesh bind units
//     "modifiers": [ { "id": "height", "min": 0, "neutral": 0.5, "max": 1, "positive": "taller", "negative": "shorter" } ],
//     "landmarks": [ { "joint": "head", "vertices": [100, 101, 102] } ] }
//
// Proxy (a garment authored against the rest body; `body` names the part it is bound to, like a catalogue's `part`):
//   { "body": "body",
//     "vertices": [ { "position": [x,y,z], "normal": [x,y,z], "uv": [u,v], "bind": [a,b,c], "weights": [wa,wb,wc], "offset": [x,y,z] } ],
//     "indices":  [0,1,2, ...],
//     "scale": [ [a,b,axis], [a,b,axis], [a,b,axis] ] }      // optional: measured dimensions for x, y, z
// A garment vertex is `weights`-blended from the three body vertices `bind`, plus `offset` (see ClothingFit.h). `position`
// and `normal` are the garment's rest values and are used only when the garment is drawn unfitted.
namespace ce::character
{
inline constexpr std::size_t kMaximumCatalogueVertices = 2'000'000;

struct ProxyGarmentDocument
{
    juce::String body;
    ClothingProxy proxy;
    std::vector<float> position, normal, uv; // 3 / 3 / 2 floats per garment vertex
    std::vector<unsigned int> indices;
};

// False with a sentence in `error` for anything that is not a valid document (and `out` is then unspecified).
bool ParseMorphCatalogue(const juce::var& json, MorphCatalogue& out, juce::String& error);
bool ParseProxyGarment(const juce::var& json, ProxyGarmentDocument& out, juce::String& error);
} // namespace ce::character
