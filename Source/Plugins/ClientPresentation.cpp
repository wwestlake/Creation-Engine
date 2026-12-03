#include "ClientPresentation.h"

#include "Scene/Components.h"

#include <algorithm>
#include <cmath>

namespace ce::gameplay
{
ClientPresentation::ClientPresentation(engine::World& world) : world_(world), host_(world, false)
{
    host_.setClientBindings({
        [this](const std::string& key) -> std::int64_t {
            const auto* object = application_.getDynamicObject();
            if (object == nullptr || !object->hasProperty(juce::Identifier(key.c_str()))) return -1;
            const auto value = object->getProperty(juce::Identifier(key.c_str()));
            if (const auto* list = value.getArray()) return list->size();
            return value.isInt() || value.isInt64() || value.isDouble() || value.isBool() ? 1 : -1;
        },
        [this](const std::string& key, std::int64_t index) -> double {
            const auto* object = application_.getDynamicObject();
            if (object == nullptr) return 0.0;
            const auto value = object->getProperty(juce::Identifier(key.c_str()));
            if (const auto* list = value.getArray())
                return index >= 0 && index < list->size() ? static_cast<double>((*list)[static_cast<int>(index)]) : 0.0;
            return index == 0 ? static_cast<double>(value) : 0.0;
        },
        [this](const std::string& definition, double x, double y, double z) -> std::int64_t {
            if (decor_.size() >= decorLimit) return -1;
            juce::String error;
            auto made = scene::ObjectFactory::instantiate(world_, definitions_, juce::String(definition),
                engine::Vec3{static_cast<float>(x), static_cast<float>(y), static_cast<float>(z)}, error);
            if (made.root == entt::null) return -1;
            // Decor is not a thing the server knows: without an instance id it cannot be selected or named in a request.
            std::lock_guard lock(world_.RegistryMutex());
            for (const auto entity : made.entities) world_.Registry().remove<scene::InstanceId>(entity);
            const auto handle = nextHandle_++;
            decor_.emplace(handle, made.root);
            return handle;
        },
        [this](std::int64_t handle, double x, double y, double z) {
            const auto found = decor_.find(handle);
            if (found == decor_.end()) return false;
            std::lock_guard lock(world_.RegistryMutex());
            auto& registry = world_.Registry();
            auto* transform = registry.valid(found->second) ? registry.try_get<engine::Transform>(found->second) : nullptr;
            if (transform == nullptr) return false;
            transform->position = {static_cast<float>(x), static_cast<float>(y), static_cast<float>(z)};
            return true;
        },
        [this](std::int64_t handle) {
            const auto found = decor_.find(handle);
            if (found == decor_.end()) return false;
            {
                std::lock_guard lock(world_.RegistryMutex());
                auto& registry = world_.Registry();
                std::vector<entt::entity> doomed{found->second};
                // The object's parts are children of its root.
                for (const auto entity : registry.view<scene::Parent>())
                    if (registry.get<scene::Parent>(entity).value == found->second) doomed.push_back(entity);
                for (const auto entity : doomed)
                    if (registry.valid(entity)) world_.DestroyEntity(entity);
            }
            decor_.erase(found);
            return true;
        },
        [this]() -> std::int64_t { return static_cast<std::int64_t>(decor_.size()); },
        [this](std::int64_t axis) -> double { return axis == 0 ? player_.x : axis == 1 ? player_.y : axis == 2 ? player_.z : 0.0; },
        [this](const std::string& key, double value) {
            if (key != "enabled" && key != "time_of_day" && key != "fog_density" && key != "overcast") return false;
            if (!std::isfinite(value)) return false;
            if (key == "time_of_day") value = std::fmod(std::fmod(value, 24.0) + 24.0, 24.0);
            else if (key == "fog_density") value = std::clamp(value, 0.0, 1.0);
            else if (key == "overcast") value = std::clamp(value, 0.0, 1.0);
            else value = value != 0.0 ? 1.0 : 0.0;
            environment_[key] = value;
            if (environmentSink_) environmentSink_(key, value);
            return true;
        },
        [this](const std::string& clip, double x, double y, double z) -> std::int64_t {
            if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return -1;
            if (!mixer_.HasClip(clip)) {
                // Clips are decoded on first use from the game's own content, and refused if they are not audio.
                std::vector<std::uint8_t> raw;
                if (!readAudio_ || !readAudio_(clip, raw) || !mixer_.LoadClip(clip, raw.data(), raw.size())) return -1;
            }
            return mixer_.Play(clip, static_cast<float>(x), static_cast<float>(y), static_cast<float>(z));
        },
        [this](std::int64_t handle) { return mixer_.Stop(handle); },
        [this](std::int64_t handle, double x, double y, double z) {
            return std::isfinite(x) && std::isfinite(y) && std::isfinite(z) &&
                   mixer_.Move(handle, static_cast<float>(x), static_cast<float>(y), static_cast<float>(z));
        },
        [this](std::int64_t handle, const std::string& key, double value) { return mixer_.Set(handle, key, value); },
        [this](const std::string& bus, double gain) {
            if (!std::isfinite(gain)) return false;
            if (bus == "master") mixer_.SetMasterGain(static_cast<float>(gain));
            else if (bus == "sfx") mixer_.SetBusGain(audio::Bus::sfx, static_cast<float>(gain));
            else if (bus == "music") mixer_.SetBusGain(audio::Bus::music, static_cast<float>(gain));
            else if (bus == "ambient") mixer_.SetBusGain(audio::Bus::ambient, static_cast<float>(gain));
            else if (bus == "ui") mixer_.SetBusGain(audio::Bus::ui, static_cast<float>(gain));
            else return false;
            return true;
        },
        [this]() -> std::int64_t { return static_cast<std::int64_t>(mixer_.VoiceCount()); }});
}

ClientPresentation::~ClientPresentation() { Stop(); }

bool ClientPresentation::Start(const runtime::RuntimeGameSource& source, juce::String& error)
{
    Stop();
    readAudio_ = source.readAudio;
    if (!source.readPlugins) return true;
    plugins::Catalog catalog;
    if (!source.readPlugins(catalog, error)) return false;
    const auto order = catalog.LoadOrder(false);
    if (order.empty()) return true;
    if (source.readObjectDefinitions && !source.readObjectDefinitions(definitions_, error)) return false;
    std::string message;
    if (!host_.isLoaded() && !host_.loadBundled(message)) { error = juce::String(message); return false; }
    for (const auto* plugin : order) {
        const auto readSibling = [&source](const std::string& name, std::string& text) {
            return source.readModule && source.readModule("plugins/" + name, text);
        };
        if (!host_.loadGamePlugin(plugin->name, plugin->source, readSibling, message)) {
            error = "Plugin " + juce::String(plugin->name) + ": " + juce::String(message);
            Stop();
            return false;
        }
        plugins_.push_back(plugin->name);
    }
    active_ = true;
    return true;
}

void ClientPresentation::Stop()
{
    if (!decor_.empty()) {
        std::lock_guard lock(world_.RegistryMutex());
        for (const auto& [handle, entity] : decor_) {
            (void)handle;
            if (world_.Registry().valid(entity)) world_.DestroyEntity(entity);
        }
    }
    decor_.clear();
    mixer_.StopAll();
    host_.unloadObjectBehaviors();
    plugins_.clear();
    active_ = false;
}

void ClientPresentation::Baseline(std::int64_t tick)
{
    if (!active_) return;
    decor_.clear(); // the replaced world took the old decor with it
    mixer_.StopAll();
    host_.pluginEvent("on_client_baseline", tick);
    mixer_.Release();
}

void ClientPresentation::Frame(std::int64_t tick, const juce::var& application, engine::Vec3 playerPosition)
{
    if (!active_) return;
    application_ = application;
    player_ = playerPosition;
    host_.pluginEvent("on_client_frame", tick);
    mixer_.Release();
}

void ClientPresentation::Listener(engine::Vec3 position, engine::Vec3 forward)
{
    mixer_.SetListener(position.x, position.y, position.z, forward.x, forward.y, forward.z);
}

juce::var ClientPresentation::Inspect() const
{
    auto* object = new juce::DynamicObject();
    object->setProperty("active", active_);
    object->setProperty("plugins", static_cast<int>(plugins_.size()));
    object->setProperty("decor", static_cast<int>(decor_.size()));
    object->setProperty("faults", static_cast<int>(host_.moduleFaults().size()));
    object->setProperty("voices", static_cast<int>(mixer_.VoiceCount()));
    auto* environment = new juce::DynamicObject();
    for (const auto& [key, value] : environment_) environment->setProperty(juce::Identifier(key.c_str()), value);
    object->setProperty("environment", juce::var(environment));
    return juce::var(object);
}
} // namespace ce::gameplay
