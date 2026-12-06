#include "EditorSteamService.h"

#include "Deployment/ExportProfile.h"
#include "Runtime/GameDataRuntime.h"
#include "Steam/SteamProject.h"
#include "Steam/SteamRuntime.h"

#include <algorithm>
#include <chrono>
#include <fstream>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

namespace ce::steam
{
namespace
{
using juce::String;

std::vector<Issue> Validate_(const Config& config, const std::string& action) { return ce::steam::Validate(config, action); }

juce::var Obj() { return juce::var(new juce::DynamicObject()); }
void Set(juce::var& object, const char* key, const juce::var& value) { object.getDynamicObject()->setProperty(key, value); }
juce::var Arg(const juce::var& object, const char* key) { return object.isObject() ? object.getProperty(key, juce::var()) : juce::var(); }

juce::var IssuesJson(const std::vector<Issue>& issues)
{
    juce::Array<juce::var> list;
    for (const auto& issue : issues) {
        auto item = Obj();
        Set(item, "field", String(issue.field));
        Set(item, "severity", String(issue.severity));
        Set(item, "message", String(issue.message));
        list.add(item);
    }
    return list;
}

bool HasErrors(const std::vector<Issue>& issues)
{
    return std::any_of(issues.begin(), issues.end(), [](const Issue& issue) { return issue.severity == "error"; });
}

std::string FirstErrors(const std::vector<Issue>& issues)
{
    std::string text;
    for (const auto& issue : issues)
        if (issue.severity == "error") text += (text.empty() ? "" : " ") + issue.message;
    return text;
}

juce::var DetectionJson(const Detection& d)
{
    auto json = Obj();
    Set(json, "clientInstalled", d.clientInstalled);
    Set(json, "clientRunning", d.clientRunning);
    Set(json, "userSignedIn", d.userSignedIn);
    Set(json, "clientPath", String(d.clientPath));
    Set(json, "sdkDll", String(d.dllPath));
    Set(json, "sdkProblem", String(d.dllProblem));
    return json;
}

String Stamp()
{
    return juce::Time::getCurrentTime().formatted("%Y%m%d-%H%M%S");
}

// Reads at most `limit` bytes from the end of a text file.
String Tail(const juce::File& file, int limit = 4000)
{
    if (!file.existsAsFile()) return {};
    const auto text = file.loadFileAsString();
    return text.length() > limit ? text.substring(text.length() - limit) : text;
}

#ifdef _WIN32
// Starts a program in its own console window so the person can answer prompts (password, Steam Guard). Returns a process
// handle, or nullptr.
void* StartInConsole(const String& commandLine, const String& workingDirectory)
{
    STARTUPINFOW startup{};
    startup.cb = sizeof startup;
    PROCESS_INFORMATION info{};
    std::wstring command = commandLine.toWideCharPointer();
    if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NEW_CONSOLE, nullptr,
                        workingDirectory.isEmpty() ? nullptr : workingDirectory.toWideCharPointer(), &startup, &info))
        return nullptr;
    CloseHandle(info.hThread);
    return info.hProcess;
}
#endif
} // namespace

EditorSteamService::EditorSteamService(Environment environment)
    : environment_(std::move(environment)), secrets_(environment_.secretsDirectory.getFullPathName().toStdString())
{
}

EditorSteamService::~EditorSteamService()
{
    std::lock_guard lock(mutex_);
    for (auto& op : operations_) op->cancel = true;
    for (auto& op : operations_)
        if (op->worker.joinable()) op->worker.join();
}

std::shared_ptr<gamedata::GameDataVfs> EditorSteamService::Vfs(const Game& game) const
{
    return std::make_shared<runtime::ProjectGameDataVfs>(game.session);
}

juce::File EditorSteamService::GameWork(const Game& game) const
{
    return environment_.workRoot.getChildFile("Steam").getChildFile(game.game.id);
}

bool EditorSteamService::LoadConfig(const Game& game, Config& config, std::string& error) const
{
    steam::Project project(Vfs(game), game.game.codeRoot().toStdString());
    return project.Load(config, error);
}

