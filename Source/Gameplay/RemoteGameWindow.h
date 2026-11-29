#pragma once

#include <JuceHeader.h>
#include "GameplayClient.h"
#include "Deployment/ClientLaunch.h"
#include "GameUi/GameUiSession.h"

namespace ce::gameplay
{
std::unique_ptr<juce::Component> MakePackagedRemote(ClientSettings,deployment::ClientLaunch,juce::File output,bool vr,
                                                      gameui::Session::ApplicationBridge);
std::unique_ptr<juce::DocumentWindow> OpenRemoteGame(const juce::ArgumentList& arguments, juce::String& error);
} // namespace ce::gameplay
