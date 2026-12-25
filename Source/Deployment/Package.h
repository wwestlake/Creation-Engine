#pragma once

#include "ExportProfile.h"
#include "Assets/GameResources.h"

namespace ce::deployment
{
#if JUCE_DEBUG || defined(CE_DEVELOPMENT_RUNTIME)
inline constexpr bool developmentRuntime=true;
#else
inline constexpr bool developmentRuntime=false;
#endif

struct Package {
    static std::shared_ptr<const Package> Open(const juce::File& directory,juce::String& error);
    juce::File directory;
    Profile profile;
    project::GameDocumentInfo game;
    assets::GameResources resources;
    juce::String contentId, role;
    // Content layers (docs/CONTENT_LAYERS.md), set by WithLayers: the identity the network check uses (contentId when no layer
    // is enabled), the enabled layers' identities in load order, the report and a one-line summary. `resources` is then the stack.
    juce::String content;
    juce::StringArray layers;
    juce::var layerReport;
    juce::String layerSummary;
    const project::SceneDocumentInfo* entry() const;
};

// The installed game with its content layers: <install>/layers/<id>/ (shipped patches and DLC), then <data>/layers/<id>/
// (the player's mods), then any extra roots. The order is `option` ("a,b" or "none") when given, else the first
// load-order.json found (data first), else none. Null with a sentence when the stack is refused (unknown, invalid or
// out-of-order layer); the conflicts are in the report either way.
std::shared_ptr<const Package> WithLayers(std::shared_ptr<const Package> package,const juce::File& data,const juce::String& option,
                                          juce::String& error,const juce::Array<juce::File>& extraRoots={});

juce::File ResolveDataDirectory(const Package&,const juce::String& overridePath,juce::String& error);
bool CheckWorldVersion(const Package&,const juce::File& store,const juce::String& world,juce::String& error);
juce::String Option(const juce::ArgumentList&,const char* key);
bool Materialize(const assets::GameResources&,const juce::String& logicalRoot,const juce::File& destination,juce::String& error);
}