juce::var EditorSteamService::Status()
{
    auto status = Obj();
    const auto game = environment_.current();
    Set(status, "open", game.valid());
    if (!game.valid()) {
        Set(status, "detection", DetectionJson(Runtime::Instance().Detect()));
        Set(status, "message", "Open a game in the editor to configure Steam for it.");
        return status;
    }
    Config config;
    std::string error;
    steam::Project project(Vfs(game), game.game.codeRoot().toStdString());
    if (!project.Load(config, error)) {
        Set(status, "error", String(error));
        return status;
    }
    auto gameJson = Obj();
    Set(gameJson, "id", game.game.id);
    Set(gameJson, "name", game.game.name);
    Set(gameJson, "codeRoot", game.game.codeRoot());
    Set(status, "game", gameJson);
    auto plugin = Obj();
    Set(plugin, "installed", project.Installed());
    Set(plugin, "enabled", config.enabled);
    Set(plugin, "files", [] { juce::Array<juce::var> names; for (const auto& name : PluginFileNames()) names.add(String(name)); return juce::var(names); }());
    Set(status, "plugin", plugin);
    Set(status, "config", ToJson(config));
    auto issues = Obj();
    for (const char* action : {"launch", "build", "upload"}) Set(issues, action, IssuesJson(Validate_(config, action)));
    Set(status, "issues", issues);
    Set(status, "detection", DetectionJson(Runtime::Instance().Detect(config.sdkPath)));
    auto steamCmd = Obj();
    Set(steamCmd, "path", String(config.steamCmdPath));
    Set(steamCmd, "found", !config.steamCmdPath.empty() && juce::File(String(config.steamCmdPath)).existsAsFile());
    Set(status, "steamCmd", steamCmd);
    auto secrets = Obj();
    Set(secrets, "webApiKey", secrets_.Has(game.game.id.toStdString(), "webApiKey"));
    Set(status, "secrets", secrets);
    juce::Array<juce::var> recent;
    {
        std::lock_guard lock(mutex_);
        for (const auto& op : operations_) recent.add(Describe(*op, false));
    }
    Set(status, "operations", recent);
    return status;
}

bool EditorSteamService::SetConfig(const juce::var& changes, juce::var& result, std::string& error)
{
    const auto game = environment_.current();
    if (!game.valid()) { error = "No game is open."; return false; }
    Config config;
    steam::Project project(Vfs(game), game.game.codeRoot().toStdString());
    if (!project.Load(config, error)) return false;
    juce::String message;
    if (!FromJson(changes, config, message)) { error = message.toStdString(); return false; }
    if (!project.Save(config, error)) return false;
    result = ToJson(config);
    auto wrapper = Obj();
    Set(wrapper, "config", result);
    auto issues = Obj();
    for (const char* action : {"launch", "build", "upload"}) Set(issues, action, IssuesJson(Validate_(config, action)));
    Set(wrapper, "issues", issues);
    result = wrapper;
    return true;
}

bool EditorSteamService::EnablePlugin(bool enabled, const std::string& mode, juce::var& result, std::string& error)
{
    const auto game = environment_.current();
    if (!game.valid()) { error = "No game is open."; return false; }
    if (!mode.empty() && mode != "development" && mode != "production") { error = "mode must be development or production."; return false; }
    Config config;
    steam::Project project(Vfs(game), game.game.codeRoot().toStdString());
    if (!project.Load(config, error)) return false;
    if (!project.Install(error)) return false;
    config.enabled = enabled;
    if (!mode.empty()) config.mode = mode;
    if (!project.Save(config, error)) return false;
    result = Status();
    return true;
}

bool EditorSteamService::SetSecret(const std::string& name, const std::string& value, std::string& error)
{
    const auto game = environment_.current();
    if (!game.valid()) { error = "No game is open."; return false; }
    if (name != "webApiKey") { error = "Unknown credential."; return false; }
    return secrets_.Set(game.game.id.toStdString(), name, value, error);
}

bool EditorSteamService::ClearSecret(const std::string& name, std::string& error)
{
    const auto game = environment_.current();
    if (!game.valid()) { error = "No game is open."; return false; }
    if (name != "webApiKey") { error = "Unknown credential."; return false; }
    secrets_.Clear(game.game.id.toStdString(), name);
    return true;
}

