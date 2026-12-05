#pragma once

#include <functional>
#include <string>

#include "SteamConfig.h"

// The process-level Steam lifecycle for a game that has the Steam plugin enabled: read the packaged configuration, configure and
// initialize Steamworks, keep its callbacks running, and report what happened. It is the same lifecycle the FRust plugin performs
// for remote clients and servers, for the processes that play locally (the player, Play in Editor) where no client plugin runs.
// Nothing happens for a game that does not enable the plugin.
namespace ce::steam
{
using ReadText = std::function<bool(const std::string& path, std::string& text)>;

// Reads <codeRoot>plugins/steam.config.json through `read`. False when absent, unreadable or not enabled.
bool LoadRuntimeConfig(const ReadText& read, const std::string& codeRoot, Config& config, std::string& error);

class Session
{
public:
    ~Session() { Stop(); }
    // `statusFile` (optional): a JSON file rewritten with the Steam status after initialization and on every change of state.
    // `sdkOverride` (optional) replaces the configured SDK location (the DJEHUTI_STEAM_SDK environment variable does the same).
    // Returns true when the plugin is enabled and Start attempted initialization; Steam being unavailable is reported through
    // the status file and State(), not as a failure of the game.
    bool Start(const ReadText& read, const std::string& codeRoot, const std::string& statusFile, const std::string& sdkOverride = {});
    void Pump();
    void Stop();
    [[nodiscard]] bool Active() const noexcept { return active_; }

private:
    void WriteStatus();
    bool active_ = false;
    std::string statusFile_, lastState_;
};
} // namespace ce::steam
