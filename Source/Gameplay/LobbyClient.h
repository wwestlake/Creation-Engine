#pragma once

// A client's connection to a server's lobby (Gameplay/ServerCoordinator.h): sign in, ask for operations, read the replies.
// Entering a world is the "enter" operation; its answer says which port to join and with which ticket, so the player never
// types either.
#include "GameplayTransport.h"

#include <map>
#include <memory>

namespace ce::gameplay
{
struct LobbySettings {
    juce::String address = "127.0.0.1";
    int port = 0;
    juce::String player, secret;
};

class LobbyClient final
{
public:
    enum class State { disconnected, connecting, ready, rejected };

    explicit LobbyClient(LobbySettings settings);
    ~LobbyClient();
    bool Connect(juce::String& error);
    void Disconnect();
    void Pump();

    // Sends an operation; returns its id, or 0 when not signed in.
    int Request(const juce::String& operation, const Message& arguments = {});
    // The reply to `id` ({ok, error | data}), once; void until it arrives.
    Message TakeReply(int id);

    [[nodiscard]] State ConnectionState() const noexcept { return state_; }
    [[nodiscard]] const juce::String& Reason() const noexcept { return reason_; }
    [[nodiscard]] const juce::String& ServerName() const noexcept { return server_; }
    [[nodiscard]] int Permissions() const noexcept { return permissions_; }
    [[nodiscard]] const LobbySettings& Settings() const noexcept { return settings_; }

private:
    void Event(const Transport::Event& event);

    LobbySettings settings_;
    std::unique_ptr<Transport> transport_;
    State state_ = State::disconnected;
    juce::String reason_, server_;
    ConnectionId connection_ = 0;
    int permissions_ = 0, nextId_ = 0;
    std::map<int, Message> replies_;
};
} // namespace ce::gameplay