juce::var EditorSteamService::Validate(const std::string& action)
{
    auto result = Obj();
    const auto game = environment_.current();
    if (!game.valid()) {
        Set(result, "ok", false);
        Set(result, "issues", IssuesJson({{"game", "error", "No game is open."}}));
        return result;
    }
    Config config;
    std::string error;
    if (!LoadConfig(game, config, error)) {
        Set(result, "ok", false);
        Set(result, "issues", IssuesJson({{"config", "error", error}}));
        return result;
    }
    const auto issues = Validate_(config, action);
    Set(result, "ok", !HasErrors(issues));
    Set(result, "issues", IssuesJson(issues));
    return result;
}

bool EditorSteamService::Start(const std::string& kind, const juce::var& arguments, juce::var& operation, std::string& error)
{
    if (kind != "launch" && kind != "prepare" && kind != "upload") { error = "Unknown operation."; return false; }
    const auto game = environment_.current();
    if (!game.valid()) { error = "No game is open."; return false; }
    Config config;
    if (!LoadConfig(game, config, error)) return false;
    const auto issues = Validate_(config, kind == "launch" ? "launch" : kind == "prepare" ? "build" : "upload");
    if (HasErrors(issues)) { error = FirstErrors(issues); return false; }
    std::lock_guard lock(mutex_);
    for (const auto& op : operations_)
        if (op->state == "queued" || op->state == "running") { error = "Another Steam operation is running (" + op->kind + ")."; return false; }
    while (operations_.size() >= 12) {
        if (operations_.front()->worker.joinable()) operations_.front()->worker.join();
        operations_.pop_front();
    }
    auto op = std::make_unique<Op>();
    op->id = "op" + std::to_string(++counter_) + "-" + Stamp().toStdString();
    op->kind = kind;
    op->started = juce::Time::currentTimeMillis();
    auto* raw = op.get();
    operations_.push_back(std::move(op));
    raw->state = "running";
    raw->worker = std::jthread([this, raw, game, config, arguments] { Run(*raw, game, config, arguments); });
    operation = Describe(*raw, false);
    return true;
}

juce::var EditorSteamService::Operation(const std::string& id)
{
    std::lock_guard lock(mutex_);
    if (id.empty()) {
        juce::Array<juce::var> list;
        for (const auto& op : operations_) list.add(Describe(*op, false));
        auto result = Obj();
        Set(result, "operations", list);
        return result;
    }
    for (const auto& op : operations_)
        if (op->id == id) return Describe(*op, true);
    auto missing = Obj();
    Set(missing, "id", String(id));
    Set(missing, "state", "unknown");
    Set(missing, "error", "No such operation (operations are kept for this editor session).");
    return missing;
}

bool EditorSteamService::Cancel(const std::string& id, std::string& error)
{
    std::lock_guard lock(mutex_);
    for (auto& op : operations_)
        if (op->id == id) {
            if (op->state == "running" || op->state == "queued") op->cancel = true;
            return true;
        }
    error = "No such operation.";
    return false;
}

juce::var EditorSteamService::Describe(const Op& op, bool full) const
{
    auto json = Obj();
    Set(json, "id", String(op.id));
    Set(json, "kind", String(op.kind));
    Set(json, "state", String(op.state));
    Set(json, "startedMs", op.started);
    if (op.finished != 0) Set(json, "durationMs", op.finished - op.started);
    if (!op.error.empty()) Set(json, "error", String(op.error));
    if (!op.lines.empty()) Set(json, "lastLine", String(op.lines.back()));
    if (full) {
        juce::Array<juce::var> lines;
        for (const auto& line : op.lines) lines.add(String(line));
        Set(json, "log", lines);
        if (!op.result.isVoid()) Set(json, "result", op.result);
    }
    return json;
}

void EditorSteamService::Log(Op& op, const std::string& line)
{
    std::lock_guard lock(mutex_);
    op.lines.push_back(line);
    if (op.lines.size() > 400) op.lines.erase(op.lines.begin(), op.lines.begin() + 100);
}

void EditorSteamService::Finish(Op& op, const char* state, const std::string& error, juce::var result)
{
    {
        std::lock_guard lock(mutex_);
        op.state = state;
        op.error = error;
        op.result = std::move(result);
        op.finished = juce::Time::currentTimeMillis();
    }
}

