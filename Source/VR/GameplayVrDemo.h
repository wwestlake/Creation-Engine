#pragma once

#include "Project/EngineGameDocument.h"

namespace ce::vr
{
juce::String GameplayLabScene();
juce::String GameplayLabBehavior();
bool InstallDemo(creation::assets::ProjectSession&,project::GameDocumentInfo&,project::SceneDocumentInfo&,juce::String&);
}
