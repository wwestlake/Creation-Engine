#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include <juce_core/juce_core.h>

#include "SteamRuntime.h"

// Steam integration configuration for one game, its validation, the plugin's installation into a game's code folder, and the
// SteamPipe scripts a production build needs. Pure data and text: nothing here touches Steam, the network or the Engine's build,
// so it is shared by the editor page, the Developer API and the tests.
//
// Two files hold it in the game's VFS project, so only what a running game needs is ever packaged:
//   <code root>plugins/steam.config.json         runtime: enabled, mode, AppIDs, server ports. Exported with the game.
//   engine/games/<game>/config/steam-tooling.json  authoring: SDK and SteamCMD locations, depots, build output. Never exported.
// Secrets (the Web API key) are never in either; see SteamSecrets.h.
namespace ce::steam
{
constexpr std::uint32_t kDevelopmentAppId = 480;   // Valve's public test application (Spacewar)

struct Depot
{
    std::string id, name;
    std::string target = "client";   // "client" or "server": which package folder the depot ships
};

struct Config
{
    // Runtime
    bool enabled = false;
    std::string mode = "development";     // "development" or "production"
    std::uint32_t appId = 0;              // the game's own AppID (production)
    std::uint32_t serverAppId = 0;        // 0 = the server shares the client's application
    std::uint16_t gamePort = 27640, queryPort = 27641;
    std::string serverVersion = "1.0.0";
    // Authoring
    std::string sdkPath, steamCmdPath, steamUser;
    std::string buildOutput;              // directory SteamPipe logs and caches go to; "" = under the game's build folder
    std::string buildDescription;
    std::vector<Depot> depots;
    std::string exportProfile;            // the deployment profile whose package is uploaded ("" = the game's default)
    TestEntitlement test;                 // development mode only; see SteamRuntime.h

    [[nodiscard]] bool Production() const { return mode == "production"; }
    // The AppID the running game identifies as: 480 in development, the configured one in production.
    [[nodiscard]] std::uint32_t EffectiveAppId() const { return Production() ? appId : kDevelopmentAppId; }
    [[nodiscard]] std::uint32_t EffectiveServerAppId() const { return Production() && serverAppId != 0 ? serverAppId : EffectiveAppId(); }
    [[nodiscard]] Settings RuntimeSettings() const;
};

struct Issue
{
    std::string field, severity, message;   // severity: "error" (blocks the action), "warning", "info"
};

// `action`: "launch", "build" or "upload"; each demands more. The default configuration validates for "launch".
std::vector<Issue> Validate(const Config&, const std::string& action);

juce::var ToJson(const Config&);                       // everything, for the configuration page and the Developer API
bool FromJson(const juce::var&, Config&, juce::String& error);   // missing keys keep their defaults
juce::var RuntimeJson(const Config&);                  // the packaged subset
juce::var ToolingJson(const Config&);

// Where the two files live for a game whose code root is `codeRoot` ("engine/games/<id>/code/").
std::string RuntimeConfigPath(const std::string& codeRoot);

using ReadText = std::function<bool(const std::string& path, std::string& text)>;
// Reads <codeRoot>plugins/steam.config.json through `read`. False when absent, unreadable or not enabled. The Steam lifecycle
// itself is owned by the steam / steam-server FRust plugins; hosts only read this to configure the runtime the plugins drive.
bool LoadRuntimeConfig(const ReadText& read, const std::string& codeRoot, Config& config, std::string& error);
std::string ToolingConfigPath(const std::string& gameRoot);   // gameRoot = "engine/games/<id>/"
std::string GameRootOf(const std::string& codeRoot);

// The plugin's files, to install under the code root's plugins/ folder: (relative name, text).
std::vector<std::pair<std::string, std::string>> PluginFiles();
std::vector<std::string> PluginFileNames();

// SteamPipe. `contentRoot` holds one folder per depot target ("client", "server"); scripts go to `scriptDirectory`.
struct PipeScripts
{
    std::string appBuild;                              // file name of the app build script
    std::vector<std::pair<std::string, std::string>> files;   // (file name, text) for the app build and each depot
};
PipeScripts BuildPipeScripts(const Config&, const std::string& contentRoot, const std::string& outputDirectory);

std::string VdfQuote(const std::string& value);
} // namespace ce::steam
