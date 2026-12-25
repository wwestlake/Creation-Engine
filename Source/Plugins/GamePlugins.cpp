#include "GamePlugins.h"

#include <juce_core/juce_core.h>
#include <juce_cryptography/juce_cryptography.h>

#include <algorithm>
#include <cctype>
#include <map>
#include <set>

namespace ce::plugins
{
namespace
{
bool Identifier(const std::string& value, std::size_t maximum = 64)
{
    return !value.empty() && value.size() <= maximum
        && std::all_of(value.begin(), value.end(), [](unsigned char c) { return std::isalnum(c) || c == '_' || c == '-' || c == '.'; });
}

bool StartsWith(const std::string& value, const char* prefix) { return value.rfind(prefix, 0) == 0; }
bool EndsWith(const std::string& value, const std::string& suffix) { return value.size() >= suffix.size() && value.compare(value.size() - suffix.size(), suffix.size(), suffix) == 0; }

const std::set<std::string>& SharedCapabilities()
{
    static const std::set<std::string> names{
        "engine_current_tick", "engine_runtime_is_server", "engine_lod_level", "engine_lod_seams",
        "engine_entity_find_by_name", "engine_entity_find_by_instance_id", "engine_entity_instance_id", "engine_entity_list",
        "engine_entity_transform", "engine_active_game_id", "engine_active_scene_id", "engine_asset_exists", "engine_content_text",
        "engine_object_definition_count", "engine_object_definition_id", "engine_steam_mode", "engine_steam_configured_app_id", "engine_steam_status",
        "engine_steam_state", "engine_steam_error", "engine_steam_app_id", "engine_steam_user_id", "engine_steam_user_name",
        "engine_steam_logged_on", "engine_steam_owns_app",
        "engine_job_submit", "engine_job_id", "engine_job_input_count", "engine_job_input",
        "engine_job_output_floats", "engine_job_output_ints", "engine_job_done_id",
        "engine_job_done_tag", "engine_job_done_status", "engine_job_read_floats", "engine_job_read_ints",
        "engine_runtime_keyed_id", "engine_text_byte", "engine_text_lookup"};
    return names;
}
} // namespace

const char* SideName(Side side) noexcept
{
    switch (side) {
        case Side::server: return "server";
        case Side::client: return "client";
        case Side::shared: return "shared";
    }
    return "shared";
}

bool IsSharedCapability(const std::string& name) { return SharedCapabilities().contains(name) || StartsWith(name, "engine_math_") || StartsWith(name, "engine_json_"); }

bool IsServerCapability(const std::string& name)
{
    if (IsSharedCapability(name)) return false;
    for (const char* prefix : {"engine_gameplay_", "engine_character_", "engine_runtime_entity_", "engine_body_", "engine_geometry_", "engine_terrain_",
                               "engine_physics_", "engine_joint_", "engine_nav_", "engine_player_", "engine_item_", "engine_data_", "engine_ledger_", "engine_currency_", "engine_session_", "engine_spatial_", "engine_steam_server_", "engine_contact_", "pod_"})
        if (StartsWith(name, prefix)) return true;
    static const std::set<std::string> names{
        "engine_object_spawn", "engine_entity_attach", "engine_entity_detach", "engine_entity_set_transform", "engine_field_mesh",
        "engine_job_field_mesh", "engine_request_scene_transition", "engine_set_position_x", "engine_first_transform_entity", "engine_current_object_entity"};
    return names.contains(name);
}

bool IsClientCapability(const std::string& name)
{
    if (IsSharedCapability(name)) return false;
    if (IsServerCapability(name)) return false;   // engine_steam_server_* is the server's although it starts with engine_steam_
    for (const char* prefix : {"engine_client_", "engine_anim_", "engine_input_", "engine_set_material_", "engine_steam_"})
        if (StartsWith(name, prefix)) return true;
    return false;
}

bool SideMayUse(Side side, const std::string& capability)
{
    if (IsSharedCapability(capability)) return true;
    if (side == Side::server) return IsServerCapability(capability);
    if (side == Side::client) return IsClientCapability(capability);
    return false;
}

std::vector<std::string> DeclaredExterns(const std::string& source)
{
    std::vector<std::string> names;
    std::size_t position = 0;
    while ((position = source.find("extern fn ", position)) != std::string::npos) {
        // Only a declaration at the start of a line counts (not one inside a comment or string).
        const bool lineStart = position == 0 || source[position - 1] == '\n' || source[position - 1] == '\r';
        position += 10;
        if (!lineStart) continue;
        auto end = position;
        while (end < source.size() && (std::isalnum(static_cast<unsigned char>(source[end])) || source[end] == '_')) ++end;
        if (end > position) names.push_back(source.substr(position, end - position));
        position = end;
    }
    return names;
}

bool Catalog::Discover(const std::vector<std::string>& entries, const std::string& root, const Read& read, std::string& error)
{
    plugins_.clear();
    const std::string folder = root + "plugins/";
    std::vector<Descriptor> found;
    std::set<std::string> names;
    for (const auto& entry : entries) {
        if (!StartsWith(entry, folder.c_str()) || entry.size() <= folder.size() + 12 || !EndsWith(entry, ".plugin.json")
            || entry.find('/', folder.size()) != std::string::npos)
            continue;
        std::string text;
        if (!read(entry, text)) { error = "Could not read plugin descriptor " + entry + "."; return false; }
        const auto parsed = juce::JSON::parse(juce::String(text));
        const auto* object = parsed.getDynamicObject();
        if (object == nullptr) { error = "Plugin descriptor " + entry + " is not a JSON object."; return false; }
        Descriptor descriptor;
        descriptor.name = object->getProperty("name").toString().toStdString();
        descriptor.version = object->getProperty("version").toString().toStdString();
        descriptor.module = object->getProperty("module").toString().toStdString();
        const auto side = object->getProperty("side").toString();
        if (side == "server") descriptor.side = Side::server;
        else if (side == "client") descriptor.side = Side::client;
        else if (side == "shared") descriptor.side = Side::shared;
        else { error = "Plugin " + descriptor.name + " must declare side server, client or shared."; return false; }
        if (!Identifier(descriptor.name)) { error = "Plugin descriptor " + entry + " has no valid name."; return false; }
        if (!names.insert(descriptor.name).second) { error = "Two plugins are named " + descriptor.name + "."; return false; }
        if (descriptor.module.empty() || descriptor.module.find('/') != std::string::npos || descriptor.module.find('\\') != std::string::npos
            || descriptor.module.find("..") != std::string::npos || !EndsWith(descriptor.module, ".frust")) {
            error = "Plugin " + descriptor.name + " must name a .frust module in the plugins folder.";
            return false;
        }
        for (const char* key : {"requires", "capabilities"}) {
            const auto* list = object->getProperty(key).getArray();
            auto& target = std::string(key) == "requires" ? descriptor.requires_ : descriptor.capabilities;
            if (list != nullptr)
                for (const auto& item : *list) target.push_back(item.toString().toStdString());
        }
        if (!read(folder + descriptor.module, descriptor.source)) {
            error = "Plugin " + descriptor.name + " module " + descriptor.module + " is missing.";
            return false;
        }
        // Content identity: a descriptor may declare the SHA-256 of its module; an installed module that
        // differs is a stale or hand-edited install and must not silently run.
        descriptor.contentHash = juce::SHA256(descriptor.source.data(), descriptor.source.size()).toHexString().toStdString();
        descriptor.sourceHash = object->getProperty("sourceHash").toString().toLowerCase().toStdString();
        if (!descriptor.sourceHash.empty() && descriptor.sourceHash != descriptor.contentHash) {
            error = "Plugin " + descriptor.name + " " + descriptor.version + ": installed module " + descriptor.module
                + " (sha256 " + descriptor.contentHash.substr(0, 12) + ") does not match the descriptor (sha256 "
                + descriptor.sourceHash.substr(0, 12) + "). The plugin install is stale or damaged; reinstall it.";
            return false;
        }
        // The declared capabilities are the contract: each must be one this side may have, and the module may use no others.
        for (const auto& capability : descriptor.capabilities)
            if (!SideMayUse(descriptor.side, capability)) {
                error = "Plugin " + descriptor.name + " (" + SideName(descriptor.side) + ") may not use " + capability + ".";
                return false;
            }
        for (const auto& used : DeclaredExterns(descriptor.source))
            if (std::find(descriptor.capabilities.begin(), descriptor.capabilities.end(), used) == descriptor.capabilities.end()) {
                error = "Plugin " + descriptor.name + " uses " + used + " without declaring it as a capability.";
                return false;
            }
        found.push_back(std::move(descriptor));
    }
    std::sort(found.begin(), found.end(), [](const auto& a, const auto& b) { return a.name < b.name; });

    std::map<std::string, const Descriptor*> byName;
    for (const auto& plugin : found) byName.emplace(plugin.name, &plugin);
    for (const auto& plugin : found)
        for (const auto& need : plugin.requires_) {
            const auto dependency = byName.find(need);
            if (dependency == byName.end()) { error = "Plugin " + plugin.name + " requires " + need + ", which is not installed."; return false; }
            // A plugin may depend only on things that run wherever it runs.
            const auto sideOk = plugin.side == Side::shared ? dependency->second->side == Side::shared
                : dependency->second->side == Side::shared || dependency->second->side == plugin.side;
            if (!sideOk) {
                error = "Plugin " + plugin.name + " (" + SideName(plugin.side) + ") cannot require " + need + " (" + SideName(dependency->second->side) + ").";
                return false;
            }
        }
    // Cycles: repeatedly remove plugins whose dependencies are all removed.
    std::set<std::string> done;
    for (bool progress = true; progress && done.size() < found.size();) {
        progress = false;
        for (const auto& plugin : found)
            if (!done.contains(plugin.name) && std::all_of(plugin.requires_.begin(), plugin.requires_.end(), [&](const auto& n) { return done.contains(n); })) {
                done.insert(plugin.name);
                progress = true;
            }
    }
    if (done.size() < found.size()) { error = "Plugin dependencies form a cycle."; return false; }
    plugins_ = std::move(found);
    return true;
}

const Descriptor* Catalog::Find(const std::string& name) const
{
    const auto it = std::find_if(plugins_.begin(), plugins_.end(), [&](const auto& p) { return p.name == name; });
    return it == plugins_.end() ? nullptr : &*it;
}

std::vector<const Descriptor*> Catalog::LoadOrder(bool server) const
{
    std::vector<const Descriptor*> order;
    std::set<std::string> loaded;
    const auto wanted = [&](const Descriptor& plugin) { return plugin.side == Side::shared || plugin.side == (server ? Side::server : Side::client); };
    for (bool progress = true; progress;) {
        progress = false;
        for (const auto& plugin : plugins_)
            if (wanted(plugin) && !loaded.contains(plugin.name)
                && std::all_of(plugin.requires_.begin(), plugin.requires_.end(), [&](const auto& n) { return loaded.contains(n); })) {
                loaded.insert(plugin.name);
                order.push_back(&plugin);
                progress = true;
            }
    }
    return order;
}
} // namespace ce::plugins
