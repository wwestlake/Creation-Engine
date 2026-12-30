#pragma once

// The multiplayer operations a game's own UI calls (docs/AUTHORITATIVE_GAMEPLAY.md, "Multiplayer operations for game UI"):
// saved, favorite and recent servers, finding servers on the local network, and the connection to a server's lobby. Entering a
// world is lobby "enter" followed by the ordinary app.connect with the port and ticket it answers.
#include "GameplayProtocol.h"
#include "LanDiscovery.h"
#include "LobbyClient.h"

#include <juce_events/juce_events.h>

#include <atomic>
#include <memory>
#include <mutex>
#include <thread>

namespace ce::gameplay
{
class MultiplayerClient final : private juce::Timer
{
public:
    // `book` is where saved and recent servers are kept: a file in the game's writable data directory.
    explicit MultiplayerClient(juce::File book);
    ~MultiplayerClient() override;

    [[nodiscard]] static bool Handles(const juce::String& operation);
    // Answers without blocking; {ok:false, error} when the operation cannot be done.
    Message Call(const juce::String& operation, const Message& argument);
    // Services the lobby connection. A timer does this on the message thread; a console caller does it itself.
    void Pump();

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

    juce::File book_;
    std::unique_ptr<LobbyClient> lobby_;
    bool recorded_ = false; // this connection is already in the recent list
    std::shared_ptr<Browse> browse_ = std::make_shared<Browse>();
    std::thread browser_;
};
} // namespace ce::gameplay
