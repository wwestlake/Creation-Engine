#pragma once

#include "ExportProfile.h"
#include "Assets/GameResources.h"

namespace ce::deployment
{
#if JUCE_DEBUG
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
    const project::SceneDocumentInfo* entry() const;
};

juce::File ResolveDataDirectory(const Package&,const juce::String& overridePath,juce::String& error);
bool CheckWorldVersion(const Package&,const juce::File& store,const juce::String& world,juce::String& error);
juce::String Option(const juce::ArgumentList&,const char* key);
bool Materialize(const assets::GameResources&,const juce::String& logicalRoot,const juce::File& destination,juce::String& error);
}
