#pragma once

#include "Package.h"

namespace ce::deployment
{
struct ExportRequest {
    creation::assets::ProjectSession project;
    project::GameDocumentInfo game;
    Profile profile;
    juce::File output, templateRoot;
    assets::GameResources resources;
};
using Progress=std::function<void(const juce::String&)>;
bool ExportGame(const ExportRequest&,bool validateOnly,juce::var& result,juce::String& error,const Progress& progress={});
juce::File DefaultTemplateRoot(const Profile&,juce::String& error);
}