namespace
{
using deployment::Profile;

bool ChooseProfile(const EditorSteamService::Game& game, const Config& config, const juce::var& arguments, const char* target,
                   const char* configuration, Profile& profile, String& error)
{
    std::vector<Profile> profiles;
    if (!deployment::LoadProfiles(game.session, game.game, profiles, error)) return false;
    const auto wanted = Arg(arguments, "profile").toString().isNotEmpty() ? Arg(arguments, "profile").toString() : String(config.exportProfile);
    bool found = false;
    if (wanted.isNotEmpty()) {
        for (const auto& candidate : profiles)
            if (candidate.id == wanted) { profile = candidate; found = true; break; }
        if (!found) { error = "The export profile '" + wanted + "' does not exist for this game."; return false; }
        return true;
    }
    // No saved choice: a profile made for Steam from the game's defaults.
    profile = deployment::DefaultProfile(game.game);
    profile.id = "steam";
    profile.target = target;
    profile.configuration = configuration;
    return true;
}

bool Export(EditorSteamService::Game game, Profile profile, const juce::File& output, juce::var& result, String& error,
            const deployment::Progress& progress)
{
    deployment::ExportRequest request;
    request.project = game.session;
    request.game = game.game;
    request.profile = std::move(profile);
    request.output = output;
    return deployment::ExportGame(request, false, result, error, progress);
}

bool CopyRuntimeDll(const Detection& detection, const juce::File& folder)
{
    if (detection.dllPath.empty()) return false;
    return juce::File(String::fromUTF8(detection.dllPath.c_str())).copyFileTo(folder.getChildFile("steam_api64.dll"));
}
} // namespace

