#include "Gameplay/MultiplayerClient.h"

#include "Gameplay/ServerAccess.h"

#include <algorithm>

namespace ce::gameplay
{
namespace
{
constexpr int maximumSaved = 64;
constexpr int maximumRecent = 16; // servers that are not favorites

Message Failure(const juce::String& error) { return Object({{"ok", false}, {"error", error}}); }

bool Address(const juce::String& address, int port)
{
    return address.isNotEmpty() && address.length() <= 250 && !address.containsAnyOf(" \t\r\n/\\")
        && port > 0 && port <= 65535;
}

const char* StateName(LobbyClient::State state)
{
    switch (state) {
        case LobbyClient::State::connecting: return "connecting";
        case LobbyClient::State::ready: return "ready";
        case LobbyClient::State::rejected: return "rejected";
        case LobbyClient::State::disconnected: break;
    }
    return "disconnected";
}
} // namespace

MultiplayerClient::MultiplayerClient(juce::File book) : book_(std::move(book)) {}

MultiplayerClient::~MultiplayerClient()
{
    stopTimer();
    lobby_.reset();
    if (browser_.joinable()) browser_.join();
}

bool MultiplayerClient::Handles(const juce::String& operation)
{
    return operation.startsWith("servers.") || operation.startsWith("lan.") || operation.startsWith("lobby.");
}

juce::Array<juce::var> MultiplayerClient::Book() const
{
    if (!book_.existsAsFile() || book_.getSize() > 64 * 1024) return {};
    const auto document = juce::JSON::parse(book_.loadFileAsString());
    const auto* list = document.getArray();
    return list != nullptr ? *list : juce::Array<juce::var>{};
}

bool MultiplayerClient::Write(const juce::Array<juce::var>& servers) const
{
    return book_.getParentDirectory().createDirectory().wasOk() && book_.replaceWithText(juce::JSON::toString(juce::var(servers)));
}

// Adds or updates a server. Favorites come first, then the most recently visited; the oldest others fall off.
bool MultiplayerClient::Remember(const juce::String& address, int port, const juce::String& name, const Message& favorite, bool visited)
{
    auto servers = Book();
    auto entry = Object({{"address", address}, {"port", port}, {"name", ""}, {"favorite", false}, {"lastVisited", 0}});
    for (int i = servers.size(); --i >= 0;)
        if (servers[i]["address"].toString().equalsIgnoreCase(address) && static_cast<int>(servers[i]["port"]) == port) {
            entry = servers[i];
            servers.remove(i);
        }
    if (name.isNotEmpty()) Put(entry, "name", name.substring(0, 64));
    if (!favorite.isVoid()) Put(entry, "favorite", static_cast<bool>(favorite));
    if (visited) Put(entry, "lastVisited", juce::Time::currentTimeMillis());
    servers.add(entry);
    std::stable_sort(servers.begin(), servers.end(), [](const juce::var& a, const juce::var& b) {
        if (static_cast<bool>(a["favorite"]) != static_cast<bool>(b["favorite"])) return static_cast<bool>(a["favorite"]);
        return static_cast<juce::int64>(a["lastVisited"]) > static_cast<juce::int64>(b["lastVisited"]);
    });
    int others = 0;
    for (int i = 0; i < servers.size(); ++i)
        if (!static_cast<bool>(servers[i]["favorite"]) && ++others > maximumRecent) servers.remove(i--);
    while (servers.size() > maximumSaved) servers.removeLast();
    return Write(servers);
}

Message MultiplayerClient::Servers() const { return Object({{"ok", true}, {"servers", Book()}}); }

Message MultiplayerClient::Call(const juce::String& operation, const Message& argument)
{
    const auto text = [&argument](const char* key) { return Get(argument, key).toString(); };
    const auto address = text("address").trim();
    const int port = static_cast<int>(Get(argument, "port"));

    if (operation == "servers.list") return Servers();
    if (operation == "servers.save") {
        if (!Address(address, port)) return Failure("Give a server address and port.");
        return Remember(address, port, text("name"), Get(argument, "favorite"), false) ? Servers() : Failure("The server list could not be saved.");
    }
    if (operation == "servers.forget") {
        auto servers = Book();
        for (int i = servers.size(); --i >= 0;)
            if (servers[i]["address"].toString().equalsIgnoreCase(address) && static_cast<int>(servers[i]["port"]) == port) servers.remove(i);
        return Write(servers) ? Servers() : Failure("The server list could not be saved.");
    }
    if (operation == "lan.browse") {
        if (!browse_->searching.exchange(true)) {
            if (browser_.joinable()) browser_.join();
            browser_ = std::thread([browse = browse_] {
                auto found = lan::Browse(1500);
                const std::lock_guard lock(browse->mutex);
                browse->found = std::move(found);
                browse->searching = false;
            });
        }
        return Object({{"ok", true}, {"searching", true}});
    }
    if (operation == "lan.found") {
        juce::Array<juce::var> list;
        const std::lock_guard lock(browse_->mutex);
        for (const auto& server : browse_->found)
            list.add(Object({{"address", server.address}, {"port", server.port}, {"name", server.name}, {"players", server.players},
                             {"capacity", server.capacity}, {"worlds", server.worlds}, {"password", server.password},
                             {"open", server.open}}));
        return Object({{"ok", true}, {"searching", browse_->searching.load()}, {"servers", list}});
    }
    if (operation == "lobby.connect") {
        LobbySettings settings{address, port, text("player"), text("secret")};
        if (settings.secret.isEmpty()) settings.secret = JoinSecret(text("password"));
        if (!Address(address, port) || !Identifier(settings.player)) return Failure("Give a server address, port and player name.");
        lobby_ = std::make_unique<LobbyClient>(std::move(settings));
        recorded_ = false;
        juce::String error;
        if (!lobby_->Connect(error)) { lobby_.reset(); return Failure(error); }
        if (juce::MessageManager::getInstanceWithoutCreating() != nullptr) startTimerHz(30);
        return Object({{"ok", true}, {"state", "connecting"}});
    }
    if (operation == "lobby.leave") {
        stopTimer();
        lobby_.reset();
        return Object({{"ok", true}, {"state", "disconnected"}});
    }
    if (operation == "lobby.status") {
        if (!lobby_) return Object({{"ok", true}, {"state", "disconnected"}});
        const int permissions = lobby_->Permissions();
        return Object({{"ok", true}, {"state", StateName(lobby_->ConnectionState())}, {"reason", lobby_->Reason()},
                       {"server", lobby_->ServerName()}, {"address", lobby_->Settings().address}, {"player", lobby_->Settings().player},
                       {"architect", (permissions & permissionArchitect) != 0}, {"admin", (permissions & permissionAdmin) != 0},
                       {"moderator", (permissions & permissionModerator) != 0}});
    }
    if (operation == "lobby.request") {
        const int id = lobby_ ? lobby_->Request(text("operation"), Get(argument, "arguments")) : 0;
        return id != 0 ? Object({{"ok", true}, {"id", id}}) : Failure("Not signed in to a server.");
    }
    if (operation == "lobby.reply") {
        const auto reply = lobby_ ? lobby_->TakeReply(static_cast<int>(Get(argument, "id"))) : Message{};
        if (!reply.isObject()) return Object({{"ok", true}, {"done", false}});
        return Object({{"ok", Get(reply, "ok")}, {"done", true}, {"error", Get(reply, "error")}, {"data", Get(reply, "data")}});
    }
    return Failure("Unknown multiplayer operation.");
}

void MultiplayerClient::Pump()
{
    if (!lobby_) return;
    lobby_->Pump();
    if (!recorded_ && lobby_->ConnectionState() == LobbyClient::State::ready) {
        recorded_ = true;
        Remember(lobby_->Settings().address, lobby_->Settings().port, lobby_->ServerName(), {}, true);
    }
}
} // namespace ce::gameplay
