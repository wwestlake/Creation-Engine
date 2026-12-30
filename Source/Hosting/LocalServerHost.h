#pragma once

// Hosting a local dedicated server (Chief Engineer decision GDO1-M1, 5 Dec 2026).
//
// A game that lets the player "host" does not grow a second server inside the client. It configures, launches, monitors and
// terminates the ordinary dedicated server (DjehutiEngineServer / CreationEngineServer) as a separate, detached process that
// keeps running when the client exits or crashes. The game supplies the hosting configuration and its own user interface;
// these interfaces are the reusable Engine part.
//
// One hosted server owns one run directory (writable, outside any installation), which holds:
//   server.status.json  written by the server (--status-file): state, process id, port, world, tick, heartbeat
//   server.stop         created by the host to ask for a graceful stop (--stop-file); the server checkpoints and exits
//   server.log          the server's standard output and error (--log-file)
// Because everything lives in the run directory, a client that restarts finds and adopts a server it launched earlier.
#include <juce_core/juce_core.h>

#include <cstdint>

namespace ce::hosting
{
enum class ServerState {
    absent,       // no status file: nothing was launched here, or it was cleaned up
    starting,     // the process exists and is loading the game
    running,      // listening (port known) and ticking
    stopping,     // a stop was requested and the server is checkpointing
    stopped,      // exited cleanly
    failed,       // exited with an error, or the process vanished without saying it stopped
    unresponsive  // the process exists but its heartbeat is stale
};

[[nodiscard]] juce::String ToString(ServerState state);
[[nodiscard]] ServerState ServerStateFromString(const juce::String& text);

struct LocalServerStatus {
    ServerState state = ServerState::absent;
    int processId = 0;
    int port = 0;
    juce::String world;
    int players = 0;
    juce::StringArray playerNames;
    juce::String stage;            // what a starting server is doing
    std::int64_t tick = 0;
    std::int64_t startedAtMs = 0;  // milliseconds since the Unix epoch
    std::int64_t updatedAtMs = 0;  // last heartbeat
    juce::String error;
    [[nodiscard]] bool live() const noexcept
    {
        return state == ServerState::starting || state == ServerState::running || state == ServerState::stopping
            || state == ServerState::unresponsive;
    }
    [[nodiscard]] juce::var ToVar() const;
};

// File names inside a run directory.
inline constexpr const char* statusFileName = "server.status.json";
inline constexpr const char* stopFileName = "server.stop";
inline constexpr const char* logFileName = "server.log";
inline constexpr const char* sessionParametersFileName = "session.params.json";

// The dedicated server's executable file name on this platform.
[[nodiscard]] juce::String ServerExecutableName();

// What to launch. Everything game-specific is data supplied by the game.
struct LocalServerConfig {
    juce::File executable;            // the dedicated server binary (for a package: <server distribution>/ServerExecutableName())
    juce::File package;               // a server distribution directory (--package); empty for a development server
    juce::String world;               // required
    juce::String bind = "127.0.0.1";  // a non-loopback bind also needs trustedNetwork
    bool trustedNetwork = false;
    int port = 0;                     // 0: the package profile's port
    int maxPlayers = 0;               // 0: the server's default capacity
    juce::String provider;            // memory | sqlite | rocksdb; empty: the package profile's provider
    juce::File dataDirectory;         // --data-dir, the server's writable world store root; empty: the package default
    juce::File credentials;           // --credentials, operator identities; must be outside the distribution
    juce::StringArray extraArguments; // further launch parameters, passed through verbatim
    juce::var sessionParameters;      // game-defined starting parameters (a JSON object), or void; see engine_session_*
    juce::File coordinator;           // a server directory: launch the coordinator (lobby and worlds) instead of one world
};

// The server's command line for this configuration and run directory, or empty with `error` set.
[[nodiscard]] juce::StringArray BuildServerArguments(const LocalServerConfig& config, const juce::File& runDirectory, juce::String& error);

// The server side of the contract: DjehutiEngineServer --status-file writes through this.
class ServerStatusWriter final {
public:
    explicit ServerStatusWriter(juce::File file);
    // Writes the state now. A heartbeat (same state) is written at most once per `heartbeatMs`.
    void Publish(ServerState state, int port, const juce::String& world, std::int64_t tick, const juce::String& error = {});
    void Heartbeat(int port, const juce::String& world, std::int64_t tick);
    [[nodiscard]] bool enabled() const noexcept { return file_ != juce::File{}; }
    static constexpr int heartbeatMs = 1000;
    int players = 0; // reported with every write
    juce::StringArray playerNames; // likewise
    juce::String stage;            // likewise; cleared once running

private:
    juce::File file_;
    ServerState state_ = ServerState::absent;
    std::int64_t startedAtMs_ = 0;
    std::int64_t lastWriteMs_ = 0;
};

// Reads a status file as written (no liveness check). False when it is missing or invalid.
bool ReadServerStatusFile(const juce::File& file, LocalServerStatus& status);

// The client side: configure, launch, monitor and terminate one hosted server.
class LocalServerHost final {
public:
    // `runDirectory` must be writable and outside any installation. It is created on Launch.
    explicit LocalServerHost(juce::File runDirectory);

    // Launches the server detached. Refuses while a live server already owns the run directory (adopt it instead).
    bool Launch(const LocalServerConfig& config, juce::String& error);

    // The current state, combining the server's own report with whether its process still exists and how fresh its heartbeat
    // is. Works for a server launched by an earlier client process.
    [[nodiscard]] LocalServerStatus Status() const;

    // Blocks (polling) until the server reports running, exits, or `timeoutMs` passes.
    bool WaitUntilRunning(int timeoutMs, LocalServerStatus& status, juce::String& error) const;

    // Asks for a graceful stop: the server checkpoints and exits on its own.
    bool RequestStop(juce::String& error) const;

    // Graceful stop, waiting up to `graceMs`; then, only if it is still alive, force-terminates it.
    bool Stop(int graceMs, juce::String& error) const;

    // Ends the server at once, without a checkpoint.
    bool Terminate(juce::String& error) const;

    [[nodiscard]] const juce::File& RunDirectory() const noexcept { return runDirectory_; }
    [[nodiscard]] juce::File StatusFile() const { return runDirectory_.getChildFile(statusFileName); }
    [[nodiscard]] juce::File StopFile() const { return runDirectory_.getChildFile(stopFileName); }
    [[nodiscard]] juce::File LogFile() const { return runDirectory_.getChildFile(logFileName); }

    // A heartbeat older than this marks a live process unresponsive.
    static constexpr std::int64_t staleAfterMs = 10000;

private:
    juce::File runDirectory_;
};
} // namespace ce::hosting
