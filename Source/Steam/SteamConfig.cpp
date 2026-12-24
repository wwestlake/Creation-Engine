#include "SteamConfig.h"

#include <algorithm>
#include <cctype>
#include <set>

namespace ce::steam
{
namespace
{
juce::var Obj() { return juce::var(new juce::DynamicObject()); }
void Set(juce::var& object, const char* key, const juce::var& value) { object.getDynamicObject()->setProperty(key, value); }
juce::var Get(const juce::var& object, const char* key) { return object.isObject() ? object.getProperty(key, juce::var()) : juce::var(); }
std::string Text(const juce::var& value, const std::string& fallback = {}) { return value.isVoid() ? fallback : value.toString().toStdString(); }
std::int64_t Number(const juce::var& value, std::int64_t fallback) { return value.isVoid() ? fallback : static_cast<std::int64_t>(value); }

bool Digits(const std::string& value) { return !value.empty() && value.size() <= 10 && std::all_of(value.begin(), value.end(), [](unsigned char c) { return std::isdigit(c) != 0; }); }
bool HasQuote(const std::string& value) { return value.find('"') != std::string::npos; }

void Merge(juce::var& target, const juce::var& source)
{
    if (const auto* object = source.getDynamicObject())
        for (const auto& property : object->getProperties()) Set(target, property.name.toString().toRawUTF8(), property.value);
}

const char* const kPluginClient = R"(// Steam client integration (Djehuti Engine Steam plugin). Starts Steamworks for the player and keeps its callbacks running.
// The identity, ownership and ticket functions (engine_steam_user_id, engine_steam_ticket_create, ...) are available to the game
// directly; this plugin only owns the lifecycle. Steam stays optional: with no Steam client the game runs and engine_steam_state()
// reports why.
extern fn engine_steam_init() -> bool;
extern fn engine_steam_pump() -> i64;
extern fn engine_steam_shutdown() -> i64;

pub fn on_client_baseline(tick: i64) -> i64 = {
    let started = engine_steam_init();
    tick
}

pub fn on_client_frame(tick: i64) -> i64 = {
    engine_steam_pump();
    let retried = if (tick % 300 == 0) { engine_steam_init() } else { false };
    tick
}

pub fn on_unload() -> i64 = {
    engine_steam_shutdown()
}
)";

const char* const kPluginServer = R"(// Steam dedicated server integration (Djehuti Engine Steam plugin). Starts the Steam game server interface so the server can
// validate players' session tickets with engine_steam_server_validate. Direct and LAN connections keep working: nothing here
// requires players to come through Steam. A process that is not a dedicated server (or that already runs the Steam client API)
// is left alone: engine_steam_server_init reports false.
extern fn engine_steam_server_init() -> bool;
extern fn engine_steam_server_pump() -> i64;
extern fn engine_steam_server_shutdown() -> i64;

pub fn on_world_started(tick: i64) -> i64 = {
    let started = engine_steam_server_init();
    tick
}

pub fn on_tick(tick: i64) -> i64 = {
    engine_steam_server_pump()
}

pub fn on_unload() -> i64 = {
    engine_steam_server_shutdown()
}
)";

const char* const kDescriptorClient =
    R"({"name":"steam","version":"1.0.0","side":"client","module":"steam.frust","requires":[],"capabilities":["engine_steam_init","engine_steam_pump","engine_steam_shutdown"]})";
const char* const kDescriptorServer =
    R"({"name":"steam-server","version":"1.0.0","side":"server","module":"steam-server.frust","requires":[],"capabilities":["engine_steam_server_init","engine_steam_server_pump","engine_steam_server_shutdown"]})";
} // namespace

Settings Config::RuntimeSettings() const
{
    Settings settings;
    settings.enabled = enabled;
    settings.mode = mode;
    settings.appId = EffectiveAppId();
    settings.serverAppId = EffectiveServerAppId();
    settings.sdkPath = sdkPath;
    settings.gamePort = gamePort;
    settings.queryPort = queryPort;
    settings.serverVersion = serverVersion;
    if (!Production()) settings.test = test;
    return settings;
}

