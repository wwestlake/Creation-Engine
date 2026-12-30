#include "Gameplay/MultiplayerClient.h"

#include "Gameplay/ServerAccess.h"

#include <algorithm>

namespace ce::gameplay
{
namespace
{
constexpr int maximumSaved = 64;
constexpr int maximumRecent = 16; // servers that are not favorites
constexpr int connectTimeoutMs = 10000;
constexpr int worldsEveryMs = 1500, recordsEveryMs = 3000, enterEveryMs = 700;
// The lists a panel shows are filled out to this many rows with empty ones, so a row that emptied does not keep its old text.
constexpr int shownRows = 8;

void Pad(juce::Array<juce::var>& list)
{
    while (list.size() < shownRows) list.add(Object({{"line", ""}, {"name", ""}}));
}

Message Failure(const juce::String& error) { return Object({{"ok", false}, {"error", error}}); }

bool Address(const juce::String& address, int port)
{
    return address.isNotEmpty() && address.length() <= 250 && !address.containsAnyOf(" \t\r\n/\\")
        && port > 0 && port <= 65535;
}

juce::String Refusal(const juce::String& reason)
{
    if (reason == "invalid_identity") return "The server refused that name or password.";
    if (reason == "banned") return "You have been banned from this server.";
    if (reason == "admission_timeout") return "The server stopped waiting for the sign-in. Try again.";
    return reason.isEmpty() ? juce::String("The connection to the server closed.") : reason;
}

juce::String Players(int count) { return juce::String(count) + (count == 1 ? " player" : " players"); }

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

Message MultiplayerClient::Servers() const
{
    juce::Array<juce::var> list;
    for (auto entry : Book()) {
        const auto name = entry["name"].toString();
        Put(entry, "line", (static_cast<bool>(entry["favorite"]) ? juce::String("* ") : juce::String())
                               + (name.isEmpty() ? juce::String("Server") : name) + "  -  " + entry["address"].toString() + ":"
                               + entry["port"].toString());
        list.add(entry);
    }
    const int count = list.size();
    Pad(list);
    return Object({{"ok", true}, {"servers", list}, {"count", count}});
}

Message MultiplayerClient::Found() const
{
    juce::Array<juce::var> list;
    const std::lock_guard lock(browse_->mutex);
    for (const auto& server : browse_->found)
        list.add(Object({{"address", server.address}, {"port", server.port}, {"name", server.name}, {"players", server.players},
                         {"capacity", server.capacity}, {"worlds", server.worlds}, {"password", server.password},
                         {"open", server.open},
                         {"line", server.name + "  -  " + Players(server.players) + ", " + juce::String(server.worlds) + " worlds"
                                      + (server.password ? ", password" : server.open ? ", open" : ", accounts only")}}));
    const bool searching = browse_->searching.load();
    const int count = list.size();
    Pad(list);
    return Object({{"ok", true}, {"searching", searching}, {"servers", list}, {"count", count},
                   {"message", searching ? juce::String("Searching the local network...")
                                         : count == 0 ? juce::String("No servers answered on the local network.")
                                                      : juce::String(count) + " found."}});
}

Message MultiplayerClient::Status() const
{
    const auto state = lobby_ ? lobby_->ConnectionState() : LobbyClient::State::disconnected;
    const int permissions = state == LobbyClient::State::ready ? lobby_->Permissions() : 0;
    const bool architect = (permissions & permissionArchitect) != 0, admin = (permissions & permissionAdmin) != 0,
               moderator = (permissions & permissionModerator) != 0;
    const bool signedIn = state == LobbyClient::State::ready;
    auto result = Object({{"ok", true}, {"signedIn", signedIn}, {"inLobby", signedIn && here_ == "lobby"},
                          {"inWorld", signedIn && here_.isNotEmpty() && here_ != "lobby"}, {"state", StateName(state)}, {"architect", architect}, {"admin", admin},
                          {"moderator", moderator}, {"staff", architect || admin || moderator}, {"here", here_},
                          {"joining", joining_}, {"notice", notice_}, {"lobbyWorld", hasLobbyWorld_}});
    juce::String message = notice_;
    if (lobby_) {
        Put(result, "reason", lobby_->Reason());
        Put(result, "server", lobby_->ServerName());
        Put(result, "address", lobby_->Settings().address);
        Put(result, "port", lobby_->Settings().port);
        Put(result, "player", lobby_->Settings().player);
        if (state == LobbyClient::State::connecting) message = "Connecting to " + lobby_->Settings().address + "...";
        else if (state == LobbyClient::State::ready && message.isEmpty())
            message = "Signed in to " + lobby_->ServerName() + " as " + lobby_->Settings().player + ".";
    }
    Put(result, "message", message);
    juce::StringArray roles;
    if (architect) roles.add("World Architect");
    if (admin) roles.add("Server Administrator");
    if (moderator) roles.add("Moderator");
    Put(result, "roles", roles.isEmpty() ? juce::String("Player") : roles.joinIntoString(", "));

    juce::Array<juce::var> worlds;
    for (auto world : worlds_) {
        const auto run = world["state"].toString();
        const bool running = run == "running";
        auto line = world["name"].toString() + "  -  ";
        if (running) line << "running, " << Players(static_cast<int>(world["players"]));
        else if (run == "starting") {
            const auto stage = world["stage"].toString();
            line << "starting" << (stage.isEmpty() ? juce::String() : ": " + stage) << " (" << static_cast<int>(world["seconds"]) << " s)";
        }
        else if (run == "failed") line << "failed";
        else if (run == "stopping") line << "stopping";
        else line << "asleep, starts when entered";
        Put(world, "line", line);
        worlds.add(world);
    }
    Pad(worlds);
    Put(result, "worlds", worlds);
    juce::Array<juce::var> players;
    for (auto player : players_) {
        Put(player, "line", player["name"].toString() + "  -  " + player["where"].toString());
        players.add(player);
    }
    Pad(players);
    Put(result, "players", players);
    juce::Array<juce::var> incidents;
    for (auto incident : incidents_) {
        Put(incident, "line", "[" + incident["state"].toString() + "] " + incident["reporter"].toString() + " about "
                                  + incident["player"].toString() + ": " + incident["text"].toString().substring(0, 80));
        incidents.add(incident);
    }
    Pad(incidents);
    Put(result, "incidents", incidents);
    juce::Array<juce::var> audit;
    for (auto entry : audit_) {
        Put(entry, "line", entry["time"].toString().substring(11) + "  " + entry["by"].toString() + ": "
                               + entry["action"].toString() + " " + entry["subject"].toString());
        audit.add(entry);
    }
    Pad(audit);
    Put(result, "audit", audit);
    juce::Array<juce::var> plans;
    for (auto plan : plans_) {
        Put(plan, "line", plan["worldName"].toString() + " / " + plan["region"].toString() + ": " + plan["project"].toString());
        plans.add(plan);
    }
    Pad(plans);
    Put(result, "plans", plans);
    return result;
}

void MultiplayerClient::Drop(const juce::String& notice)
{
    lobby_.reset();
    worlds_.clear(); players_.clear(); incidents_.clear(); audit_.clear(); plans_.clear();
    pending_.clear();
    joining_ = {}; here_ = {};
    enterLobbyWhenReady_ = false;
    hasLobbyWorld_ = false;
    actionId_ = 0;
    notice_ = notice;
    stopTimer();
}

// {address, port} typed by the player, or {from:"lan"|"saved", index}; {player, password | secret, enterLobby}.
Message MultiplayerClient::Connect(const Message& argument)
{
    const auto text = [&argument](const char* key) { return Get(argument, key).toString().trim(); };
    auto address = text("address");
    int port = text("port").getIntValue();
    if (const auto from = text("from"); from.isNotEmpty()) {
        const auto list = from == "lan" ? Found() : Servers();
        const auto servers = Get(list, "servers");
        const int index = static_cast<int>(Get(argument, "index"));
        if (!servers.isArray() || index < 0 || index >= servers.size()) return Failure("There is no server in that place.");
        address = servers[index]["address"].toString();
        port = static_cast<int>(servers[index]["port"]);
    }
    LobbySettings settings{address, port, text("player"), text("secret")};
    if (settings.secret.isEmpty()) settings.secret = JoinSecret(Get(argument, "password").toString());
    Drop({});
    const auto refuse = [this](const juce::String& why) { notice_ = why; return Failure(why); };
    if (!Address(address, port)) return refuse("Give a server address and port.");
    if (!Identifier(settings.player)) return refuse("Choose a player name of letters, digits, - _ and . only.");
    lobby_ = std::make_unique<LobbyClient>(std::move(settings));
    recorded_ = false;
    juce::String error;
    if (!lobby_->Connect(error)) { lobby_.reset(); return refuse(error); }
    connectingSinceMs_ = juce::Time::currentTimeMillis();
    enterLobbyWhenReady_ = static_cast<bool>(Get(argument, "enterLobby"));
    if (juce::MessageManager::getInstanceWithoutCreating() != nullptr) startTimerHz(30);
    return Object({{"ok", true}, {"state", "connecting"}});
}

// An administrative action on an item of the lists in `status`, chosen by its place: {operation, world? , playerIndex?,
// worldIndex?, incidentIndex?, ...the operation's own fields}. The server decides whether it is allowed.
Message MultiplayerClient::Act(const Message& argument)
{
    if (!lobby_ || lobby_->ConnectionState() != LobbyClient::State::ready) return Failure("Not signed in to a server.");
    const auto operation = Get(argument, "operation").toString();
    auto arguments = Object();
    if (const auto* given = argument.getDynamicObject())
        for (const auto& property : given->getProperties())
            arguments.getDynamicObject()->setProperty(property.name, property.value);
    const auto pick = [&](const char* key, const juce::Array<juce::var>& list, const char* field, const char* into) {
        const auto place = Get(argument, key);
        if (place.isVoid()) return true;
        const int index = static_cast<int>(place);
        if (index < 0 || index >= list.size()) return false;
        Put(arguments, into, list[index][field]);
        return true;
    };
    if (!pick("worldIndex", worlds_, "id", "world") || !pick("playerIndex", players_, "name", "player")
        || !pick("incidentIndex", incidents_, "id", "id") || !pick("planIndex", plans_, "id", "id")) {
        notice_ = "Nothing is selected there.";
        return Failure(notice_);
    }
    actionId_ = lobby_->Request(operation, arguments);
    notice_ = "Working...";
    return actionId_ != 0 ? Object({{"ok", true}}) : Failure("The server could not be asked.");
}

Message MultiplayerClient::Call(const juce::String& operation, const Message& argument)
{
    const auto text = [&argument](const char* key) { return Get(argument, key).toString(); };
    const auto address = text("address").trim();
    const int port = text("port").getIntValue();

    if (operation == "servers.list") return Servers();
    if (operation == "servers.save") {
        // Without an address, the server signed in to.
        const bool current = address.isEmpty() && lobby_ != nullptr;
        const auto at = current ? lobby_->Settings().address : address;
        const int on = current ? lobby_->Settings().port : port;
        if (!Address(at, on)) return Failure("Give a server address and port.");
        return Remember(at, on, current ? lobby_->ServerName() : text("name"), Get(argument, "favorite"), false)
            ? Servers() : Failure("The server list could not be saved.");
    }
    if (operation == "servers.forget") {
        auto servers = Book();
        const auto place = Get(argument, "index");
        if (!place.isVoid()) {
            if (static_cast<int>(place) >= 0 && static_cast<int>(place) < servers.size()) servers.remove(static_cast<int>(place));
        } else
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
    if (operation == "lan.found") return Found();
    if (operation == "lobby.connect") return Connect(argument);
    if (operation == "lobby.leave") {
        Drop("You left the server.");
        return Object({{"ok", true}, {"state", "disconnected"}});
    }
    if (operation == "lobby.status") return Status();
    if (operation == "lobby.join") { // {world:"lobby" | id} or {index} into status.worlds
        if (!lobby_ || lobby_->ConnectionState() != LobbyClient::State::ready) return Failure("Not signed in to a server.");
        auto world = text("world");
        auto name = world == "lobby" ? juce::String("the server lobby") : world;
        const auto place = Get(argument, "index");
        const int index = place.isVoid() ? -1 : static_cast<int>(place);
        for (int i = 0; i < worlds_.size(); ++i)
            if (i == index || worlds_[i]["id"].toString() == world) {
                world = worlds_[i]["id"].toString();
                name = worlds_[i]["name"].toString();
                break;
            }
        if (world.isEmpty()) { notice_ = "There is no world in that place."; return Failure(notice_); }
        joining_ = world;
        joiningName_ = name;
        lastEnterMs_ = 0;
        pending_.erase("enter");
        notice_ = "Entering " + name + "...";
        return Object({{"ok", true}});
    }
    if (operation == "lobby.cancel") {
        joining_ = {};
        pending_.erase("enter");
        notice_ = {};
        return Object({{"ok", true}});
    }
    if (operation == "lobby.act") return Act(argument);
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

// Keeps the lists current and drives an entry in progress, one request of each kind at a time.
void MultiplayerClient::Refresh()
{
    const auto now = juce::Time::currentTimeMillis();
    const auto ask = [this](const juce::String& operation, const Message& arguments = {}) {
        if (pending_.count(operation) == 0)
            if (const int id = lobby_->Request(operation, arguments); id != 0) pending_[operation] = id;
    };
    if (now - lastWorldsMs_ >= worldsEveryMs) {
        lastWorldsMs_ = now;
        ask("worlds");
    }
    // The records a permission gives access to. The interval restarts for every role, or one without a record list of its
    // own would ask on every pump and be dropped for flooding.
    if (lobby_->Permissions() != 0 && now - lastRecordsMs_ >= recordsEveryMs) {
        lastRecordsMs_ = now;
        ask("plans");
        if ((lobby_->Permissions() & (permissionAdmin | permissionModerator)) != 0) {
            ask("players");
            ask("incidents");
            ask("audit");
        }
    }
    if (joining_.isNotEmpty() && now - lastEnterMs_ >= enterEveryMs) {
        lastEnterMs_ = now;
        ask("enter", Object({{"world", joining_}}));
    }
}

void MultiplayerClient::Collect()
{
    const auto take = [this](const char* operation) {
        const auto found = pending_.find(operation);
        if (found == pending_.end()) return Message{};
        auto reply = lobby_->TakeReply(found->second);
        if (reply.isObject()) pending_.erase(found);
        return reply;
    };
    const auto list = [&take](const char* operation, const char* field, juce::Array<juce::var>& into) {
        const auto reply = take(operation);
        if (!reply.isObject()) return Message{};
        const auto data = Get(reply, "data");
        const auto items = Get(data, field);
        if (const auto* array = items.getArray()) into = *array;
        return data;
    };
    if (const auto data = list("worlds", "worlds", worlds_); data.isObject()) hasLobbyWorld_ = static_cast<bool>(Get(data, "lobby"));
    list("players", "players", players_);
    list("incidents", "incidents", incidents_);
    list("audit", "audit", audit_);
    list("plans", "plans", plans_);

    if (actionId_ != 0) {
        const auto reply = lobby_->TakeReply(actionId_);
        if (reply.isObject()) {
            actionId_ = 0;
            notice_ = static_cast<bool>(Get(reply, "ok")) ? juce::String("Done.") : Get(reply, "error").toString();
            const auto data = Get(reply, "data");
            if (const auto key = Get(data, "key").toString(); key.isNotEmpty())
                notice_ = "Key for " + Get(data, "player").toString() + ": " + key + " (they sign in with it as the password)";
            lastWorldsMs_ = lastRecordsMs_ = 0;
        }
    }
    const auto entry = take("enter");
    if (!entry.isObject() || joining_.isEmpty()) return;
    if (!static_cast<bool>(Get(entry, "ok"))) {
        notice_ = Get(entry, "error").toString();
        joining_ = {};
        return;
    }
    const auto data = Get(entry, "data");
    if (Get(data, "state").toString() != "ready") {
        const auto stage = Get(data, "stage").toString();
        notice_ = "Starting " + joiningName_ + (stage.isEmpty() ? juce::String() : ": " + stage) + "... ("
                + juce::String(static_cast<int>(Get(data, "seconds"))) + " s)";
        return;
    }
    Entry ready;
    ready.host = lobby_->Settings().address;
    ready.port = static_cast<int>(Get(data, "port"));
    ready.world = Get(data, "world").toString();
    ready.player = lobby_->Settings().player;
    ready.ticket = Get(data, "ticket").toString();
    ready.name = joiningName_;
    ready.lobby = joining_ == "lobby";
    here_ = ready.lobby ? juce::String("lobby") : ready.world;
    joining_ = {};
    notice_ = {};
    if (onEnter) onEnter(ready);
}

void MultiplayerClient::Pump()
{
    if (!lobby_) return;
    lobby_->Pump();
    const auto state = lobby_->ConnectionState();
    if (state == LobbyClient::State::connecting) {
        if (juce::Time::currentTimeMillis() - connectingSinceMs_ > connectTimeoutMs)
            Drop("No server answered at " + lobby_->Settings().address + ":" + juce::String(lobby_->Settings().port) + ".");
        return;
    }
    if (state == LobbyClient::State::rejected) { Drop(Refusal(lobby_->Reason())); return; }
    if (state == LobbyClient::State::disconnected) { Drop("The connection to the server was lost."); return; }
    if (!recorded_) {
        recorded_ = true;
        notice_ = {};
        Remember(lobby_->Settings().address, lobby_->Settings().port, lobby_->ServerName(), {}, true);
    }
    Collect();
    if (!lobby_) return;
    if (enterLobbyWhenReady_ && lastWorldsMs_ != 0 && pending_.count("worlds") == 0) {
        enterLobbyWhenReady_ = false;
        if (hasLobbyWorld_) Call("lobby.join", Object({{"world", "lobby"}}));
    }
    Refresh();
}
} // namespace ce::gameplay
