#pragma once

// The server coordinator (docs/AUTHORITATIVE_GAMEPLAY.md, "Server coordinator and worlds").
//
// One server offers many persistent worlds. The coordinator owns the server: who may sign in and what they may administer, the
// list of worlds and their configuration, and the lobby clients connect to. Each running world is its own ordinary dedicated
// server process (Hosting/LocalServerHost.h), so a failure in one world leaves the others running. A client is told where to go:
// it never asks its player for a world's port. A later single network gateway only has to change what "enter" answers.
//
// The server directory:
//   access.json             ServerAccess: name, join rule, password, bans, LAN announcement
//   credentials.json        named accounts and their roles (operator provisioned)
//   server.json             limits: active worlds, idle stop, first world port, persistence provider
//   worlds/<id>/world.json  one world's own configuration
//   worlds/<id>/store/      its persistent state
//   worlds/<id>/run/        status, stop request and log of its process
//   backups/<id>/<time>/    copies of a stopped world
//   removed/                deleted worlds (never destroyed by the server)
#include "GameplayTransport.h"
#include "Hosting/LocalServerHost.h"
#include "ServerAccess.h"
#include "WorldSession.h"

#include <map>
#include <memory>

namespace ce::gameplay
{
constexpr const char* lobbyWorldName = "lobby"; // what the lobby's sign-in proof is bound to
constexpr int maximumWorlds = 64;

struct CoordinatorConfig {
    juce::File directory;
    juce::File executable;             // the dedicated server binary that runs a world
    juce::File package;                // a server distribution, or empty for a development server
    juce::StringArray worldArguments;  // what every world process needs (--project, --game, --layers ...)
    juce::String bind = "127.0.0.1";
    bool trustedNetwork = false;
    int port = 0;
    juce::String lobbyScene;           // the scene of the shared 3D lobby world, or empty for a server without one
};

constexpr const char* lobbyHallId = "hall"; // the lobby's own world; players ask to enter "lobby"

class ServerCoordinator final
{
public:
    explicit ServerCoordinator(CoordinatorConfig config);
    ~ServerCoordinator();

    // Reads the server directory and listens. Worlds marked to start with the server are started.
    bool Start(juce::String& error);
    // Serves the lobby, watches world processes and stops idle ones. Call it continuously.
    void Pump();
    // Asks every running world to checkpoint and exit, and waits for them.
    void Stop(int graceMs);

    [[nodiscard]] int Port() const;
    [[nodiscard]] ServerAccess& Access() { return *access_; }
    // What LAN discovery reports: players across all worlds, capacity and world count.
    void Totals(int& players, int& capacity, int& worlds) const;

private:
    struct World {
        juce::String id, name, description;
        int capacity = 8;
        bool autostart = false;
        bool hall = false;           // the shared lobby: always on, not counted, not listed
        std::int64_t retryMs = 0;
        juce::var generation, gameplay; // game-defined; handed to the world's process as session parameters
        std::unique_ptr<hosting::LocalServerHost> host;
        std::int64_t emptySinceMs = 0;
    };
    struct Client {
        juce::String challenge;
        Identity identity;
        bool admitted = false;
        int budget = 0;
        std::int64_t budgetStartMs = 0, openedMs = 0;
    };

    juce::File WorldDirectory(const juce::String& id) const { return config_.directory.getChildFile("worlds").getChildFile(id); }
    bool LoadWorlds(juce::String& error);
    bool SaveWorld(const World& world, juce::String& error) const;
    bool LoadLimits(juce::String& error);
    bool SaveLimits(juce::String& error) const;
    bool StartWorld(World& world, juce::String& error);
    [[nodiscard]] int ActiveWorlds() const;
    [[nodiscard]] int FreeWorldPort() const;
    [[nodiscard]] Message Describe(const World& world, bool configuration) const;
    void Event(const Transport::Event& event);
    // One lobby operation for an admitted player. Returns the reply's data, or sets `error`.
    Message Perform(const Identity& who, const juce::String& operation, const Message& arguments, juce::String& error);
    void Send(ConnectionId connection, const Message& message);
    void Deny(ConnectionId connection, const juce::String& reason);
    void Watch();
    // Player management (ServerAdministration.cpp): who is connected and where, complaints, roles and the audit record.
    [[nodiscard]] juce::Array<juce::var> Players() const;
    Message Administer(const Identity& who, const juce::String& operation, const Message& arguments, juce::String& error);
    void Audit(const juce::String& who, const juce::String& action, const juce::String& subject) const;
    bool Reauthenticate(juce::String& error);

    CoordinatorConfig config_;
    std::shared_ptr<ServerAccess> access_;
    Authenticate authenticate_;
    std::unique_ptr<Transport> transport_;
    std::map<juce::String, World> worlds_;
    std::map<ConnectionId, Client> clients_;
    int maxActiveWorlds_ = 2;
    int idleStopMinutes_ = 10;
    int firstWorldPort_ = 0; // 0: the lobby port + 1
    juce::String provider_ = "sqlite";
    std::int64_t lastWatchMs_ = 0;
};
} // namespace ce::gameplay
