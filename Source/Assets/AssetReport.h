#pragma once

#include <creation/assets/ProjectSession.h>

#include <JuceHeader.h>

#include <map>
#include <vector>

namespace ce::assets
{
// The size, memory and dependency report of a project's assets (docs/ASSET_PIPELINE.md, "Reports").
//
// Dependencies come from two places: what each descriptor declares (a material's textures, a compressed texture's image),
// and every asset id or version id found inside the text of the project's authored documents (scenes, games, materials, object
// definitions, UI and metadata). The second finds what a scene places or a document names without each document type needing
// its own parser, and a reference that names no asset of the project is listed as missing.
struct PackUse {
    juce::String packId, packVersion, assetId;
    int instances = 0;
};

struct AssetReportOptions {
    juce::String kind;     // only assets of this kind (storage token, e.g. "texture"); empty for all
    juce::String search;   // only assets whose name or path contains this
    int limit = 500;       // rows listed (totals always count everything)
    std::vector<PackUse> packUses;   // pack assets the open scene places (packs live outside the project catalog)
};

[[nodiscard]] juce::var BuildAssetReport(const creation::assets::ProjectSession& session, const AssetReportOptions& options);
} // namespace ce::assets
