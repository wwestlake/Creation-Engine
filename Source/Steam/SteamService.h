#pragma once

#include <string>

#include <juce_core/juce_core.h>

// What the editor page and the Developer API both drive: the Steam integration of the open game. One implementation
// (Steam/EditorSteamService.h) serves both, so an agent and a person do exactly the same things.
namespace ce::steam
{
class Service
{
public:
    virtual ~Service() = default;

    // Everything about the open game: plugin installed/enabled, configuration, issues per action, what Steam detection sees on
    // this machine, which secrets are stored (never their values), and recent operations.
    virtual juce::var Status() = 0;
    // Merges `changes` (any subset of the configuration keys) into the saved configuration and validates it.
    virtual bool SetConfig(const juce::var& changes, juce::var& result, std::string& error) = 0;
    // Installs the plugin into the game's code folder and enables or disables it. `mode` may be empty to keep the current one.
    virtual bool EnablePlugin(bool enabled, const std::string& mode, juce::var& result, std::string& error) = 0;
    // Stores or removes a credential outside the project. Only "webApiKey" exists.
    virtual bool SetSecret(const std::string& name, const std::string& value, std::string& error) = 0;
    virtual bool ClearSecret(const std::string& name, std::string& error) = 0;
    // Issues blocking or warning about `action` ("launch", "build" or "upload").
    virtual juce::var Validate(const std::string& action) = 0;

    // Starts a long operation in the background and returns at once with its description (id, kind, state).
    // kind: "launch" {vr, profile, wait}, "prepare" {profile}, "upload" {profile, interactive}.
    virtual bool Start(const std::string& kind, const juce::var& arguments, juce::var& operation, std::string& error) = 0;
    // One operation (state, progress lines, result) or, with an empty id, all recent ones.
    virtual juce::var Operation(const std::string& id) = 0;
    virtual bool Cancel(const std::string& id, std::string& error) = 0;
};
} // namespace ce::steam
