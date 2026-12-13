#include "Assets/ProjectContentAssetStore.h"

#include <creation/assets/ProjectAssetService.h>

#include "Render/Import/GltfLoader.h"
#include "Render/Import/ObjLoader.h"

namespace ce::assets
{
juce::String SourceFile::baseName() const
{
    const auto dot = fileName.lastIndexOfChar('.');
    return dot > 0 ? fileName.substring(0, dot) : fileName;
}

juce::String SourceFile::extension() const
{
    const auto dot = fileName.lastIndexOfChar('.');
    return dot > 0 ? fileName.substring(dot + 1).toLowerCase() : juce::String();
}

SourceFile SourceFile::fromDisk(const juce::File& file)
{
    SourceFile source;
    source.fileName = file.getFileName();
    source.origin = file.getFullPathName();
    source.modifiedAt = file.getLastModificationTime();
    source.read = [file](const juce::String& relativePath, juce::MemoryBlock& out) {
        const auto target = relativePath.isEmpty() ? file : file.getParentDirectory().getChildFile(relativePath);
        out.reset();
        return target.existsAsFile() && target.loadFileAsData(out);
    };
    return source;
}

SourceFile SourceFile::fromProject(creation::assets::ProjectSession& session, const juce::String& logicalPath)
{
    const auto slash = logicalPath.lastIndexOfChar('/');
    const auto folder = slash >= 0 ? logicalPath.substring(0, slash + 1) : juce::String();

    SourceFile source;
    source.fileName = logicalPath.substring(slash + 1);
    source.origin = logicalPath;
    source.modifiedAt = juce::Time::getCurrentTime();
    source.read = [&session, logicalPath, folder](const juce::String& relativePath, juce::MemoryBlock& out) {
        out.reset();
        return session.readEntry(relativePath.isEmpty() ? logicalPath : folder + relativePath, out);
    };
    return source;
}

namespace
{
// A bundle file must stay inside the bundle folder: no absolute paths, drives or "..".
bool IsBundleRelative(const juce::String& path)
{
    if (path.isEmpty() || path.startsWithChar('/') || path.startsWithChar('\\') || path.containsChar(':')) return false;
    juce::StringArray parts;
    parts.addTokens(path.replaceCharacter('\\', '/'), "/", {});
    return ! parts.contains("..");
}
} // namespace

bool ProjectContentAssetStore::storeBundleFiles(creation::assets::ProjectSession& session,
                                                const juce::String& entryLogicalPath,
                                                const SourceFile& source,
                                                const juce::StringArray& bundleFiles,
                                                juce::String& errorMessage)
{
    const auto bundleRoot = entryLogicalPath.upToLastOccurrenceOf("/", true, false);
    for (const auto& file : bundleFiles)
    {
        if (! IsBundleRelative(file))
        {
            errorMessage = source.fileName + " names " + file + ", which is outside its own folder; import it with its files beside it.";
            return false;
        }
        juce::MemoryBlock data;
        if (! source.read(file, data))
        {
            errorMessage = source.fileName + " names " + file + ", which could not be read.";
            return false;
        }
        if (! session.writeEntry(bundleRoot + file.replaceCharacter('\\', '/'), data, source.modifiedAt))
        {
            errorMessage = "Could not store " + file + " in project content: " + session.getLastWriteError();
            return false;
        }
    }
    return true;
}

bool ProjectContentAssetStore::importSource(creation::assets::ProjectSession& session,
                                            const juce::String& gameAssetRoot,
                                            const SourceFile& source,
                                            const juce::StringArray& bundleFiles,
                                            creation::assets::AssetKind kind,
                                            const juce::String& category,
                                            const juce::StringArray& tags,
                                            creation::assets::AssetDescriptor& descriptor,
                                            juce::String& errorMessage,
                                            const juce::String& displayNameOverride,
                                            const juce::String& description)
{
    if (! session.isValid())
    {
        errorMessage = "Open a Djehuti Engine game before importing assets.";
        return false;
    }

    juce::MemoryBlock data;
    if (! source.read({}, data))
    {
        errorMessage = "Could not read " + source.origin + ".";
        return false;
    }

    creation::assets::ProjectAssetService::ImportOptions options;
    options.kind = kind;
    options.displayName = displayNameOverride.isNotEmpty() ? displayNameOverride : source.baseName();
    options.description = description;
    const auto sourceBundleRoot = gameAssetRoot + "sources/" + source.baseName() + "/";
    options.logicalPath = sourceBundleRoot + source.fileName;
    options.category = category;
    options.mediaType = source.extension();
    options.sourceApp = "Djehuti Engine";
    options.sourceTool = "Engine Import";
    options.importerId = "creation-engine-source-import";
    options.importerVersion = "1";
    options.importSettings = "sourceBundle=" + sourceBundleRoot;
    options.tags = tags;

    if (! creation::assets::ProjectAssetService::importData(session, data, source.fileName, source.origin,
                                                            source.modifiedAt, options, descriptor, errorMessage))
        return false;
    if (! storeBundleFiles(session, descriptor.logicalPath, source, bundleFiles, errorMessage))
        return false;
    return session.commit(errorMessage);
}

bool ProjectContentAssetStore::loadRenderable(const creation::assets::ProjectSession& session,
                                              const creation::suite::SuiteSettings& settings,
                                              const juce::String& assetId,
                                              const juce::String& versionId,
                                              ce::LoadedModel& model,
                                              creation::assets::MaterializedAssetLease& lease,
                                              juce::String& errorMessage)
{
    creation::assets::AssetRef reference;
    reference.id = assetId;
    reference.versionId = versionId;
    reference.mode = creation::assets::AssetReferenceMode::exact;

    const auto* descriptor = creation::assets::ProjectAssetService::resolveAsset(session, reference);
    if (descriptor == nullptr)
    {
        errorMessage = "The requested model is not present in the active game's managed content.";
        return false;
    }

    if (! creation::assets::ProjectAssetService::materializeAsset(
            session, settings, reference, creation::assets::MaterializationAccess::readOnly, lease, errorMessage))
        return false;

    const auto releaseAndFail = [&lease, &errorMessage]() {
        juce::String releaseError;
        creation::assets::AssetMaterializer::releaseLease(lease, releaseError);
        return false;
    };

    const auto bundleRoot = descriptor->logicalPath.upToLastOccurrenceOf("/", false, true) + "/";
    const auto entryPaths = session.listEntryPaths();
    for (const auto& entryPath : entryPaths)
    {
        if (! entryPath.startsWith(bundleRoot) || entryPath == descriptor->logicalPath) continue;
        juce::MemoryBlock dependencyData;
        if (! session.readEntry(entryPath, dependencyData))
        {
            errorMessage = "A model dependency could not be read from project content: " + entryPath;
            return releaseAndFail();
        }
        const auto relativePath = entryPath.substring(bundleRoot.length());
        const auto destination = lease.materializedFile.getParentDirectory().getChildFile(relativePath);
        destination.getParentDirectory().createDirectory();
        if (! destination.replaceWithData(dependencyData.getData(), dependencyData.getSize()))
        {
            errorMessage = "A model dependency could not be materialized: " + relativePath;
            return releaseAndFail();
        }
    }

    return decodeRenderable(lease.materializedFile,model,errorMessage) || releaseAndFail();
}

bool ProjectContentAssetStore::decodeRenderable(const juce::File& path,ce::LoadedModel& model,juce::String& errorMessage)
{
    const auto extension=path.getFileExtension().toLowerCase();
    if ((extension==".gltf" || extension==".glb") && LoadGltf(path,model)) return true;
    if (extension==".obj" && LoadObj(path,model)) return true;
    errorMessage="Could not decode managed model "+path.getFileName()+".";
    return false;
}
} // namespace ce::assets
