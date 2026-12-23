#pragma once

#include "Project/EngineGameDocument.h"
#include <juce_core/juce_core.h>

namespace ce::deployment
{
struct Profile {
    juce::String id{"desktop"}, title, applicationId, publisher, version{"1.0.0"};
    juce::String target{"desktop"}, architecture{"x64"}, configuration{"Release"};
    juce::String icon, startup, entryScene;
    juce::String provider{"sqlite"}, regionSize, streamRadius{"1"}, neighborhood{"cube"};
    juce::String world{"world"}, port{"27640"}, logging{"info"};
    juce::StringArray include;
    juce::StringArray exclude;   // same rule forms as include; see ExportRules.h for the precedence
    bool archive{}, diagnostics{};
    bool client() const { return target!="server"; }
    bool server() const { return target=="server" || target=="combined"; }
    bool vr() const { return target=="vr" || target=="desktop-vr" || target=="combined"; }
};

constexpr int packageFormat=1;
constexpr int runtimeCompatibility=1;
constexpr auto manifestName="game-package.json";
constexpr auto contentName="game-content.zip";

bool PortablePath(const juce::String&);
bool Token(const juce::String&,int limit=96);
bool Digest(const juce::String&);
bool Validate(const Profile&,juce::String& error);
juce::var ToJson(const Profile&);
bool FromJson(const juce::var&,Profile&,juce::String& error);
juce::String ReadString(const juce::var&,const char* key,juce::String fallback={});
juce::var Get(const juce::var&,const char* key);
juce::var Object();
void Put(juce::var&,const char*,juce::var);
juce::String Hash(const juce::MemoryBlock&);
juce::String HashFile(const juce::File&);
bool LoadProfiles(const creation::assets::ProjectSession&,const project::GameDocumentInfo&,std::vector<Profile>&,juce::String&);
bool SaveProfiles(creation::assets::ProjectSession&,const project::GameDocumentInfo&,const std::vector<Profile>&,juce::String&);
Profile DefaultProfile(const project::GameDocumentInfo&);
}
