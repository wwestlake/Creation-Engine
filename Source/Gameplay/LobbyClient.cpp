#include "Gameplay/LobbyClient.h"

#include "Gameplay/ServerCoordinator.h"

namespace ce::gameplay
{
LobbyClient::LobbyClient(LobbySettings settings) : settings_(std::move(settings)) {}
LobbyClient::~LobbyClient() { Disconnect(); }

bool LobbyClient::Connect(juce::String& error)
{
    Disconnect();
    reason_.clear();
    replies_.clear();
    transport_ = std::make_unique<Transport>();
    if (!transport_->Connect(settings_.address, settings_.port, error)) { transport_.reset(); return false; }
    state_ = State::connecting;
    return true;
}

void LobbyClient::Disconnect()
{
    if (transport_ && connection_ != 0) { transport_->Disconnect(connection_); transport_->Flush(); }
    transport_.reset();
    connection_ = 0;
    state_ = State::disconnected;
}

void LobbyClient::Pump()
{
    if (transport_) transport_->Pump([this](const Transport::Event& event) { Event(event); });
}

void LobbyClient::Event(const Transport::Event& event)
{
    if (event.kind == Transport::Event::Kind::connected) { connection_ = event.connection; return; }
    if (event.kind == Transport::Event::Kind::disconnected) {
        connection_ = 0;
        if (state_ != State::rejected) {
            state_ = State::disconnected;
            if (reason_.isEmpty()) reason_ = "The connection to the server closed.";
        }
        return;
    }
    const auto message = Decode(event.bytes);
    if (!message) return;
    const auto type = Get(*message, "type").toString();
    if (type == "rejected") {
        state_ = State::rejected;
        reason_ = Get(*message, "reason").toString();
    } else if (type == "challenge" && state_ == State::connecting) {
        const auto challenge = Text(Get(*message, "challenge"), 64);
        if (!challenge || Get(*message, "world").toString() != lobbyWorldName
            || !Integer(Get(*message, "version"), protocolVersion, protocolVersion)) {
            state_ = State::rejected;
            reason_ = "This address is not a compatible server lobby.";
            return;
        }
        server_ = Get(*message, "server").toString();
        transport_->Send(connection_, Lane::control, Encode(Object({{"type", "hello"}, {"version", protocolVersion},
            {"player", settings_.player}, {"proof", MakeProof(settings_.secret, *challenge, lobbyWorldName, settings_.player)}})));
    } else if (type == "welcome" && state_ == State::connecting) {
        permissions_ = static_cast<int>(Get(*message, "permissions"));
        state_ = State::ready;
    } else if (type == "permissions" && state_ == State::ready) {
        permissions_ = static_cast<int>(Get(*message, "permissions")); // changed by an administrator while signed in
    } else if (type == "reply" && replies_.size() < 64) {
        replies_[static_cast<int>(Get(*message, "id"))] = *message;
    }
}

int LobbyClient::Request(const juce::String& operation, const Message& arguments)
{
    if (state_ != State::ready) return 0;
    const int id = ++nextId_;
    auto message = Object({{"type", "request"}, {"id", id}, {"operation", operation}});
    if (!arguments.isVoid()) Put(message, "arguments", arguments);
    return transport_->Send(connection_, Lane::control, Encode(message)) ? id : 0;
}

Message LobbyClient::TakeReply(int id)
{
    const auto found = replies_.find(id);
    if (found == replies_.end()) return {};
    auto reply = found->second;
    replies_.erase(found);
    return reply;
}
} // namespace ce::gameplay
