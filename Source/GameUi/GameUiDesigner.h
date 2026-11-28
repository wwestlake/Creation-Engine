#pragma once
#include "GameUiSession.h"

namespace ce::gameui
{
std::unique_ptr<juce::DocumentWindow> openDesigner(creation::assets::ProjectSession project,
    project::GameDocumentInfo game);
bool verifyDesigner(String& error);
}
