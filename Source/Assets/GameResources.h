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

// Asset references. One rule for every kind (texture, material, audio, UI image, export include):
// a reference is `asset:<id or version id>`. Catalog ids written by the Suite already start with "asset:"
// (`asset:<hex>`, version `asset:<hex>@1`), so such an id is its own reference and is never prefixed again.
inline constexpr const char* assetReferencePrefix="asset:";

inline bool IsAssetReferenceText(const juce::String& text)
{
    return text.startsWith(assetReferencePrefix) && text.length()>juce::String(assetReferencePrefix).length();
}

// The reference for a catalog id or version id: the id itself when it already carries the prefix.
inline juce::String AssetReferenceFor(const juce::String& idOrVersionId)
{
    return idOrVersionId.startsWith(assetReferencePrefix) ? idOrVersionId : juce::String(assetReferencePrefix)+idOrVersionId;
}

// A reference whose id is prefixed twice (`asset:asset:<hex>`). Never valid: such a reference names nothing.
inline bool IsDoublePrefixedAssetReference(const juce::String& reference)
{
    return reference.startsWith(juce::String(assetReferencePrefix)+assetReferencePrefix);
}

// The catalog entry a reference names, or nullptr: the reference as the catalog keeps it (an id that carries the prefix),
// else the text after the prefix (an id that does not). Version ids are tried before asset ids. A doubled prefix names nothing.
inline const creation::assets::AssetDescriptor* FindReferencedAsset(const creation::assets::AssetCatalog* catalog,const juce::String& reference)
{
    if (catalog==nullptr || !IsAssetReferenceText(reference) || IsDoublePrefixedAssetReference(reference)) return nullptr;
    for (const auto& id : {reference,reference.substring(juce::String(assetReferencePrefix).length())}) {
        if (const auto* d=catalog->findByVersionId(id)) return d;
        if (const auto* d=catalog->findById(id)) return d;
    }
    return nullptr;
}

// `asset:<id or version id>`: a reference to a registered asset by its stable catalog identity.
inline bool IsAudioAssetReference(const std::string& reference)
{
    return IsAssetReferenceText(juce::String(reference));
}

// The registered audio asset (AssetKind::audio) a reference names, or nullptr. Its payload lives at its logical path, wherever
// the publishing app (Djehuti Station, an import) put it: the Engine depends only on the catalog, never on another app's
// directory layout.
inline const creation::assets::AssetDescriptor* FindAudioAsset(const GameResources& resources,const std::string& reference)
{
    const auto* descriptor=FindReferencedAsset(resources.catalog.get(),juce::String(reference));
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
