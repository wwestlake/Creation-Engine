#pragma once

// The multiplayer operations a game's own UI calls (docs/AUTHORITATIVE_GAMEPLAY.md, "Multiplayer operations for game UI"):
// saved, favorite and recent servers, finding servers on the local network, the connection to a server's lobby, entering its
// worlds, and its administration. A game's panels need no script logic for any of it: `lobby.status` answers with ready-made
// sentences and lists, the lists are kept current while signed in, and entering a world is one call that waits for the world
// to start and then joins it (the player never sees a port or a ticket).
#include "GameplayProtocol.h"
#include "LanDiscovery.h"
#include "LobbyClient.h"

#include <juce_events/juce_events.h>

#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <thread>

namespace ce::gameplay
{
class MultiplayerClient final : private juce::Timer
{
public:
    // What it takes to join a world's process. Handed to the game when a world the player asked for is ready.
    struct Entry {
        juce::String host, world, player, ticket, name;
        int port = 0;
        bool lobby = false;
    };

    // `book` is where saved and recent servers are kept: a file in the game's writable data directory.
    explicit MultiplayerClient(juce::File book);
    ~MultiplayerClient() override;

    [[nodiscard]] static bool Handles(const juce::String& operation);
    // Answers without blocking; {ok:false, error} when the operation cannot be done.
    Message Call(const juce::String& operation, const Message& argument);
    // Services the lobby connection. A timer does this on the message thread; a console caller does it itself.
    void Pump();

    std::function<void(const Entry&)> onEnter;
    // The game went back to its main menu: the player is in no world of this server.
    void LeftWorld() { here_ = {}; }

private:
    struct Browse {
        std::mutex mutex;
        std::vector<lan::ServerInfo> found;
        std::atomic<bool> searching{false};
    };

    void timerCallback() override { Pump(); }
    juce::Array<juce::var> Book() const;
    bool Write(const juce::Array<juce::var>& servers) const;
    bool Remember(const juce::String& address, int port, const juce::String& name, const Message& favorite, bool visited);
    Message Servers() const;
    Message Found() const;
    Message Status() const;
    Message Connect(const Message& argument);
    Message Act(const Message& argument);
    void Refresh();
    void Collect();
    void Drop(const juce::String& notice);

    juce::File book_;
    std::unique_ptr<LobbyClient> lobby_;
    bool recorded_ = false; // this connection is already in the recent list
    std::shared_ptr<Browse> browse_ = std::make_shared<Browse>();
    std::thread browser_;

    // The server's lists as last reported, and the requests in flight for them.
    juce::Array<juce::var> worlds_, players_, incidents_, audit_, plans_;
    bool hasLobbyWorld_ = false;
    std::map<juce::String, int> pending_; // operation -> request id
    juce::int64 lastWorldsMs_ = 0, lastRecordsMs_ = 0, connectingSinceMs_ = 0, lastEnterMs_ = 0;
    juce::String notice_;            // the last thing worth telling the player
    juce::String joining_, joiningName_, here_; // the world being entered, and the one the player is in
    bool enterLobbyWhenReady_ = false;
    int actionId_ = 0;
};
} // namespace ce::gameplay
