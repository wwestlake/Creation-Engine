#include "Hosting/LocalServerHost.h"
#include "Hosting/LocalServerProcess.h"

namespace ce::hosting
{
namespace
{
constexpr int statusSchema = 1;
constexpr const char* launchFileName = "server.launch.json";
constexpr const char* previousLogFileName = "server.previous.log";

std::int64_t NowMs() { return juce::Time::currentTimeMillis(); }

bool Token(const juce::String& text, int maximum)
{
    return text.isNotEmpty() && text.length() <= maximum
        && text.containsOnly("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_.");
}

juce::var Object() { return juce::var(new juce::DynamicObject()); }
void Put(juce::var& object, const char* key, const juce::var& value) { object.getDynamicObject()->setProperty(key, value); }

bool ReadJson(const juce::File& file, juce::var& value)
{
    if (!file.existsAsFile() || file.getSize() > 64 * 1024) return false;
    value = juce::JSON::parse(file.loadFileAsString());
    return value.isObject();
}

struct LaunchRecord {
    int processId = 0;
    std::int64_t launchedAtMs = 0;
};

bool ReadLaunchRecord(const juce::File& file, LaunchRecord& record)
{
    juce::var data;
    if (!ReadJson(file, data) || static_cast<int>(data["schema"]) != statusSchema) return false;
    record.processId = static_cast<int>(data["pid"]);
    record.launchedAtMs = static_cast<juce::int64>(data["launchedAt"]);
    return record.processId > 0;
}
} // namespace

juce::String ToString(ServerState state)
{
    switch (state) {
        case ServerState::absent: return "absent";
        case ServerState::starting: return "starting";
        case ServerState::running: return "running";
        case ServerState::stopping: return "stopping";
        case ServerState::stopped: return "stopped";
        case ServerState::failed: return "failed";
        case ServerState::unresponsive: return "unresponsive";
    }
    return "failed";
}

ServerState ServerStateFromString(const juce::String& text)
{
    for (const auto state : {ServerState::absent, ServerState::starting, ServerState::running, ServerState::stopping,
                             ServerState::stopped, ServerState::failed, ServerState::unresponsive})
        if (ToString(state) == text) return state;
    return ServerState::failed;
}

juce::var LocalServerStatus::ToVar() const
{
    auto value = Object();
    Put(value, "state", ToString(state));
    Put(value, "pid", processId);
    Put(value, "port", port);
    Put(value, "world", world);
    Put(value, "players", players);
    if (!playerNames.isEmpty()) Put(value, "playerNames", playerNames.joinIntoString(","));
    if (stage.isNotEmpty()) Put(value, "stage", stage);
    Put(value, "tick", static_cast<juce::int64>(tick));
    Put(value, "startedAt", static_cast<juce::int64>(startedAtMs));
    Put(value, "updatedAt", static_cast<juce::int64>(updatedAtMs));
    if (error.isNotEmpty()) Put(value, "error", error);
    return value;
}

juce::String ServerExecutableName()
{
#if JUCE_WINDOWS
    return "CreationEngineServer.exe";
#else
    return "CreationEngineServer";
#endif
}

juce::StringArray BuildServerArguments(const LocalServerConfig& config, const juce::File& runDirectory, juce::String& error)
{
    const auto fail = [&error](const juce::String& message) { error = message; return juce::StringArray{}; };
    if (!config.executable.existsAsFile()) return fail("The dedicated server executable was not found (" + config.executable.getFullPathName() + ").");
    if (!Token(config.world, 64)) return fail("Choose a world name of 1 to 64 letters, digits, '-', '_' or '.'.");
    if (config.port < 0 || config.port > 65535) return fail("The server port must be between 1 and 65535.");
    if (config.maxPlayers < 0 || config.maxPlayers > 1024) return fail("Invalid player capacity.");
    if (config.provider.isNotEmpty() && !juce::StringArray{"memory", "sqlite", "rocksdb"}.contains(config.provider))
        return fail("Unknown persistence provider \"" + config.provider + "\".");
    const auto bind = config.bind.isEmpty() ? juce::String("127.0.0.1") : config.bind;
    if (bind != "127.0.0.1" && bind != "localhost" && !config.trustedNetwork)
        return fail("A server reachable from other machines needs trustedNetwork: use a trusted LAN or an encrypted tunnel.");
    if (config.package != juce::File{}) {
        for (const auto& writable : {runDirectory, config.dataDirectory, config.credentials})
            if (writable != juce::File{} && (writable == config.package || writable.isAChildOf(config.package)))
                return fail("Keep the run directory, data directory and credentials outside the server distribution.");
    }

    const bool hasParameters = !config.sessionParameters.isVoid() && !config.sessionParameters.isUndefined();
    if (hasParameters && (config.sessionParameters.getDynamicObject() == nullptr || juce::JSON::toString(config.sessionParameters, true).getNumBytesAsUTF8() > 64 * 1024))
        return fail("Session parameters must be a JSON object of at most 64 KiB.");

    juce::StringArray arguments;
    if (config.package != juce::File{}) arguments.addArray({"--package", config.package.getFullPathName()});
    if (hasParameters) arguments.addArray({"--session-params", runDirectory.getChildFile(sessionParametersFileName).getFullPathName()});
    if (config.coordinator != juce::File{}) arguments.addArray({"--coordinator", config.coordinator.getFullPathName()});
    else arguments.addArray({"--world", config.world});
    arguments.addArray({"--status-file", runDirectory.getChildFile(statusFileName).getFullPathName()});
    arguments.addArray({"--stop-file", runDirectory.getChildFile(stopFileName).getFullPathName()});
    arguments.addArray({"--log-file", runDirectory.getChildFile(logFileName).getFullPathName()});
    arguments.addArray({"--bind", bind});
    if (config.trustedNetwork) arguments.add("--trusted-network");
    if (config.port > 0) arguments.addArray({"--gameplay-port", juce::String(config.port)});
    if (config.maxPlayers > 0) arguments.addArray({"--max-players", juce::String(config.maxPlayers)});
    if (config.provider.isNotEmpty()) arguments.addArray({"--provider", config.provider});
    if (config.dataDirectory != juce::File{}) arguments.addArray({"--data-dir", config.dataDirectory.getFullPathName()});
    if (config.credentials != juce::File{}) arguments.addArray({"--credentials", config.credentials.getFullPathName()});
    arguments.addArray(config.extraArguments);
    return arguments;
}

ServerStatusWriter::ServerStatusWriter(juce::File file) : file_(std::move(file)) {}

void ServerStatusWriter::Publish(ServerState state, int port, const juce::String& world, std::int64_t tick, const juce::String& error)
{
    if (!enabled()) return;
    const auto now = NowMs();
    if (startedAtMs_ == 0) startedAtMs_ = now;
    state_ = state;
    lastWriteMs_ = now;
    auto value = Object();
    Put(value, "schema", statusSchema);
    Put(value, "state", ToString(state));
    Put(value, "pid", process::CurrentProcessId());
    Put(value, "port", port);
    Put(value, "world", world);
    Put(value, "players", players);
    if (!playerNames.isEmpty()) Put(value, "playerNames", playerNames.joinIntoString(",")); // names hold no commas
    if (stage.isNotEmpty()) Put(value, "stage", stage);
    Put(value, "tick", static_cast<juce::int64>(tick));
    Put(value, "startedAt", static_cast<juce::int64>(startedAtMs_));
    Put(value, "updatedAt", static_cast<juce::int64>(now));
    if (error.isNotEmpty()) Put(value, "error", error);
    // replaceWithText writes a temporary file and moves it over the target, so a reader never sees half a document.
    file_.getParentDirectory().createDirectory();
    file_.replaceWithText(juce::JSON::toString(value, true));
}

void ServerStatusWriter::Heartbeat(int port, const juce::String& world, std::int64_t tick)
{
    if (!enabled() || NowMs() - lastWriteMs_ < heartbeatMs) return;
    Publish(state_ == ServerState::absent ? ServerState::running : state_, port, world, tick);
}

bool ReadServerStatusFile(const juce::File& file, LocalServerStatus& status)
{
    juce::var data;
    if (!ReadJson(file, data) || static_cast<int>(data["schema"]) != statusSchema) return false;
    status.state = ServerStateFromString(data["state"].toString());
    status.processId = static_cast<int>(data["pid"]);
    status.port = static_cast<int>(data["port"]);
    status.world = data["world"].toString();
    status.players = static_cast<int>(data["players"]);
    status.playerNames = juce::StringArray::fromTokens(data["playerNames"].toString(), ",", "");
    status.playerNames.removeEmptyStrings();
    status.stage = data["stage"].toString();
    status.tick = static_cast<juce::int64>(data["tick"]);
    status.startedAtMs = static_cast<juce::int64>(data["startedAt"]);
    status.updatedAtMs = static_cast<juce::int64>(data["updatedAt"]);
    status.error = data["error"].toString();
    return true;
}

LocalServerHost::LocalServerHost(juce::File runDirectory) : runDirectory_(std::move(runDirectory)) {}

bool LocalServerHost::Launch(const LocalServerConfig& config, juce::String& error)
{
    if (runDirectory_ == juce::File{}) { error = "No run directory was chosen for the hosted server."; return false; }
    if (const auto current = Status(); current.live()) {
        error = "A server launched earlier is still " + ToString(current.state) + " in this run directory. Stop it or use it.";
        return false;
    }
    const auto arguments = BuildServerArguments(config, runDirectory_, error);
    if (arguments.isEmpty()) return false;
    if (const auto created = runDirectory_.createDirectory(); created.failed()) { error = created.getErrorMessage(); return false; }
    StopFile().deleteFile();
    StatusFile().deleteFile();
    const auto parameters = runDirectory_.getChildFile(sessionParametersFileName);
    parameters.deleteFile();
    if (!config.sessionParameters.isVoid() && !config.sessionParameters.isUndefined()
        && !parameters.replaceWithText(juce::JSON::toString(config.sessionParameters, true))) {
        error = "Could not write the session parameters.";
        return false;
    }
    if (LogFile().existsAsFile()) LogFile().moveFileTo(runDirectory_.getChildFile(previousLogFileName));

    std::vector<std::string> argv;
    for (const auto& argument : arguments) argv.push_back(argument.toStdString());
    std::string launchError;
    const auto workingDirectory = config.package != juce::File{} ? runDirectory_ : config.executable.getParentDirectory();
    const auto launchedAt = NowMs();
    const int pid = process::LaunchDetached(config.executable.getFullPathName().toStdString(), argv,
                                            workingDirectory.getFullPathName().toStdString(), launchError);
    if (pid == 0) { error = juce::String(launchError); return false; }
    auto record = Object();
    Put(record, "schema", statusSchema);
    Put(record, "pid", pid);
    Put(record, "launchedAt", static_cast<juce::int64>(launchedAt));
    Put(record, "executable", config.executable.getFullPathName());
    Put(record, "world", config.world);
    runDirectory_.getChildFile(launchFileName).replaceWithText(juce::JSON::toString(record, true));
    return true;
}

LocalServerStatus LocalServerHost::Status() const
{
    LocalServerStatus status;
    LaunchRecord launch;
    const bool launched = ReadLaunchRecord(runDirectory_.getChildFile(launchFileName), launch);
    LocalServerStatus reported;
    const bool hasReport = ReadServerStatusFile(StatusFile(), reported) && (!launched || reported.processId == launch.processId);
    if (hasReport) {
        status = reported;
        if (status.state == ServerState::stopped || status.state == ServerState::failed) return status;
        if (!process::IsAlive(status.processId)) {
            status.state = ServerState::failed;
            status.error = "The server exited without reporting that it stopped. See " + LogFile().getFullPathName() + ".";
        } else if (status.state != ServerState::starting && NowMs() - status.updatedAtMs > staleAfterMs) {
            // A starting server cannot beat while it compiles the game's scripts; a live starting process is still starting.
            status.state = ServerState::unresponsive;
        }
        return status;
    }
    if (!launched) return status;
    status.processId = launch.processId;
    status.startedAtMs = launch.launchedAtMs;
    if (process::IsAlive(launch.processId)) {
        status.state = ServerState::starting;
    } else {
        status.state = ServerState::failed;
        status.error = "The server exited before it reported its state. See " + LogFile().getFullPathName() + ".";
    }
    return status;
}

bool LocalServerHost::WaitUntilRunning(int timeoutMs, LocalServerStatus& status, juce::String& error) const
{
    const auto deadline = NowMs() + juce::jmax(0, timeoutMs);
    for (;;) {
        status = Status();
        if (status.state == ServerState::running) return true;
        if (!status.live()) {
            error = status.error.isNotEmpty() ? status.error : "The server is " + ToString(status.state) + ".";
            return false;
        }
        if (NowMs() >= deadline) { error = "The server did not report running in time (it is " + ToString(status.state) + ")."; return false; }
        juce::Thread::sleep(50);
    }
}

bool LocalServerHost::RequestStop(juce::String& error) const
{
    if (!Status().live()) return true;
    if (!StopFile().replaceWithText("stop")) { error = "Could not write " + StopFile().getFullPathName() + "."; return false; }
    return true;
}

bool LocalServerHost::Stop(int graceMs, juce::String& error) const
{
    if (!RequestStop(error)) return false;
    const auto deadline = NowMs() + juce::jmax(0, graceMs);
    while (NowMs() < deadline) {
        // Done when the server has said it stopped and its process has actually exited.
        if (const auto status = Status(); !status.live() && !process::IsAlive(status.processId)) return true;
        juce::Thread::sleep(50);
    }
    if (const auto status = Status(); !status.live() && process::IsAlive(status.processId)) {
        // It reported stopped but has not exited within the grace period.
        if (!process::ForceTerminate(status.processId)) { error = "The server process " + juce::String(status.processId) + " could not be ended."; return false; }
        return true;
    }
    return Terminate(error);
}

bool LocalServerHost::Terminate(juce::String& error) const
{
    const auto status = Status();
    if (!status.live() || !process::IsAlive(status.processId)) return true;
    if (!process::ForceTerminate(status.processId)) { error = "The server process " + juce::String(status.processId) + " could not be ended."; return false; }
    // Record the forced end ourselves (the server could not): keep its identity so Status() matches this run.
    auto value = Object();
    Put(value, "schema", statusSchema);
    Put(value, "state", ToString(ServerState::failed));
    Put(value, "pid", status.processId);
    Put(value, "port", status.port);
    Put(value, "world", status.world);
    Put(value, "tick", static_cast<juce::int64>(status.tick));
    Put(value, "startedAt", static_cast<juce::int64>(status.startedAtMs));
    Put(value, "updatedAt", static_cast<juce::int64>(NowMs()));
    Put(value, "error", "The server was force-terminated by its host.");
    StatusFile().replaceWithText(juce::JSON::toString(value, true));
    return true;
}
} // namespace ce::hosting
