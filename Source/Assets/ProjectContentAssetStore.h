#pragma once

#include <functional>

#include <creation/assets/ProjectSession.h>

namespace creation::suite { struct SuiteSettings; }
namespace ce { struct LoadedModel; }

namespace ce::assets
{
// A file being imported, wherever it lives: a file on disk (Import Hub) or an entry in the project
// VFS (a Djehuti Bridge drop under Imports/). Import reads it through `read` and never stages it.
struct SourceFile
{
    juce::String fileName; // the entry file's own name, with its extension
    juce::String origin;   // what the asset remembers as its external source
    juce::Time modifiedAt;
    // Reads a file by its path relative to the entry file; "" reads the entry itself.
    std::function<bool(const juce::String& relativePath, juce::MemoryBlock& out)> read;

    juce::String baseName() const;
    juce::String extension() const; // lowercase, no dot

    static SourceFile fromDisk(const juce::File& file);
    // logicalPath is the entry's project path; its relative references resolve beside it.
    static SourceFile fromProject(creation::assets::ProjectSession& session, const juce::String& logicalPath);
};

// Writes source files into the active game's project content area and records
// their durable descriptor in the project's shared asset catalog.
class ProjectContentAssetStore final
{
public:
    // displayNameOverride/description are the Import Hub's first-import
    // metadata popup's Name/Description fields (Suite-Asset-Pipeline-
    // Model.md, Phase 3) -- empty (the default) preserves the original
    // behavior of always naming the asset after the source file with no
    // description, for callers that don't collect either (e.g. textures,
    // which skip the popup entirely).
    //
    // bundleFiles are the files the source names relative to itself (a glTF's external buffers
    // and images); they are stored beside it under sources/<name>/ and nothing else is.
    static bool importSource(creation::assets::ProjectSession& session,
                             const juce::String& gameAssetRoot,
                             const SourceFile& source,
                             const juce::StringArray& bundleFiles,
                             creation::assets::AssetKind kind,
                             const juce::String& category,
                             const juce::StringArray& tags,
                             creation::assets::AssetDescriptor& descriptor,
                             juce::String& errorMessage,
                             const juce::String& displayNameOverride = {},
                             const juce::String& description = {});

    // A standalone image (PNG, JPEG, TGA, BMP) registered as a project image asset: AssetKind::texture, category "Image",
    // stored at <gameAssetRoot>images/<name>.<ext>. One image asset serves every use that names an image by `asset:<id>`:
    // game UI images, item icons, material texture slots, decals. Registering a name again (or naming existingAssetId)
    // saves a new revision of the same asset, so its id and every reference to it stay the same: never a duplicate.
    struct RegisteredImage {
        creation::assets::AssetDescriptor descriptor;
        int width = 0, height = 0;
        bool created = false;   // false: an existing image asset got a new revision
    };
    static bool registerImage(creation::assets::ProjectSession& session,
                              const juce::String& gameAssetRoot,
                              const juce::String& name,
                              const juce::String& fileName,
                              const juce::MemoryBlock& bytes,
                              const juce::String& origin,
                              const juce::String& existingAssetId,
                              const juce::String& description,
                              const juce::StringArray& tags,
                              RegisteredImage& registered,
                              juce::String& errorMessage);
    static bool isImageFileName(const juce::String& fileName);

    // Stores bundleFiles beside an asset version already written at entryLogicalPath (a reimport's
    // new version carries its referenced files the same way a first import does).
    static bool storeBundleFiles(creation::assets::ProjectSession& session,
                                 const juce::String& entryLogicalPath,
                                 const SourceFile& source,
                                 const juce::StringArray& bundleFiles,
                                 juce::String& errorMessage);

    // Materializes a managed project model only long enough for the Engine
    // decoder to parse it. The caller turns the returned CPU model into GPU
    // resources on the viewport's GL thread.
    static bool decodeRenderable(const juce::File&,ce::LoadedModel&,juce::String&);
    static bool loadRenderable(const creation::assets::ProjectSession& session,
                               const creation::suite::SuiteSettings& settings,
                               const juce::String& assetId,
                               const juce::String& versionId,
                               ce::LoadedModel& model,
                               creation::assets::MaterializedAssetLease& lease,
                               juce::String& errorMessage);
};
} // namespace ce::assets
