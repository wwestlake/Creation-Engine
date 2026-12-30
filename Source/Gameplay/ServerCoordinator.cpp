#include "Gameplay/ServerCoordinator.h"

namespace ce::gameplay
{
namespace
{
constexpr int maximumSettingsBytes = 16 * 1024;
constexpr int admissionMs = 15000;
constexpr int stopGraceMs = 60000;

std::int64_t NowMs() { return juce::Time::currentTimeMillis(); }

bool ReadJson(const juce::File& file, juce::var& value)
{
    if (!file.existsAsFile() || file.getSize() > 64 * 1024) return false;
    value = juce::JSON::parse(file.loadFileAsString());
    return value.isObject();
}

// A game-defined settings object: absent, or a JSON object of a bounded size.
bool Settings(const juce::var& value)
{
    return value.isVoid() || (value.getDynamicObject() != nullptr
        && juce::JSON::toString(value, true).getNumBytesAsUTF8() <= maximumSettingsBytes);
}

bool Label(const juce::String& text, int maximum, bool allowEmpty)
{
    if (text.length() > maximum || (!allowEmpty && text.trim().isEmpty())) return false;
    for (auto c = text.getCharPointer(); !c.isEmpty(); ++c)
        if (*c < 32 && *c != '\n') return false;
    return true;
}

// Applies the world fields present in `from`; false when any of them is not acceptable.
template <typename World>
bool Apply(World& world, const juce::var& from, juce::String& error)
{
    const auto has = [&from](const char* key) { return from.getDynamicObject() != nullptr && from.getDynamicObject()->hasProperty(key); };
    if (has("name")) world.name = from["name"].toString().trim();
    if (has("description")) world.description = from["description"].toString();
    if (has("capacity")) world.capacity = static_cast<int>(from["capacity"]);
    if (has("autostart")) world.autostart = static_cast<bool>(from["autostart"]);
    if (has("generation")) world.generation = from["generation"];
    if (has("gameplay")) world.gameplay = from["gameplay"];
    if (!Label(world.name, 64, false)) error = "A world needs a name of up to 64 characters.";
    else if (!Label(world.description, 512, true)) error = "A world description is at most 512 characters.";
    else if (world.capacity < 1 || world.capacity > maximumConnections) error = "A world holds 1 to " + juce::String(maximumConnections) + " players.";
    else if (!Settings(world.generation) || !Settings(world.gameplay)) error = "World settings must be a JSON object of at most 16 KiB.";
    return error.isEmpty();
}
} // namespace

ServerCoordinator::ServerCoordinator(CoordinatorConfig config) : config_(std::move(config)), access_(std::make_shared<ServerAccess>()) {}
ServerCoordinator::~ServerCoordinator() = default;

bool ServerCoordinator::Start(juce::String& error)
{
    if (const auto made = config_.directory.createDirectory(); made.failed()) { error = made.getErrorMessage(); return false; }
    const auto accessFile = config_.directory.getChildFile("access.json");
    if (!access_->Load(accessFile, error)) return false;
    if (!accessFile.existsAsFile() && !access_->Save(error)) return false;
    authenticate_ = DevelopmentIdentities(config_.directory.getChildFile("credentials.json"), error, access_);
    if (!authenticate_) return false;
    if (!LoadLimits(error) || !LoadWorlds(error)) return false;
    transport_ = std::make_unique<Transport>();
    if (!transport_->Listen(config_.bind, config_.port, maximumConnections, error)) return false;
    for (auto& [id, world] : worlds_) {
        juce::String problem;
        if (world.autostart && !world.host->Status().live() && !StartWorld(world, problem))
            juce::Logger::writeToLog("[coordinator] could not start world " + id + ": " + problem);
    }
    return true;
}

int ServerCoordinator::Port() const { return transport_ ? transport_->Port() : 0; }

bool ServerCoordinator::LoadLimits(juce::String& error)
{
    const auto file = config_.directory.getChildFile("server.json");
    if (!file.existsAsFile()) return SaveLimits(error);
    juce::var data;
    if (!ReadJson(file, data)) { error = "server.json is not a JSON object."; return false; }
    const auto number = [&data](const char* key, int fallback) { return data[key].isVoid() ? fallback : static_cast<int>(data[key]); };
    maxActiveWorlds_ = number("maxActiveWorlds", maxActiveWorlds_);
    idleStopMinutes_ = number("idleStopMinutes", idleStopMinutes_);
    firstWorldPort_ = number("firstWorldPort", firstWorldPort_);
    if (!data["provider"].isVoid()) provider_ = data["provider"].toString();
    if (maxActiveWorlds_ < 1 || maxActiveWorlds_ > maximumWorlds || idleStopMinutes_ < 0 || firstWorldPort_ < 0
        || firstWorldPort_ > 65000 || (provider_ != "sqlite" && provider_ != "rocksdb" && provider_ != "memory")) {
        error = "server.json holds a limit outside its range.";
        return false;
    }
    return true;
}

bool ServerCoordinator::SaveLimits(juce::String& error) const
{
    const auto value = Object({{"maxActiveWorlds", maxActiveWorlds_}, {"idleStopMinutes", idleStopMinutes_},
                               {"firstWorldPort", firstWorldPort_}, {"provider", provider_}});
    if (config_.directory.getChildFile("server.json").replaceWithText(juce::JSON::toString(value))) return true;
    error = "Could not write server.json.";
    return false;
}

bool ServerCoordinator::LoadWorlds(juce::String& error)
{
    for (const auto& directory : config_.directory.getChildFile("worlds").findChildFiles(juce::File::findDirectories, false)) {
        const auto id = directory.getFileName();
        juce::var data;
        if (!Identifier(id) || !ReadJson(directory.getChildFile("world.json"), data)) continue;
        World world;
        world.id = id;
        juce::String problem;
        if (!Apply(world, data, problem)) {
            juce::Logger::writeToLog("[coordinator] ignoring world " + id + ": " + problem);
            continue;
        }
        if (static_cast<int>(worlds_.size()) >= maximumWorlds) { error = "Too many worlds in the server directory."; return false; }
        world.host = std::make_unique<hosting::LocalServerHost>(directory.getChildFile("run"));
        worlds_.emplace(id, std::move(world));
    }
    return true;
}

bool ServerCoordinator::SaveWorld(const World& world, juce::String& error) const
{
    auto value = Object({{"name", world.name}, {"description", world.description}, {"capacity", world.capacity},
                         {"autostart", world.autostart}});
    if (!world.generation.isVoid()) Put(value, "generation", world.generation);
    if (!world.gameplay.isVoid()) Put(value, "gameplay", world.gameplay);
    const auto directory = WorldDirectory(world.id);
    if (directory.createDirectory().wasOk() && directory.getChildFile("world.json").replaceWithText(juce::JSON::toString(value))) return true;
    error = "Could not write the world's configuration.";
    return false;
}

int ServerCoordinator::ActiveWorlds() const
{
    int count = 0;
    for (const auto& [id, world] : worlds_) count += world.host->Status().live() ? 1 : 0;
    return count;
}

int ServerCoordinator::FreeWorldPort() const
{
    const int first = firstWorldPort_ > 0 ? firstWorldPort_ : Port() + 1;
    for (int port = first; port < first + maximumWorlds && port <= 65535; ++port) {
        bool used = false;
        for (const auto& [id, world] : worlds_) {
            const auto status = world.host->Status();
            used = used || (status.live() && status.port == port);
        }
        // A starting world has not reported its port yet, so the port it was given is remembered beside it.
        for (const auto& [id, world] : worlds_)
            used = used || (world.host->Status().live() && world.host->RunDirectory().getChildFile("port").loadFileAsString().getIntValue() == port);
        if (!used && juce::DatagramSocket().bindToPort(port)) return port;
    }
    return 0;
}

bool ServerCoordinator::StartWorld(World& world, juce::String& error)
{
    if (world.host->Status().live()) return true;
    if (ActiveWorlds() >= maxActiveWorlds_) {
        error = "The server is already running its limit of " + juce::String(maxActiveWorlds_) + " worlds.";
        return false;
    }
    const int port = FreeWorldPort();
    if (port == 0) { error = "No port is free for another world."; return false; }
    const auto run = world.host->RunDirectory();
    if (const auto made = run.createDirectory(); made.failed()) { error = made.getErrorMessage(); return false; }
    // The key that signs this run's entry tickets. It reaches the world's process as a file, never on a command line.
    const auto key = run.getChildFile("tickets.key");
    if (!key.replaceWithText(juce::Uuid().toString() + juce::Uuid().toString())) { error = "Could not write the world's ticket key."; return false; }
    run.getChildFile("port").replaceWithText(juce::String(port));

    hosting::LocalServerConfig config;
    config.executable = config_.executable;
    config.package = config_.package;
    config.world = world.id;
    config.bind = config_.bind;
    config.trustedNetwork = config_.trustedNetwork;
    config.port = port;
    config.maxPlayers = world.capacity;
    config.provider = provider_;
    if (!world.generation.isVoid() || !world.gameplay.isVoid()) {
        auto parameters = Object();
        if (!world.generation.isVoid()) Put(parameters, "generation", world.generation);
        if (!world.gameplay.isVoid()) Put(parameters, "gameplay", world.gameplay);
        config.sessionParameters = parameters;
    }
    config.extraArguments = config_.worldArguments;
    config.extraArguments.addArray({"--store", WorldDirectory(world.id).getChildFile("store").getFullPathName(),
                                    "--access", config_.directory.getChildFile("access.json").getFullPathName(),
                                    "--tickets", key.getFullPathName(), "--unattended"});
    world.emptySinceMs = 0;
    if (!world.host->Launch(config, error)) return false;
    juce::Logger::writeToLog("[coordinator] starting world " + world.id + " (" + world.name + ") on port " + juce::String(port));
    return true;
}

Message ServerCoordinator::Describe(const World& world, bool configuration) const
{
    const auto status = world.host->Status();
    auto value = Object({{"id", world.id}, {"name", world.name}, {"description", world.description},
                         {"capacity", world.capacity}, {"state", hosting::ToString(status.state)},
                         {"players", status.live() ? status.players : 0}});
    if (configuration) {
        Put(value, "autostart", world.autostart);
        if (!world.generation.isVoid()) Put(value, "generation", world.generation);
        if (!world.gameplay.isVoid()) Put(value, "gameplay", world.gameplay);
        if (status.error.isNotEmpty()) Put(value, "error", status.error);
    }
    return value;
}

Message ServerCoordinator::Perform(const Identity& who, const juce::String& operation, const Message& arguments, juce::String& error)
{
    const auto may = [&](int permission) {
        if ((who.permissions & permission) != 0) return true;
        error = "You do not have permission to do that on this server.";
        return false;
    };
    const auto text = [&arguments](const char* key) { return arguments[key].toString(); };
    const auto find = [&]() -> World* {
        const auto found = worlds_.find(text("world"));
        if (found != worlds_.end()) return &found->second;
        error = "This server has no such world.";
        return nullptr;
    };
    const bool builds = (who.permissions & permissionArchitect) != 0;

    if (operation == "worlds") {
        juce::Array<juce::var> list;
        for (const auto& [id, world] : worlds_) list.add(Describe(world, builds || (who.permissions & permissionAdmin) != 0));
        return Object({{"worlds", list}});
    }
    if (operation == "enter") {
        auto* world = find();
        if (!world) return {};
        const auto status = world->host->Status();
        if (status.state == hosting::ServerState::running && status.port > 0) {
            const auto key = world->host->RunDirectory().getChildFile("tickets.key").loadFileAsString().trim();
            world->emptySinceMs = 0;
            return Object({{"state", "ready"}, {"world", world->id}, {"port", status.port},
                           {"ticket", WorldTicket(key, who.playerId, who.permissions)}});
        }
        if (status.state == hosting::ServerState::stopping) return Object({{"state", "stopping"}});
        if (!status.live() && !StartWorld(*world, error)) return {};
        return Object({{"state", "starting"}});
    }
    if (operation == "create") {
        if (!may(permissionArchitect)) return {};
        if (static_cast<int>(worlds_.size()) >= maximumWorlds) { error = "This server holds its limit of worlds."; return {}; }
        World world;
        world.id = "w-" + juce::Uuid().toString().substring(0, 12);
        if (!Apply(world, arguments, error) || !SaveWorld(world, error)) return {};
        world.host = std::make_unique<hosting::LocalServerHost>(WorldDirectory(world.id).getChildFile("run"));
        const auto id = world.id;
        const auto& added = worlds_.emplace(id, std::move(world)).first->second;
        juce::Logger::writeToLog("[coordinator] " + who.playerId + " created world " + id);
        return Describe(added, true);
    }
    if (operation == "update") {
        if (!may(permissionArchitect)) return {};
        auto* world = find();
        if (!world) return {};
        World changed;
        changed.id = world->id; changed.name = world->name; changed.description = world->description;
        changed.capacity = world->capacity; changed.autostart = world->autostart;
        changed.generation = world->generation; changed.gameplay = world->gameplay;
        if (!Apply(changed, arguments, error) || !SaveWorld(changed, error)) return {};
        world->name = changed.name; world->description = changed.description; world->capacity = changed.capacity;
        world->autostart = changed.autostart; world->generation = changed.generation; world->gameplay = changed.gameplay;
        return Describe(*world, true); // capacity and settings apply from the world's next start
    }
    if (operation == "start" || operation == "stop" || operation == "restart") {
        if (!may(permissionAdmin | permissionArchitect)) return {};
        auto* world = find();
        if (!world) return {};
        if (operation != "start" && !world->host->Stop(stopGraceMs, error)) return {};
        if (operation != "stop" && !StartWorld(*world, error)) return {};
        juce::Logger::writeToLog("[coordinator] " + who.playerId + ": " + operation + " " + world->id);
        return Describe(*world, true);
    }
    if (operation == "backup" || operation == "delete") {
        if (!may(operation == "backup" ? permissionAdmin : permissionArchitect)) return {};
        auto* world = find();
        if (!world) return {};
        if (world->host->Status().live()) { error = "Stop the world first."; return {}; }
        const auto stamp = juce::Time::getCurrentTime().formatted("%Y%m%d-%H%M%S");
        if (operation == "backup") {
            const auto target = config_.directory.getChildFile("backups").getChildFile(world->id).getChildFile(stamp);
            target.getParentDirectory().createDirectory();
            if (!WorldDirectory(world->id).copyDirectoryTo(target)) { error = "The backup could not be written."; return {}; }
            return Object({{"backup", stamp}});
        }
        const auto target = config_.directory.getChildFile("removed").getChildFile(world->id + "-" + stamp);
        target.getParentDirectory().createDirectory();
        const auto id = world->id;
        if (!WorldDirectory(id).moveFileTo(target)) { error = "The world's files could not be moved aside."; return {}; }
        worlds_.erase(id);
        juce::Logger::writeToLog("[coordinator] " + who.playerId + " removed world " + id);
        return Object({{"removed", id}});
    }
    if (operation == "server") {
        if (!may(permissionAdmin)) return {};
        auto settings = access_->Get();
        const auto has = [&arguments](const char* key) { return arguments.getDynamicObject() != nullptr && arguments.getDynamicObject()->hasProperty(key); };
        if (has("name")) settings.name = text("name");
        if (has("password")) settings.password = text("password");
        if (has("announce")) settings.announce = static_cast<bool>(arguments["announce"]);
        if (has("join") && !ServerAccess::FromString(text("join"), settings.join)) { error = "Unknown join rule."; return {}; }
        const int active = has("maxActiveWorlds") ? static_cast<int>(arguments["maxActiveWorlds"]) : maxActiveWorlds_;
        const int idle = has("idleStopMinutes") ? static_cast<int>(arguments["idleStopMinutes"]) : idleStopMinutes_;
        if (active < 1 || active > maximumWorlds || idle < 0) { error = "A server limit is outside its range."; return {}; }
        if (!access_->Set(settings, error) || !access_->Save(error)) return {};
        maxActiveWorlds_ = active; idleStopMinutes_ = idle;
        if (!SaveLimits(error)) return {};
        return Object({{"name", settings.name}, {"join", ServerAccess::ToString(settings.join)}, {"announce", settings.announce},
                       {"maxActiveWorlds", maxActiveWorlds_}, {"idleStopMinutes", idleStopMinutes_}});
    }
    if (operation == "ban" || operation == "unban") {
        if (!may(permissionModerator)) return {};
        const auto player = text("player");
        if (!Identifier(player) || player == who.playerId) { error = "Name another player."; return {}; }
        access_->Ban(player, operation == "ban");
        if (!access_->Save(error)) return {};
        juce::Logger::writeToLog("[coordinator] " + who.playerId + ": " + operation + " " + player);
        if (operation == "ban")
            for (const auto& [connection, client] : clients_)
                if (client.identity.playerId == player) Deny(connection, "banned");
        juce::Array<juce::var> banned;
        for (const auto& name : access_->Get().banned) banned.add(name);
        return Object({{"banned", banned}});
    }
    error = "Unknown lobby operation.";
    return {};
}

void ServerCoordinator::Send(ConnectionId connection, const Message& message)
{
    transport_->Send(connection, Lane::control, Encode(message));
}

void ServerCoordinator::Deny(ConnectionId connection, const juce::String& reason)
{
    Send(connection, Object({{"type", "rejected"}, {"reason", reason}}));
    transport_->Disconnect(connection);
}

void ServerCoordinator::Event(const Transport::Event& event)
{
    if (event.kind == Transport::Event::Kind::connected) {
        auto& client = clients_[event.connection];
        client.challenge = juce::Uuid().toString();
        client.openedMs = NowMs();
        Send(event.connection, Object({{"type", "challenge"}, {"version", protocolVersion}, {"world", lobbyWorldName},
                                       {"challenge", client.challenge}, {"server", access_->Get().name}}));
        return;
    }
    const auto found = clients_.find(event.connection);
    if (found == clients_.end()) return;
    if (event.kind == Transport::Event::Kind::disconnected) { clients_.erase(found); return; }
    auto& client = found->second;
    if (NowMs() - client.budgetStartMs >= 1000) { client.budgetStartMs = NowMs(); client.budget = 0; }
    const auto message = Decode(event.bytes, 48 * 1024);
    if (++client.budget > 20 || !message || event.lane != Lane::control) { Deny(event.connection, "message_budget"); return; }
    const auto type = Get(*message, "type").toString();
    if (!client.admitted) {
        const auto claim = Text(Get(*message, "player"), 64), proof = Text(Get(*message, "proof"), 64);
        std::optional<Identity> identity;
        if (type == "hello" && claim && proof && Identifier(*claim)
            && Integer(Get(*message, "version"), protocolVersion, protocolVersion))
            identity = authenticate_(client.challenge, lobbyWorldName, *claim, *proof);
        if (!identity) {
            juce::Logger::writeToLog("[coordinator] sign-in refused for " + (claim ? *claim : juce::String("?")));
            Deny(event.connection, "invalid_identity");
            return;
        }
        client.identity = *identity;
        client.admitted = true;
        juce::Logger::writeToLog("[coordinator] " + identity->playerId + " entered the lobby");
        Send(event.connection, Object({{"type", "welcome"}, {"version", protocolVersion}, {"player", identity->playerId},
                                       {"permissions", identity->permissions}, {"server", access_->Get().name}}));
        return;
    }
    if (type != "request") { Deny(event.connection, "protocol"); return; }
    juce::String error;
    const auto data = Perform(client.identity, Get(*message, "operation").toString(), Get(*message, "arguments"), error);
    auto reply = Object({{"type", "reply"}, {"id", Get(*message, "id")}, {"ok", error.isEmpty()}});
    if (error.isNotEmpty()) Put(reply, "error", error);
    else Put(reply, "data", data);
    Send(event.connection, reply);
}

void ServerCoordinator::Watch()
{
    const auto now = NowMs();
    if (now - lastWatchMs_ < 1000) return;
    lastWatchMs_ = now;
    for (auto& [id, world] : worlds_) {
        const auto status = world.host->Status();
        if (status.state != hosting::ServerState::running || status.players > 0 || world.autostart || idleStopMinutes_ == 0) {
            world.emptySinceMs = 0;
            continue;
        }
        if (world.emptySinceMs == 0) world.emptySinceMs = now;
        else if (now - world.emptySinceMs >= idleStopMinutes_ * 60000LL) {
            juce::String error;
            world.host->RequestStop(error);
            world.emptySinceMs = 0;
            juce::Logger::writeToLog("[coordinator] stopping idle world " + id);
        }
    }
    std::vector<ConnectionId> late;
    for (const auto& [connection, client] : clients_)
        if (!client.admitted && now - client.openedMs > admissionMs) late.push_back(connection);
    for (const auto connection : late) Deny(connection, "admission_timeout");
}

void ServerCoordinator::Pump()
{
    if (!transport_) return;
    transport_->Pump([this](const Transport::Event& event) { Event(event); });
    Watch();
}

void ServerCoordinator::Stop(int graceMs)
{
    juce::String error;
    for (auto& [id, world] : worlds_) world.host->RequestStop(error);
    for (auto& [id, world] : worlds_)
        if (!world.host->Stop(graceMs, error)) juce::Logger::writeToLog("[coordinator] " + id + ": " + error);
}

void ServerCoordinator::Totals(int& players, int& capacity, int& worlds) const
{
    players = capacity = 0;
    worlds = static_cast<int>(worlds_.size());
    for (const auto& [id, world] : worlds_) {
        const auto status = world.host->Status();
        players += status.live() ? status.players : 0;
        capacity += world.capacity;
    }
}
} // namespace ce::gameplay
