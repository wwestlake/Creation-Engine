#pragma once

#include "Project/EngineGameDocument.h"

#include <creation/assets/AssetCatalog.h>
#include <juce_core/juce_core.h>
#include <map>

namespace ce::deployment
{
// The game of the integrated terrain demonstration (Order 003, Step 13), assembled from what the editor authored and baked
// (`--build-terrain-demo`): the terrain asset, the baked scene, a material graph asset with five textured geological layers, and
// the FRust Pod that loads the terrain and serves terrain edits. `folder` is the editor's output folder (TerrainDemo).
//
// The scene holds two possessable player slots on the flattened spawn pad, the terrain director (the entity carrying the Pod),
// and the baked chunks. The game is spatial: profile region size 64 m, so the terrain streams like any large world.
//
// Adds the assets to `catalog` and the files to `blobs` and `binaries`, and describes the game in `game`. Returns false with a
// sentence in `error` when the editor's output is missing or does not agree with itself.
bool AddTerrainDemo(const juce::File& folder, project::GameDocumentInfo& game, creation::assets::AssetCatalog& catalog,
                    std::map<juce::String, juce::String>& blobs, std::map<juce::String, juce::MemoryBlock>& binaries, juce::String& error);

// The script the demonstration game runs, for documentation and tests.
const char* TerrainDemoScript();
} // namespace ce::deployment
