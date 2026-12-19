#pragma once

#include "Import/AssetImporter.h"

namespace ce::import {

// Registers a standalone image file (PNG/JPEG/TGA/BMP) as a project image asset
// (ProjectContentAssetStore::registerImage): AssetKind::texture, category "Image". The one image asset serves
// every use that names it by `asset:<id>`: game UI images, item icons, material texture slots.
class TextureAssetImporter final : public AssetImporter {
public:
    juce::String DisplayName() const override { return "Texture"; }
    std::vector<juce::String> SupportedExtensions() const override {
        return { "png", "jpg", "jpeg", "tga", "bmp" };
    }
    // "Images may not need anything" -- a plain texture import has no
    // real metadata decision to make (see Suite-Asset-Pipeline-Model.md,
    // Phase 3's scoping), so it skips the popup other importers show.
    bool NeedsImportMetadata() const override { return false; }
    ImportResult Import(const juce::File& sourceFile, ImportContext& context) override;
    ImportResult Reimport(const juce::File& sourceFile, const creation::assets::AssetDescriptor& existingAsset,
                           ImportContext& context) override;
};

} // namespace ce::import