void EditorSteamService::Run(Op& op, Game game, Config config, juce::var arguments)
{
    const auto fail = [&](const std::string& message) { Finish(op, "failed", message, {}); };
    const auto progress = [&](const String& line) { Log(op, line.toStdString()); };
    const auto work = GameWork(game);
    const auto logFile = work.getChildFile("logs").getChildFile(String(op.id) + ".log");
    logFile.getParentDirectory().createDirectory();
    const auto saveLog = [&] {
        std::string text;
        {
            std::lock_guard lock(mutex_);
            for (const auto& line : op.lines) text += line + "\n";
        }
        std::ofstream(logFile.getFullPathName().toStdString(), std::ios::binary | std::ios::trunc) << text;
    };
    const struct Guard { std::function<void()> f; ~Guard() { f(); } } guard{saveLog};

    String error;
    const auto detection = Runtime::Instance().Detect(config.sdkPath);

    if (op.kind == "launch") {
        const bool vr = static_cast<bool>(Arg(arguments, "vr"));
        const bool closeAfter = static_cast<bool>(Arg(arguments, "closeAfter"));
        Profile profile;
        if (!ChooseProfile(game, config, arguments, vr ? "desktop-vr" : "desktop", "Debug", profile, error)) return fail(error.toStdString());
        if (!profile.client()) return fail("The export profile has no client; choose a desktop, vr, desktop-vr or combined profile.");
        const auto output = work.getChildFile("launch").getChildFile(Stamp());
        progress("Exporting the game to " + output.getFullPathName());
        juce::var exported;
        if (!Export(game, profile, output, exported, error, progress)) return fail(error.toStdString());
        if (op.cancel) return Finish(op, "cancelled", "", {});
        const auto client = output.getChildFile("client");
        const auto appId = std::to_string(config.EffectiveAppId());
        client.getChildFile("steam_appid.txt").replaceWithText(String(appId));
        const bool dll = CopyRuntimeDll(detection, client);
        progress(dll ? "Copied steam_api64.dll beside the player." : "steam_api64.dll was not found; Steam will report itself unavailable. " + String(detection.dllProblem));
        if (!detection.clientRunning) progress("The Steam client is not running; the game will start and report Steam unavailable.");
        const auto data = output.getChildFile("data");
        data.createDirectory();
        const auto statusFile = data.getChildFile("steam-status.json");
        statusFile.deleteFile();
        auto child = std::make_unique<juce::ChildProcess>();
        juce::StringArray command{client.getChildFile("DjehutiGamePlayer.exe").getFullPathName(), "--play", "--data-dir", data.getFullPathName()};
        if (vr) command.add("--vr");
        if (!child->start(command, 0)) return fail("The game could not be started.");
        progress("Started the game; waiting for Steamworks to report.");
        juce::var status;
        const auto deadline = juce::Time::getMillisecondCounter() + 90000;
        while (juce::Time::getMillisecondCounter() < deadline && !op.cancel) {
            if (statusFile.existsAsFile()) { status = juce::JSON::parse(statusFile.loadFileAsString()); if (status.isObject()) break; }
            if (!child->isRunning()) break;
            juce::Thread::sleep(250);
        }
        auto result = Obj();
        Set(result, "output", output.getFullPathName());
        Set(result, "steamApiDll", dll);
        Set(result, "appIdFile", String(appId));
        Set(result, "steam", status);
        if (!status.isObject()) {
            const auto exited = !child->isRunning();
            if (closeAfter || exited) child->kill();
            if (!exited && !closeAfter) { std::lock_guard lock(mutex_); children_.push_back(std::move(child)); }
            return Finish(op, op.cancel ? "cancelled" : "failed",
                          exited ? "The game exited before reporting Steam status." : "The game did not report Steam status within 90 seconds.", result);
        }
        Set(result, "running", child->isRunning());
        const bool ready = status.getProperty("state", {}).toString() == "ready";
        if (closeAfter) child->kill();
        else if (child->isRunning()) { std::lock_guard lock(mutex_); children_.push_back(std::move(child)); }
        progress(ready ? "Steamworks initialized: " + status.getProperty("displayName", {}).toString() + " (" + status.getProperty("steamId", {}).toString() + ")"
                       : "Steamworks did not initialize: " + status.getProperty("error", {}).toString());
        return Finish(op, ready ? "succeeded" : "failed", ready ? "" : status.getProperty("error", {}).toString().toStdString(), result);
    }

    // prepare and upload: a production export plus SteamPipe scripts.
    Profile profile;
    if (!ChooseProfile(game, config, arguments, "combined", "Release", profile, error)) return fail(error.toStdString());
    const bool wantsServer = std::any_of(config.depots.begin(), config.depots.end(), [](const Depot& d) { return d.target == "server"; });
    const bool wantsClient = std::any_of(config.depots.begin(), config.depots.end(), [](const Depot& d) { return d.target == "client"; });
    if ((wantsServer && !profile.server()) || (wantsClient && !profile.client()))
        return fail("The export profile '" + profile.id.toStdString() + "' (" + profile.target.toStdString() + ") does not provide every depot target; use target combined.");
    const auto build = work.getChildFile("build");
    const auto content = build.getChildFile("content");
    const auto scripts = build.getChildFile("scripts");
    const auto outputDirectory = config.buildOutput.empty() ? build.getChildFile("output") : juce::File(String(config.buildOutput));
    if (content.exists() && !content.deleteRecursively()) return fail("Could not clear the previous build content folder.");
    scripts.createDirectory();
    outputDirectory.createDirectory();
    progress("Exporting the production package to " + content.getFullPathName());
    juce::var exported;
    if (!Export(game, profile, content, exported, error, progress)) return fail(error.toStdString());
    if (op.cancel) return Finish(op, "cancelled", "", {});
    // The package must carry the Steam runtime library; no steam_appid.txt: Steam supplies the identity when it starts the game.
    for (const char* role : {"client", "server"}) {
        const auto folder = content.getChildFile(role);
        if (!folder.isDirectory()) continue;
        if (!CopyRuntimeDll(detection, folder)) return fail("steam_api64.dll was not found (" + detection.dllProblem + "). Set the Steamworks SDK location.");
        folder.getChildFile("steam_appid.txt").deleteFile();
    }
    const auto pipe = BuildPipeScripts(config, content.getFullPathName().toStdString(), outputDirectory.getFullPathName().toStdString());
    auto scriptList = Obj();
    juce::Array<juce::var> files;
    for (const auto& [name, text] : pipe.files) {
        scripts.getChildFile(String(name)).replaceWithText(String::fromUTF8(text.c_str()));
        auto item = Obj();
        Set(item, "path", scripts.getChildFile(String(name)).getFullPathName());
        Set(item, "text", String::fromUTF8(text.c_str()));
        files.add(item);
    }
    const auto appScript = scripts.getChildFile(String(pipe.appBuild));
    String steamCmdLine;
    if (!config.steamCmdPath.empty())
        steamCmdLine = "\"" + String(config.steamCmdPath) + "\" +@ShutdownOnFailedCommand 1 +login " + String(config.steamUser)
                       + " +run_app_build \"" + appScript.getFullPathName() + "\" +quit";
    auto result = Obj();
    Set(result, "contentRoot", content.getFullPathName());
    Set(result, "scripts", files);
    Set(result, "buildOutput", outputDirectory.getFullPathName());
    Set(result, "command", steamCmdLine);
    Set(result, "setLive", "never: the build is uploaded only; choose a branch in Steamworks to publish");
    Set(result, "log", logFile.getFullPathName());
    progress("Prepared SteamPipe scripts in " + scripts.getFullPathName());
    if (op.kind == "prepare") return Finish(op, "succeeded", "", result);

    // upload
    const auto steamCmd = juce::File(String(config.steamCmdPath));
    if (!steamCmd.existsAsFile()) return fail("SteamCMD was not found at " + config.steamCmdPath + ".");
    const bool interactive = Arg(arguments, "interactive").isVoid() ? true : static_cast<bool>(Arg(arguments, "interactive"));
    if (interactive) {
#ifdef _WIN32
        progress("Opening SteamCMD in its own window: enter your password and Steam Guard code there if it asks. The build is not published.");
        void* process = StartInConsole(steamCmdLine, steamCmd.getParentDirectory().getFullPathName());
        if (process == nullptr) return fail("SteamCMD could not be started.");
        DWORD code = STILL_ACTIVE;
        while (!op.cancel) {
            if (WaitForSingleObject(process, 500) == WAIT_OBJECT_0) { GetExitCodeProcess(process, &code); break; }
        }
        if (op.cancel) { TerminateProcess(process, 1); CloseHandle(process); return Finish(op, "cancelled", "", result); }
        CloseHandle(process);
        Set(result, "exitCode", static_cast<int>(code));
        Set(result, "steamCmdLog", Tail(steamCmd.getParentDirectory().getChildFile("logs").getChildFile("stderr.txt")));
        return Finish(op, code == 0 ? "succeeded" : "failed", code == 0 ? "" : "SteamCMD reported errors (exit code " + std::to_string(code) + "); see its window and the logs.", result);
#else
        return fail("Interactive upload is available on Windows only.");
#endif
    }
    // Non-interactive: SteamCMD may not ask anything; it uses the login it cached from an earlier interactive run.
    juce::ChildProcess process;
    const auto line = "\"" + String(config.steamCmdPath) + "\" +@ShutdownOnFailedCommand 1 +@NoPromptForPassword 1 +login " + String(config.steamUser)
                      + " +run_app_build \"" + appScript.getFullPathName() + "\" +quit";
    if (!process.start(line)) return fail("SteamCMD could not be started.");
    String output;
    while (process.isRunning() && !op.cancel) {
        char buffer[2048];
        const auto count = process.readProcessOutput(buffer, static_cast<int>(sizeof buffer) - 1);
        const auto chunk = count > 0 ? String::fromUTF8(buffer, count) : String();
        if (chunk.isNotEmpty()) { output += chunk; for (const auto& l : juce::StringArray::fromLines(chunk)) if (l.trim().isNotEmpty()) Log(op, l.trim().toStdString()); }
        else juce::Thread::sleep(200);
    }
    if (op.cancel) { process.kill(); return Finish(op, "cancelled", "", result); }
    output += process.readAllProcessOutput();
    const auto exit = process.getExitCode();
    Set(result, "exitCode", static_cast<int>(exit));
    const bool needsInput = output.containsIgnoreCase("Two-factor") || output.containsIgnoreCase("password") || output.containsIgnoreCase("Steam Guard")
                            || output.containsIgnoreCase("Login Failure");
    if (exit == 0 && !needsInput) return Finish(op, "succeeded", "", result);
    if (needsInput) return Finish(op, "needs_input", "Steam needs you to sign in. Run steam.build.upload with interactive true (or run SteamCMD once by hand) to enter your password and Steam Guard code; the login is then cached.", result);
    return Finish(op, "failed", "SteamCMD reported errors (exit code " + std::to_string(static_cast<int>(exit)) + ").", result);
}
} // namespace ce::steam