std::vector<Issue> Validate(const Config& c, const std::string& action)
{
    std::vector<Issue> issues;
    const auto add = [&](const char* field, const char* severity, std::string message) { issues.push_back({field, severity, std::move(message)}); };
    if (c.mode != "development" && c.mode != "production") add("mode", "error", "Mode must be development or production.");
    if (!c.enabled) add("enabled", "error", "The Steam plugin is not enabled for this game (enable it first).");
    if (c.Production()) {
        if (c.appId == 0) add("appId", "error", "Production mode needs the game's Steam AppID from Steamworks (partner.steamgames.com).");
    } else {
        add("mode", "info", "Development mode uses Valve's test application 480 (Spacewar); no AppID or publisher key is needed.");
    }
    if (c.Production() && c.test.Active()) add("testEntitlement", "error", "A test entitlement is for development only and is refused in production mode.");
    if (c.gamePort == 0 || c.queryPort == 0 || c.gamePort == c.queryPort) add("gamePort", "error", "Server game and query ports must be non-zero and different.");
    if (c.sdkPath.empty()) add("sdkPath", "warning", "Steamworks SDK location is not set; the game looks for steam_api64.dll beside its executable.");
    if (HasQuote(c.sdkPath) || HasQuote(c.steamCmdPath) || HasQuote(c.buildOutput) || HasQuote(c.buildDescription))
        add("paths", "error", "Paths and the build description cannot contain double quotes.");
    if (action == "build" || action == "upload") {
        if (!c.Production()) add("mode", "error", "A Steam build needs production mode and the game's own AppID.");
        if (c.appId == 0) add("appId", "error", "Set the game's AppID.");
        if (c.depots.empty()) add("depots", "error", "Add at least one depot (its ID comes from Steamworks).");
        std::set<std::string> seen;
        for (const auto& depot : c.depots) {
            if (!Digits(depot.id)) add("depots", "error", "Depot ID '" + depot.id + "' must be a number.");
            else if (!seen.insert(depot.id).second) add("depots", "error", "Depot ID " + depot.id + " is listed twice.");
            if (depot.target != "client" && depot.target != "server") add("depots", "error", "Depot " + depot.id + " target must be client or server.");
            if (Digits(depot.id) && std::stoull(depot.id) == c.appId) add("depots", "error", "A depot ID cannot equal the AppID.");
        }
    }
    if (action == "upload") {
        if (c.steamCmdPath.empty()) add("steamCmdPath", "error", "Set the SteamCMD location (steamcmd.exe from Valve's SteamCMD download).");
        if (c.steamUser.empty()) add("steamUser", "error", "Set the Steam account that has build upload rights for this app. Its password is never stored.");
    }
    return issues;
}

juce::var RuntimeJson(const Config& c)
{
    auto json = Obj();
    Set(json, "format", 1);
    Set(json, "enabled", c.enabled);
    Set(json, "mode", juce::String(c.mode));
    Set(json, "appId", static_cast<int>(c.appId));
    Set(json, "serverAppId", static_cast<int>(c.serverAppId));
    Set(json, "gamePort", static_cast<int>(c.gamePort));
    Set(json, "queryPort", static_cast<int>(c.queryPort));
    Set(json, "serverVersion", juce::String(c.serverVersion));
    if (!c.Production() && c.test.Active()) {
        auto test = Obj();
        Set(test, "state", juce::String(c.test.state));
        Set(test, "steamId", juce::String(c.test.steamId));
        Set(test, "displayName", juce::String(c.test.displayName));
        Set(json, "testEntitlement", test);
    }
    return json;
}

juce::var ToolingJson(const Config& c)
{
    auto json = Obj();
    Set(json, "format", 1);
    Set(json, "sdkPath", juce::String(c.sdkPath));
    Set(json, "steamCmdPath", juce::String(c.steamCmdPath));
    Set(json, "steamUser", juce::String(c.steamUser));
    Set(json, "buildOutput", juce::String(c.buildOutput));
    Set(json, "buildDescription", juce::String(c.buildDescription));
    Set(json, "exportProfile", juce::String(c.exportProfile));
    juce::Array<juce::var> depots;
    for (const auto& depot : c.depots) {
        auto item = Obj();
        Set(item, "id", juce::String(depot.id));
        Set(item, "name", juce::String(depot.name));
        Set(item, "target", juce::String(depot.target));
        depots.add(item);
    }
    Set(json, "depots", depots);
    return json;
}

juce::var ToJson(const Config& c)
{
    auto json = RuntimeJson(c);
    Merge(json, ToolingJson(c));
    Set(json, "effectiveAppId", static_cast<int>(c.EffectiveAppId()));
    return json;
}

