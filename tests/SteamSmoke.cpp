// Steam integration plugin: configuration, validation, project files, plugin discovery and capability rules, SteamPipe scripts,
// credential storage, and the run-time Steam layer's behaviour when Steam or the SDK is absent. No Steam client is required.
#include "Plugins/GamePlugins.h"
#include "Steam/SteamConfig.h"
#include "Steam/SteamProject.h"
#include "Steam/SteamRuntime.h"
#include "Steam/SteamSecrets.h"
#include "Steam/SteamBridgeImpl.h"
#include "Steam/SteamConfig.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>

using namespace ce::steam;

namespace
{
void Expect(bool condition, const char* message)
{
    if (!condition) { std::fprintf(stderr, "SteamSmoke failure: %s\n", message); std::exit(1); }
}

bool HasIssue(const std::vector<Issue>& issues, const char* field, const char* severity)
{
    for (const auto& issue : issues) if (issue.field == field && issue.severity == severity) return true;
    return false;
}
bool RuntimeSettings_HasTest(const Config& c) { return c.RuntimeSettings().test.Active(); }
} // namespace

int main(int argc, char** argv)
{
    const std::filesystem::path work = argc > 1 ? argv[1] : "steam-smoke";
    std::filesystem::remove_all(work);
    std::filesystem::create_directories(work);

    // Defaults work without any production identity.
    Config config;
    Expect(config.EffectiveAppId() == 480, "development defaults to the Spacewar test application");
    Expect(!HasIssue(Validate(config, "launch"), "mode", "error"), "development mode has no mode error");
    Expect(HasIssue(Validate(config, "launch"), "enabled", "error"), "launch needs the plugin enabled");
    config.enabled = true;
    {
        const auto issues = Validate(config, "launch");
        for (const auto& issue : issues) Expect(issue.severity != "error", "enabled development configuration launches with no further setup");
    }
    // Production demands its identifiers; upload demands the tool and account.
    config.mode = "production";
    Expect(config.EffectiveAppId() == 0, "production without an AppID has no identity");
    Expect(HasIssue(Validate(config, "launch"), "appId", "error"), "production needs an AppID");
    config.appId = 1234560;
    Expect(config.EffectiveAppId() == 1234560, "production uses the configured AppID");
    Expect(HasIssue(Validate(config, "build"), "depots", "error"), "a build needs depots");
    config.depots = {{"1234561", "Windows client", "client"}, {"1234562", "Dedicated server", "server"}};
    config.buildDescription = "smoke";
    Expect(!HasIssue(Validate(config, "build"), "depots", "error"), "valid depots pass");
    Expect(HasIssue(Validate(config, "upload"), "steamCmdPath", "error"), "upload needs SteamCMD");
    Expect(HasIssue(Validate(config, "upload"), "steamUser", "error"), "upload needs the account");
    config.steamCmdPath = "D:/steamcmd/steamcmd.exe";
    config.steamUser = "builder";
    {
        const auto issues = Validate(config, "upload");
        for (const auto& issue : issues) Expect(issue.severity != "error", "fully configured upload has no errors");
    }
    config.depots.push_back({"1234561", "dup", "client"});
    Expect(HasIssue(Validate(config, "build"), "depots", "error"), "duplicate depots are refused");
    config.depots.pop_back();
    config.depots.push_back({"1234560", "same as app", "client"});
    Expect(HasIssue(Validate(config, "build"), "depots", "error"), "a depot cannot be the AppID");
    config.depots.pop_back();

    // JSON round trip, partial changes, bad input.
    {
        Config again;
        juce::String error;
        Expect(FromJson(ToJson(config), again, error), "configuration round trips");
        Expect(again.appId == config.appId && again.depots.size() == 2 && again.depots[1].target == "server" && again.steamUser == "builder"
                   && again.mode == "production" && again.gamePort == 27640 && again.enabled,
               "round trip keeps every field");
        Config partial = again;
        Expect(FromJson(juce::JSON::parse(R"({"mode":"development"})"), partial, error) && partial.mode == "development" && partial.appId == again.appId,
               "a partial change keeps the rest");
        Expect(!FromJson(juce::JSON::parse(R"({"mode":"beta"})"), partial, error), "unknown mode refused");
        Expect(!FromJson(juce::JSON::parse(R"({"gamePort":70000})"), partial, error), "bad port refused");
        Expect(!FromJson(juce::JSON::parse(R"({"appId":-1})"), partial, error), "negative AppID refused");
        Expect(!FromJson(juce::var(7), partial, error), "non-object refused");
        const auto runtime = juce::JSON::toString(RuntimeJson(config), false);
        Expect(!runtime.contains("steamUser") && !runtime.contains("steamCmd") && !runtime.contains("depots") && !runtime.contains("sdkPath"),
               "the packaged runtime file carries no authoring or machine-specific data");
        Expect(config.RuntimeSettings().appId == 1234560 && config.RuntimeSettings().enabled, "runtime settings follow the configuration");
    }

    // Project files in a VFS: install, save, reload, idempotence, and that nothing secret is stored.
    {
        auto vfs = std::make_shared<ce::gamedata::MemoryGameDataVfs>();
        Project project(vfs, "engine/games/g1/code/");
        Expect(!project.Installed(), "not installed at first");
        Config loaded;
        std::string error;
        Expect(project.Load(loaded, error) && !loaded.enabled && loaded.mode == "development", "an untouched game loads defaults");
        Expect(project.Install(error), "install");
        Expect(project.Installed(), "installed after install");
        Expect(project.Install(error), "install is idempotent");
        Expect(project.Save(config, error), "save");
        Config reloaded;
        Expect(project.Load(reloaded, error) && reloaded.appId == config.appId && reloaded.steamCmdPath == config.steamCmdPath && reloaded.depots.size() == 2,
               "saved configuration reloads");
        std::string text;
        Expect(vfs->Read("engine/games/g1/code/plugins/steam.config.json", text) && text.find("builder") == std::string::npos,
               "the exported file has no account");
        Expect(vfs->Read("engine/games/g1/config/steam-tooling.json", text) && text.find("builder") != std::string::npos, "the tooling file has it");

        // The packaged plugin is discovered, passes the side and capability rules, and loads in the right place.
        ce::plugins::Catalog catalog;
        std::vector<std::string> names = vfs->List("engine/games/g1/code/");
        const bool found = catalog.Discover(names, "engine/games/g1/code/", [&](const std::string& path, std::string& out) { return vfs->Read(path, out); }, error);
        Expect(found, error.c_str());
        Expect(catalog.Find("steam") && catalog.Find("steam")->side == ce::plugins::Side::client, "client plugin discovered");
        Expect(catalog.Find("steam-server") && catalog.Find("steam-server")->side == ce::plugins::Side::server, "server plugin discovered");
        bool serverHasSteam = false, clientHasServerSteam = false;
        for (const auto* plugin : catalog.LoadOrder(true)) serverHasSteam |= plugin->name == "steam-server";
        for (const auto* plugin : catalog.LoadOrder(false)) clientHasServerSteam |= plugin->name == "steam-server";
        Expect(serverHasSteam && !clientHasServerSteam, "the server plugin loads only on a server");
        // A client plugin may read Steam identity but cannot reach the dedicated-server functions, and a server plugin cannot use the client lifecycle.
        Expect(ce::plugins::SideMayUse(ce::plugins::Side::client, "engine_steam_init"), "client may start Steam");
        Expect(ce::plugins::SideMayUse(ce::plugins::Side::client, "engine_steam_ticket_create"), "client may create a ticket");
        Expect(!ce::plugins::SideMayUse(ce::plugins::Side::client, "engine_steam_server_validate"), "client may not validate tickets");
        Expect(ce::plugins::SideMayUse(ce::plugins::Side::server, "engine_steam_server_validate"), "server validates tickets");
        Expect(!ce::plugins::SideMayUse(ce::plugins::Side::server, "engine_steam_init"), "server may not start the client API");
        Expect(ce::plugins::SideMayUse(ce::plugins::Side::server, "engine_steam_user_id") && ce::plugins::SideMayUse(ce::plugins::Side::shared, "engine_steam_user_name"),
               "identity reads are available to server and shared scripts");

        // The packaged config reaches a run time host, and a disabled game stays inert.
        Config runtimeConfig;
        Expect(LoadRuntimeConfig([&](const std::string& path, std::string& out) { return vfs->Read(path, out); }, "engine/games/g1/code/", runtimeConfig, error),
               "an enabled game's packaged configuration loads");
        Config off = config;
        off.enabled = false;
        Expect(project.Save(off, error), "save disabled");
        Expect(!LoadRuntimeConfig([&](const std::string& path, std::string& out) { return vfs->Read(path, out); }, "engine/games/g1/code/", runtimeConfig, error),
               "a game that did not enable Steam gets nothing");
    }

    // SteamPipe scripts.
    {
        const auto scripts = BuildPipeScripts(config, "D:\\build\\content", "D:\\build\\output");
        Expect(scripts.appBuild == "app_build_1234560.vdf" && scripts.files.size() == 3, "app and two depot scripts");
        const auto& app = scripts.files[0].second;
        Expect(app.find("\"AppID\" \"1234560\"") != std::string::npos && app.find("depot_build_1234561.vdf") != std::string::npos
                   && app.find("depot_build_1234562.vdf") != std::string::npos, "app script lists the depots");
        Expect(app.find("SetLive") == std::string::npos && app.find("setlive") == std::string::npos, "an upload never sets a branch live");
        Expect(scripts.files[1].second.find("client\\*") != std::string::npos && scripts.files[2].second.find("server\\*") != std::string::npos,
               "each depot ships its own package folder");
        Expect(VdfQuote("a\"b") == "\"a'b\"", "quotes cannot break a script");
    }

    // Credentials: round trip under DPAPI, absent from a plain read, cleared on request.
    {
        SecretStore store((work / "secrets").string());
        std::string error, value;
        Expect(!store.Has("g1", "webApiKey"), "no key at first");
        Expect(store.Set("g1", "webApiKey", "ABCDEF0123456789", error), error.c_str());
        Expect(store.Has("g1", "webApiKey") && store.Get("g1", "webApiKey", value) && value == "ABCDEF0123456789", "key round trips");
        std::string blob;
        {
            std::ifstream raw((work / "secrets" / "steam-g1-webApiKey.dat").string(), std::ios::binary);
            blob.assign((std::istreambuf_iterator<char>(raw)), std::istreambuf_iterator<char>());
        }
        Expect(blob.find("ABCDEF0123456789") == std::string::npos, "the stored file is not plain text");
        Expect(!store.Has("g2", "webApiKey"), "keys are per game");
        Expect(store.Clear("g1", "webApiKey") && !store.Has("g1", "webApiKey"), "key cleared");
    }

    // Run time with nothing available: a disabled plugin and a missing SDK both fail cleanly.
    {
        auto& runtime = Runtime::Instance();
        Settings settings;
        runtime.Configure(settings);   // not enabled
        Expect(!runtime.Init() && runtime.State() == "unavailable" && runtime.LastError().find("not enabled") != std::string::npos, "a game without the plugin never initializes");
        Expect(runtime.SteamId().empty() && !runtime.OwnsApp(480) && runtime.CreateTicket().empty(), "no identity before init");
        settings.enabled = true;
        settings.sdkPath = (work / "no-such-sdk").string();
        runtime.Configure(settings);
        Expect(!runtime.Init() && runtime.State() == "unavailable" && runtime.LastError().find("steam_api64.dll") != std::string::npos, "a missing SDK is reported, not fatal");
        Expect(!runtime.ServerInit(), "server API needs the SDK");
        Expect(runtime.ServerValidateTicket("76561198000000000", "00") == 99, "validation refuses when the server API is not ready");
        Expect(runtime.DrainEvents() == "[]", "no events");
        const auto json = juce::JSON::parse(juce::String(runtime.StatusJson()));
        Expect(json.isObject() && json.getProperty("state", {}).toString() == "unavailable" && !static_cast<bool>(json.getProperty("initialized", true)), "status is readable JSON");
        const auto detection = runtime.Detect();
        std::printf("Steam client installed=%d running=%d signedIn=%d\n", detection.clientInstalled, detection.clientRunning, detection.userSignedIn);
    }
    {
        std::vector<unsigned char> bytes;
        Expect(HexDecode("00ff7A", bytes) && bytes.size() == 3 && bytes[1] == 255 && HexEncode(bytes.data(), bytes.size()) == "00ff7a", "hex round trip");
        Expect(!HexDecode("abc", bytes) && !HexDecode("zz", bytes), "bad hex refused");
    }
    // Optional live check against the signed-in Steam client: DJEHUTI_STEAM_LIVE_SDK names the Steamworks SDK (its sdk folder,
    // redistributable_bin\win64, or steam_api64.dll). Development AppID 480 only; nothing is uploaded or changed.
    if (const char* liveSdk = std::getenv("DJEHUTI_STEAM_LIVE_SDK"); liveSdk != nullptr && *liveSdk != 0) {
        auto& runtime = Runtime::Instance();
        Settings settings;
        settings.enabled = true;
        settings.sdkPath = liveSdk;
        runtime.Configure(settings);
        const bool ready = runtime.Init();
        for (int i = 0; i < 20; ++i) runtime.Pump();
        std::printf("Steam live: init=%d state=%s app=%u loggedOn=%d steamIdPresent=%d personaPresent=%d owns480=%d error=%s\n",
                    ready, runtime.State().c_str(), runtime.AppId(), runtime.LoggedOn(), !runtime.SteamId().empty(),
                    !runtime.PersonaName().empty(), runtime.OwnsApp(480), runtime.LastError().c_str());
        Expect(ready && runtime.AppId() == 480 && runtime.LoggedOn() && !runtime.SteamId().empty(), "live Steamworks initializes as AppID 480 with the signed-in user");
        runtime.Shutdown();
    }
    // Test entitlement: configuration only, development only, refused in production.
    {
        const auto load = [](const std::string& json, Config& out, std::string& error) {
            return LoadRuntimeConfig([&json](const std::string&, std::string& text) { text = json; return true; }, "", out, error);
        };
        Config owned; std::string error;
        Expect(load(R"({"enabled":true,"mode":"development","testEntitlement":{"state":"owned","displayName":"Tester"}})", owned, error), "a development test entitlement loads");
        Expect(owned.test.state == "owned" && owned.RuntimeSettings().test.displayName == "Tester", "the test entitlement reaches the runtime settings");
        Expect(RuntimeJson(owned).getProperty("testEntitlement", {}).isObject(), "a development configuration packages its test entitlement");
        Config bad; error.clear();
        Expect(!load(R"({"enabled":true,"mode":"production","appId":1234,"testEntitlement":{"state":"owned"}})", bad, error) && !error.empty(), "production mode refuses a test entitlement");
        Config invalid; error.clear();
        Expect(!load(R"({"enabled":true,"testEntitlement":{"state":"maybe"}})", invalid, error), "an unknown test entitlement state is refused");
        Config forced = owned; forced.mode = "production"; forced.appId = 1234;
        Expect(HasIssue(Validate(forced, "launch"), "testEntitlement", "error"), "validation flags a test entitlement in production mode");
        Expect(!RuntimeSettings_HasTest(forced), "production settings never carry a test entitlement");
        Expect(RuntimeJson(forced).getProperty("testEntitlement", {}).isVoid(), "a production configuration never packages a test entitlement");

        const auto probe = [](const char* state) {
            // A host installs its bridge before the runtime is configured; the choice must follow the later configuration.
            auto bridge = MakeSteamBridge();
            Settings settings; settings.enabled = true; settings.appId = 480;
            settings.test.state = state;
            Runtime::Instance().Configure(settings);
            bridge->Init();
            struct R { bool logged, owns; std::string st; } r{bridge->LoggedOn(), bridge->OwnsApp(480), bridge->State()};
            return r;
        };
        const auto o = probe("owned");
        Expect(o.logged && o.owns && o.st == "ready", "owned test entitlement: signed in and owns the game");
        const auto u = probe("unowned");
        Expect(u.logged && !u.owns && u.st == "ready", "unowned test entitlement: signed in without the game");
        const auto n = probe("unavailable");
        Expect(!n.logged && !n.owns && n.st == "unavailable", "unavailable test entitlement: Steam not available");
        {
            // The client plugin's bridge starts the session; the server plugins in the same process read it through their own bridge.
            Settings settings; settings.enabled = true; settings.appId = 480; settings.test.state = "owned";
            Runtime::Instance().Configure(settings);
            auto client = MakeSteamBridge();
            auto server = MakeSteamBridge();
            client->Shutdown();
            Expect(!server->LoggedOn(), "a test session is not signed in before the client starts it");
            client->Init();
            Expect(server->LoggedOn() && server->OwnsApp(480), "a second bridge in the process sees the client's test session");
            // A server plugin starting and then ending its own use (a world stopping, a scene changing) must not end the client's.
            server->Init();
            server->Shutdown();
            Expect(client->LoggedOn() && server->LoggedOn(), "one bridge ending its use leaves the session to the other");
            client->Shutdown();
            Expect(!server->LoggedOn(), "the session ends when the last bridge ends its use");
        }
    }
    std::printf("Steam integration smoke passed.\n");
    return 0;
}
