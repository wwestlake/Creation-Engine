#pragma once

#include "AssetPackStore.h"
#include <creation/assets/ProjectSession.h>
#include <string>

namespace ce::assets
{
// A logical, read-only view of the game's resource namespace. The editor
// reads from the Suite service and a shipped game reads the same keys from
// its package. The catalog is immutable for the lifetime of the view.
struct GameResources {
    using Read = std::function<bool(const juce::String&,juce::MemoryBlock&)>;
    std::shared_ptr<const creation::assets::AssetCatalog> catalog;
    Read read;
    std::function<juce::StringArray()> entries;
    std::function<bool(const juce::String&,const juce::String&,const juce::String&,juce::MemoryBlock&)> pack;

    std::function<juce::StringArray(const juce::String&,const juce::String&)> packEntries;

    explicit operator bool() const { return static_cast<bool>(read); }
    const creation::assets::AssetDescriptor* find(const juce::String& id,const juce::String& version={}) const
    {
        if (!catalog) return nullptr;
        if (version.isEmpty()) return catalog->findById(id);
        const auto* descriptor=catalog->findByVersionId(version);
        return descriptor && (id.isEmpty() || descriptor->id==id) ? descriptor : nullptr;
    }
};

inline constexpr const char* audioAssetReferencePrefix="asset:";

// `asset:<id or version id>`: a reference to a registered asset by its stable catalog identity.
inline bool IsAudioAssetReference(const std::string& reference)
{
    return reference.rfind(audioAssetReferencePrefix,0)==0 && reference.size()>std::string(audioAssetReferencePrefix).size();
}

// The registered audio asset (AssetKind::audio) a reference names, or nullptr. Its payload lives at its logical path, wherever
// the publishing app (Djehuti Station, an import) put it: the Engine depends only on the catalog, never on another app's
// directory layout.
inline const creation::assets::AssetDescriptor* FindAudioAsset(const GameResources& resources,const std::string& reference)
{
    if (!IsAudioAssetReference(reference)) return nullptr;
    const auto id=juce::String(reference.substr(std::string(audioAssetReferencePrefix).size()));
    const auto* descriptor=resources.catalog ? resources.catalog->findByVersionId(id) : nullptr;
    if (descriptor==nullptr) descriptor=resources.find(id);
    return descriptor!=nullptr && descriptor->kind==creation::assets::AssetKind::audio ? descriptor : nullptr;
}

inline bool ReadAudioAsset(const GameResources& resources,const std::string& reference,juce::MemoryBlock& data)
{
    const auto* descriptor=FindAudioAsset(resources,reference);
    return descriptor!=nullptr && resources.read && resources.read(descriptor->logicalPath,data);
}

inline GameResources ProjectResources(creation::assets::ProjectSession project)
{
    if (!project.isValid()) return {};
    auto session=std::make_shared<creation::assets::ProjectSession>(std::move(project));
    return {
        {session,&session->getManifest().assetCatalog},
        [session](const auto& path,auto& data){return session->readEntry(path,data);},
        [session]{return session->listEntryPaths();},
        [](const auto& id,const auto& version,const auto& path,auto& data) {
            juce::String error;
            return AssetPackStore::readEntry(id,version,path,data,error);
        }
    };
}
}