bool FromJson(const juce::var& json, Config& c, juce::String& error)
{
    if (!json.isObject()) { error = "The Steam configuration must be a JSON object."; return false; }
    const auto mode = Text(Get(json, "mode"), c.mode);
    if (mode != "development" && mode != "production") { error = "mode must be development or production."; return false; }
    c.mode = mode;
    if (const auto v = Get(json, "enabled"); !v.isVoid()) c.enabled = static_cast<bool>(v);
    const auto port = [&](const char* key, std::uint16_t& target) {
        const auto v = Get(json, key);
        if (v.isVoid()) return true;
        const auto n = Number(v, -1);
        if (n < 1 || n > 65535) { error = juce::String(key) + " must be 1 to 65535."; return false; }
        target = static_cast<std::uint16_t>(n);
        return true;
    };
    const auto id = [&](const char* key, std::uint32_t& target) {
        const auto v = Get(json, key);
        if (v.isVoid()) return true;
        const auto n = Number(v, -1);
        if (n < 0 || n > 0xffffffffLL) { error = juce::String(key) + " must be a Steam AppID (a non-negative number)."; return false; }
        target = static_cast<std::uint32_t>(n);
        return true;
    };
    if (!id("appId", c.appId) || !id("serverAppId", c.serverAppId) || !port("gamePort", c.gamePort) || !port("queryPort", c.queryPort)) return false;
    c.serverVersion = Text(Get(json, "serverVersion"), c.serverVersion);
    if (const auto t = Get(json, "testEntitlement"); !t.isVoid()) {
        if (!t.isObject()) { error = "testEntitlement must be an object."; return false; }
        const auto state = Text(Get(t, "state"), "");
        if (!state.empty() && state != "owned" && state != "unowned" && state != "unavailable") {
            error = "testEntitlement.state must be owned, unowned or unavailable.";
            return false;
        }
        if (!state.empty() && c.Production()) {
            error = "testEntitlement is refused in production mode.";
            return false;
        }
        c.test.state = state;
        c.test.steamId = Text(Get(t, "steamId"), c.test.steamId);
        c.test.displayName = Text(Get(t, "displayName"), c.test.displayName);
    }
    c.sdkPath = Text(Get(json, "sdkPath"), c.sdkPath);
    c.steamCmdPath = Text(Get(json, "steamCmdPath"), c.steamCmdPath);
    c.steamUser = Text(Get(json, "steamUser"), c.steamUser);
    c.buildOutput = Text(Get(json, "buildOutput"), c.buildOutput);
    c.buildDescription = Text(Get(json, "buildDescription"), c.buildDescription);
    c.exportProfile = Text(Get(json, "exportProfile"), c.exportProfile);
    if (const auto* list = Get(json, "depots").getArray()) {
        c.depots.clear();
        for (const auto& item : *list) {
            Depot depot;
            depot.id = Text(Get(item, "id"));
            depot.name = Text(Get(item, "name"));
            depot.target = Text(Get(item, "target"), "client");
            c.depots.push_back(std::move(depot));
        }
    }
    return true;
}

std::string GameRootOf(const std::string& codeRoot)
{
    // "engine/games/<id>/code/" -> "engine/games/<id>/"
    auto root = codeRoot;
    if (!root.empty() && root.back() == '/') root.pop_back();
    const auto slash = root.find_last_of('/');
    return slash == std::string::npos ? std::string() : root.substr(0, slash + 1);
}

std::string RuntimeConfigPath(const std::string& codeRoot) { return codeRoot + "plugins/steam.config.json"; }
std::string ToolingConfigPath(const std::string& gameRoot) { return gameRoot + "config/steam-tooling.json"; }

std::vector<std::pair<std::string, std::string>> PluginFiles()
{
    return {{"steam.plugin.json", kDescriptorClient},
            {"steam.frust", kPluginClient},
            {"steam-server.plugin.json", kDescriptorServer},
            {"steam-server.frust", kPluginServer}};
}

std::vector<std::string> PluginFileNames()
{
    std::vector<std::string> names;
    for (const auto& file : PluginFiles()) names.push_back(file.first);
    names.push_back("steam.config.json");
    return names;
}

std::string VdfQuote(const std::string& value)
{
    std::string out = "\"";
    for (const char c : value) out += (c == '"' ? '\'' : c);
    return out + "\"";
}

PipeScripts BuildPipeScripts(const Config& c, const std::string& contentRoot, const std::string& outputDirectory)
{
    PipeScripts scripts;
    const auto app = std::to_string(c.appId);
    scripts.appBuild = "app_build_" + app + ".vdf";
    std::string text = "\"AppBuild\"\n{\n";
    text += "\t\"AppID\" " + VdfQuote(app) + "\n";
    text += "\t\"Desc\" " + VdfQuote(c.buildDescription.empty() ? "Djehuti Engine build" : c.buildDescription) + "\n";
    // No \"SetLive\" key: an upload never publishes a build; choosing a branch is done by hand in Steamworks.
    text += "\t\"BuildOutput\" " + VdfQuote(outputDirectory) + "\n";
    text += "\t\"ContentRoot\" " + VdfQuote(contentRoot) + "\n";
    text += "\t\"Depots\"\n\t{\n";
    for (const auto& depot : c.depots) text += "\t\t" + VdfQuote(depot.id) + " " + VdfQuote("depot_build_" + depot.id + ".vdf") + "\n";
    text += "\t}\n}\n";
    scripts.files.emplace_back(scripts.appBuild, text);
    for (const auto& depot : c.depots) {
        std::string depotText = "\"DepotBuildConfig\"\n{\n";
        depotText += "\t\"DepotID\" " + VdfQuote(depot.id) + "\n";
        depotText += "\t\"FileMapping\"\n\t{\n";
        depotText += "\t\t\"LocalPath\" " + VdfQuote(depot.target + "\\*") + "\n";
        depotText += "\t\t\"DepotPath\" \".\"\n";
        depotText += "\t\t\"recursive\" \"1\"\n";
        depotText += "\t}\n}\n";
        scripts.files.emplace_back("depot_build_" + depot.id + ".vdf", depotText);
    }
    return scripts;
}
bool LoadRuntimeConfig(const ReadText& read, const std::string& codeRoot, Config& config, std::string& error)
{
    std::string text;
    if (!read || !read(RuntimeConfigPath(codeRoot), text)) return false;
    juce::String message;
    if (!FromJson(juce::JSON::parse(juce::String(text)), config, message)) { error = message.toStdString(); return false; }
    return config.enabled;
}

} // namespace ce::steam
