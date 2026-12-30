#pragma once
#include <juce_core/juce_core.h>

namespace ce::gameplay
{
class WorldSession;
struct ClientSettings;
}
namespace ce::runtime { struct RuntimeGameSource; }

juce::String GameplayOption(const juce::ArgumentList& arguments, const juce::String& name);
bool ReadClientOptions(const juce::ArgumentList& arguments, ce::gameplay::ClientSettings& settings, juce::String& error);
ce::runtime::RuntimeGameSource AuthoredGameplayFixture(const juce::File& root);
void InstallGameplaySignalHandlers();
bool GameplayStopping();
int RunGameplayClientProbe(const juce::ArgumentList& arguments);
// --lobby HOST: sign in to a server lobby, run one operation and print the reply; with --join-world, then enter that world.
int RunLobbyClient(const juce::ArgumentList& arguments);
// --multiplayer-calls FILE --book FILE: makes the game UI's multiplayer calls ([{name, argument, waitMs}]) and prints each answer.
int RunMultiplayerCalls(const juce::ArgumentList& arguments);
int RunLocalGameplayProbe(ce::gameplay::WorldSession& world, const juce::ArgumentList& arguments, int ticks);
