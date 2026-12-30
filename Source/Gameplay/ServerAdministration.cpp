// The coordinator's player management (Gameplay/ServerCoordinator.h): who is connected and where, complaints and incident
// records, permissions, and the audit record of every privileged action. Each check is made here, on the server.
//
//   <server directory>/incidents.json   complaints and how they were resolved
//   <server directory>/audit.log        one JSON object a line, oldest first
#include "Gameplay/ServerCoordinator.h"

#ifdef _WIN32
extern "C" unsigned char __stdcall SystemFunction036(void* buffer, unsigned long length); // RtlGenRandom
#endif

namespace ce::gameplay
{
namespace
{
// Sixteen characters a person can copy (no 0/O or 1/I), 80 bits from the system's cryptographic generator: XXXX-XXXX-XXXX-XXXX.
juce::String AccountKey()
{
    unsigned char bytes[16]{};
#ifdef _WIN32
    if (SystemFunction036(bytes, static_cast<unsigned long>(sizeof(bytes))) == 0) return {};
#else
    juce::FileInputStream random(juce::File("/dev/urandom"));
    if (!random.openedOk() || random.read(bytes, sizeof(bytes)) != static_cast<int>(sizeof(bytes))) return {};
#endif
    static constexpr char alphabet[] = "23456789ABCDEFGHJKLMNPQRSTUVWXYZ";
    juce::String key;
    for (int i = 0; i < 16; ++i) {
        if (i != 0 && i % 4 == 0) key << "-";
        key << juce::String::charToString(static_cast<juce::juce_wchar>(alphabet[bytes[i] % 32]));
    }
    return key;
}

constexpr int maximumIncidents = 500;
constexpr int shownRecords = 32;
constexpr int maximumReportCharacters = 500;

juce::String Now() { return juce::Time::getCurrentTime().formatted("%Y-%m-%d %H:%M:%S"); }

// Player text kept on one line: control characters become spaces.
juce::String Clean(const juce::String& text, int maximum)
{
    juce::String result;
    for (auto c = text.getCharPointer(); !c.isEmpty() && result.length() < maximum; ++c)
        result += *c < 32 ? juce::juce_wchar(' ') : *c;
    return result.trim();
}

juce::Array<juce::var> Incidents(const juce::File& file)
{
    if (!file.existsAsFile() || file.getSize() > 1024 * 1024) return {};
    const auto document = juce::JSON::parse(file.loadFileAsString());
    const auto* list = document.getArray();
    return list != nullptr ? *list : juce::Array<juce::var>{};
}

int RoleBit(const juce::String& role)
{
    if (role == "architect") return permissionArchitect;
    if (role == "admin") return permissionAdmin;
    if (role == "moderator") return permissionModerator;
    return 0;
}
} // namespace

bool ServerCoordinator::Reauthenticate(juce::String& error)
{
    auto identities = DevelopmentIdentities(config_.directory.getChildFile("credentials.json"), error, access_);
    if (!identities) return false;
    authenticate_ = std::move(identities);
    return true;
}

void ServerCoordinator::Audit(const juce::String& who, const juce::String& action, const juce::String& subject) const
{
    const auto entry = Object({{"time", Now()}, {"by", who}, {"action", action}, {"subject", subject}});
    if (!config_.directory.getChildFile("audit.log").appendText(juce::JSON::toString(entry, true) + "\n", false, false, "\n"))
        juce::Logger::writeToLog("[coordinator] the audit record could not be written.");
    juce::Logger::writeToLog("[coordinator] " + who + ": " + action + " " + subject);
}

// Everyone connected, and where: in a world, in the shared lobby, or signed in and not yet in either.
juce::Array<juce::var> ServerCoordinator::Players() const
{
    std::map<juce::String, juce::String> where;
    for (const auto& [connection, client] : clients_)
        if (client.admitted) where[client.identity.playerId] = "Connecting";
    for (const auto& [id, world] : worlds_) {
        const auto status = world.host->Status();
        if (!status.live()) continue;
        for (const auto& name : status.playerNames) where[name] = world.name;
    }
    juce::Array<juce::var> list;
    for (const auto& [name, place] : where) list.add(Object({{"name", name}, {"where", place}}));
    return list;
}

Message ServerCoordinator::Administer(const Identity& who, const juce::String& operation, const Message& arguments, juce::String& error)
{
    const auto text = [&arguments](const char* key) { return arguments[key].toString(); };
    const auto may = [&](int permission) {
        if ((who.permissions & permission) != 0) return true;
        error = "You do not have permission to do that on this server.";
        return false;
    };
    const auto incidentsFile = config_.directory.getChildFile("incidents.json");
    const auto save = [&](const juce::Array<juce::var>& incidents) {
        if (incidentsFile.replaceWithText(juce::JSON::toString(juce::var(incidents)))) return true;
        error = "The incident record could not be written.";
        return false;
    };

    // Regional planning: what an architect intends for a part of a world. A plan is a record, not construction.
    if (operation == "plans" || operation == "plan" || operation == "unplan") {
        if (!may(operation == "plans" ? allPermissions : permissionArchitect)) return {};
        const auto file = config_.directory.getChildFile("plans.json");
        auto plans = Incidents(file); // the same bounded list of records
        if (operation == "plan") {
            const auto world = worlds_.find(text("world"));
            const auto region = Clean(text("region"), 64), project = Clean(text("project"), 200);
            if (world == worlds_.end() || world->second.hall || region.isEmpty() || project.isEmpty()) {
                error = "Select a world and name the region and the project.";
                return {};
            }
            if (plans.size() >= maximumIncidents) { error = "This server holds its limit of plans."; return {}; }
            plans.add(Object({{"id", juce::Uuid().toString().substring(0, 8)}, {"time", Now()}, {"by", who.playerId},
                              {"world", world->first}, {"worldName", world->second.name}, {"region", region}, {"project", project}}));
        } else if (operation == "unplan") {
            for (int i = plans.size(); --i >= 0;)
                if (plans[i]["id"].toString() == text("id")) plans.remove(i);
        }
        if (operation != "plans") {
            if (!file.replaceWithText(juce::JSON::toString(juce::var(plans)))) { error = "The plan could not be written."; return {}; }
            Audit(who.playerId, operation == "plan" ? "record plan" : "remove plan", operation == "plan" ? text("world") : text("id"));
        }
        juce::Array<juce::var> latest;
        for (int i = plans.size(); --i >= 0 && latest.size() < shownRecords;) latest.add(plans[i]);
        return Object({{"plans", latest}});
    }
    if (operation == "report") { // anyone signed in may complain
        const auto player = text("player");
        const auto complaint = Clean(text("text"), maximumReportCharacters);
        if (!Identifier(player) || player == who.playerId || complaint.isEmpty()) { error = "Name another player and say what happened."; return {}; }
        auto incidents = Incidents(incidentsFile);
        int open = 0;
        for (const auto& entry : incidents)
            open += entry["reporter"].toString() == who.playerId && entry["state"].toString() == "open" ? 1 : 0;
        if (open >= 10) { error = "You already have ten reports waiting for a moderator."; return {}; }
        while (incidents.size() >= maximumIncidents) incidents.remove(0);
        const auto id = juce::Uuid().toString().substring(0, 8);
        incidents.add(Object({{"id", id}, {"time", Now()}, {"reporter", who.playerId}, {"player", player}, {"text", complaint},
                              {"state", "open"}}));
        if (!save(incidents)) return {};
        return Object({{"id", id}});
    }
    if (operation == "players") {
        if (!may(permissionAdmin | permissionModerator)) return {};
        return Object({{"players", Players()}});
    }
    if (operation == "incidents") {
        if (!may(permissionAdmin | permissionModerator)) return {};
        const auto all = Incidents(incidentsFile);
        juce::Array<juce::var> latest; // newest first
        for (int i = all.size(); --i >= 0 && latest.size() < shownRecords;) latest.add(all[i]);
        return Object({{"incidents", latest}});
    }
    if (operation == "resolve") {
        if (!may(permissionModerator)) return {};
        auto incidents = Incidents(incidentsFile);
        for (auto& entry : incidents)
            if (entry["id"].toString() == text("id") && entry["state"].toString() == "open") {
                Put(entry, "state", "resolved");
                Put(entry, "resolvedBy", who.playerId);
                Put(entry, "note", Clean(text("note"), maximumReportCharacters));
                if (!save(incidents)) return {};
                Audit(who.playerId, "resolve report", text("id"));
                return Object({{"id", text("id")}});
            }
        error = "There is no open report with that number.";
        return {};
    }
    if (operation == "audit") {
        if (!may(permissionAdmin | permissionModerator)) return {};
        const auto file = config_.directory.getChildFile("audit.log");
        juce::StringArray lines;
        if (file.existsAsFile()) file.readLines(lines);
        juce::Array<juce::var> latest;
        for (int i = lines.size(); --i >= 0 && latest.size() < shownRecords;)
            if (const auto entry = juce::JSON::parse(lines[i]); entry.isObject()) latest.add(entry);
        return Object({{"audit", latest}});
    }
    // Gives a player a named account, or a new key for one, so permissions can be granted to them. The key is shown to the
    // administrator once; the player types it as the server password. Only its JoinSecret is stored.
    if (operation == "account") {
        if (!may(permissionAdmin)) return {};
        const auto player = text("player");
        const auto file = config_.directory.getChildFile("credentials.json");
        auto accounts = juce::JSON::parse(file.loadFileAsString());
        if (!Identifier(player) || accounts.getDynamicObject() == nullptr) { error = "Select a connected player."; return {}; }
        auto account = Get(accounts, player.toRawUTF8());
        if (account.getDynamicObject() == nullptr) {
            account = Object({{"move", true}, {"request", true}, {"roles", juce::Array<juce::var>{}}});
        } else if (const auto held = Get(account, "roles"); held.getArray() != nullptr && held.getArray()->contains("owner")) {
            error = "The owner's account keeps its own key.";
            return {};
        }
        const auto key = AccountKey();
        if (key.isEmpty()) { error = "No key could be generated."; return {}; }
        Put(account, "secret", JoinSecret(key));
        Put(accounts, player.toRawUTF8(), account);
        if (!file.replaceWithText(juce::JSON::toString(accounts)) || !Reauthenticate(error)) {
            if (error.isEmpty()) error = "The accounts could not be saved.";
            return {};
        }
        Audit(who.playerId, "issue account key", player);
        return Object({{"player", player}, {"key", key}});
    }
    if (operation == "roles") { // grant or withdraw one permission of a named account
        if (!may(permissionAdmin)) return {};
        const auto player = text("player"), role = text("role");
        const bool granted = static_cast<bool>(arguments["granted"]);
        const int bit = RoleBit(role);
        if (bit == 0) { error = "A role is architect, admin or moderator."; return {}; }
        if (player == who.playerId && bit == permissionAdmin && !granted) { error = "You cannot withdraw your own administration."; return {}; }
        const auto file = config_.directory.getChildFile("credentials.json");
        auto accounts = juce::JSON::parse(file.loadFileAsString());
        auto account = accounts.getDynamicObject() != nullptr && Identifier(player) ? Get(accounts, player.toRawUTF8()) : juce::var{};
        if (account.getDynamicObject() == nullptr) { error = "Permissions are given to named accounts; that player has none."; return {}; }
        int permissions = 0;
        const auto current = Get(account, "roles");
        if (const auto* roles = current.getArray())
            for (const auto& entry : *roles)
                permissions |= entry.toString() == "owner" ? allPermissions : RoleBit(entry.toString());
        permissions = granted ? permissions | bit : permissions & ~bit;
        juce::Array<juce::var> roles;
        for (const auto* name : {"architect", "admin", "moderator"})
            if ((permissions & RoleBit(name)) != 0) roles.add(name);
        Put(account, "roles", roles);
        Put(accounts, player.toRawUTF8(), account);
        if (!file.replaceWithText(juce::JSON::toString(accounts)) || !Reauthenticate(error)) {
            if (error.isEmpty()) error = "The accounts could not be saved.";
            return {};
        }
        for (auto& [connection, client] : clients_)
            if (client.admitted && client.identity.playerId == player) {
                client.identity.permissions = permissions;
                Send(connection, Object({{"type", "permissions"}, {"permissions", permissions}}));
            }
        Audit(who.playerId, (granted ? "grant " : "withdraw ") + role, player);
        return Object({{"player", player}, {"permissions", permissions}});
    }
    error = "Unknown lobby operation.";
    return {};
}
} // namespace ce::gameplay
