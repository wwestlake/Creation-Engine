#include "Import/Importers/TextureAssetImporter.h"

#include "Assets/ProjectContentAssetStore.h"

namespace ce::import {
namespace {

ImportResult Register(const juce::File& sourceFile, const juce::String& name, const juce::String& existingAssetId, ImportContext& context) {
    if (context.projectSession == nullptr) return ImportResult::Failed("Image import needs an open game.");
    juce::MemoryBlock bytes;
    if (! sourceFile.loadFileAsData(bytes)) return ImportResult::Failed("Could not read " + sourceFile.getFullPathName() + ".");
    assets::ProjectContentAssetStore::RegisteredImage registered;
    juce::String error;
    if (! assets::ProjectContentAssetStore::registerImage(*context.projectSession, context.gameAssetRoot, name, sourceFile.getFileName(),
                                                          bytes, sourceFile.getFullPathName(), existingAssetId, context.pendingDescription,
                                                          context.pendingTags, registered, error))
        return ImportResult::Failed(error);
    auto result = ImportResult::Ok(registered.descriptor.displayName + " (" + juce::String(registered.width) + " x " + juce::String(registered.height)
                                   + ") " + (registered.created ? "registered" : "updated") + " as image asset " + registered.descriptor.id + ".");
    result.createdAssetId = registered.descriptor.id;
    return result;
}

} // namespace

ImportResult TextureAssetImporter::Import(const juce::File& sourceFile, ImportContext& context) {
    const auto name = context.pendingDisplayName.isNotEmpty() ? context.pendingDisplayName : sourceFile.getFileNameWithoutExtension();
    return Register(sourceFile, name, {}, context);
}

ImportResult TextureAssetImporter::Reimport(const juce::File& sourceFile,
                                            const creation::assets::AssetDescriptor& existingAsset,
                                            ImportContext& context) {
    return Register(sourceFile, existingAsset.displayName, existingAsset.id, context);
}

} // namespace ce::import
