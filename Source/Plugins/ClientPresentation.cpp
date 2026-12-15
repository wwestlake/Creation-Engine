#include "ClientPresentation.h"
#include "Environment/EnvironmentScene.h"

#include "Steam/SteamBridgeImpl.h"
#include "Steam/SteamConfig.h"
#include "Scene/Components.h"
#include "Scene/GeometryDocument.h"
#include "Scene/TransformHierarchy.h"
#include "Physics/PhysicsComponents.h"
#include "engine/scalar_field_mesher.h"

#include <juce_events/juce_events.h>

#include <algorithm>
#include <fstream>
#include <map>
#include <set>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace ce::gameplay
{
namespace
{
// Lets a sequence direct what a client has: virtual cameras ("camera:<name>"), local decor ("decor:<handle>") and scene objects by
// instance id. Properties are position.xyz, rotation.xyz (radians) and scale.xyz.
class ClientSequenceApplier final : public cinematics::Applier
{
public:
    std::function<bool(const std::string&)> resolve;
    std::function<bool(const std::string&, const std::string&, double&)> read;
    std::function<void(const std::string&, const std::string&, double)> write;
    std::function<void(const std::string&, const std::string&)> event;
    bool Resolve(const std::string& target) override { return resolve(target); }
    bool Read(const std::string& target, const std::string& property, double& value) override { return read(target, property, value); }
    void Write(const std::string& target, const std::string& property, double value) override { write(target, property, value); }
    void Event(const std::string& binding, const std::string& name) override { event(binding, name); }
};

float* Component(engine::Transform& t, const std::string& property)
{
    const auto dot = property.find('.');
    if (dot == std::string::npos || dot + 2 != property.size()) return nullptr;
    engine::Vec3* v = property.compare(0, dot, "position") == 0 ? &t.position
                    : property.compare(0, dot, "rotation") == 0 ? &t.eulerRotationRadians
                    : property.compare(0, dot, "scale") == 0 ? &t.scale : nullptr;
    if (v == nullptr) return nullptr;
    const char axis = property.back();
    return axis == 'x' ? &v->x : axis == 'y' ? &v->y : axis == 'z' ? &v->z : nullptr;
}
} // namespace

ClientPresentation::ClientPresentation(engine::World& world) : world_(world), host_(world, false)
{
    auto applier = std::make_unique<ClientSequenceApplier>();
    const auto findEntity = [this](const std::string& target) -> entt::entity {
        if (target.rfind("decor:", 0) == 0) {
            const auto found = decor_.find(std::strtoll(target.c_str() + 6, nullptr, 10));
            return found != decor_.end() ? found->second : entt::null;
        }
        auto& registry = world_.Registry();
        for (const auto entity : registry.view<scene::InstanceId>())
            if (registry.get<scene::InstanceId>(entity).value == juce::String(target)) return entity;
        return entt::null;
    };
    applier->resolve = [this, findEntity](const std::string& target) {
        if (target.rfind("camera:", 0) == 0) { virtualCameras_[target]; return true; }
        std::lock_guard lock(world_.RegistryMutex());
        return findEntity(target) != entt::null;
    };
    applier->read = [this, findEntity](const std::string& target, const std::string& property, double& value) {
        if (target.rfind("camera:", 0) == 0) { value = virtualCameras_[target][property]; return true; }
        std::lock_guard lock(world_.RegistryMutex());
        const auto entity = findEntity(target);
        auto* transform = entity != entt::null ? world_.Registry().try_get<engine::Transform>(entity) : nullptr;
        auto* field = transform ? Component(*transform, property) : nullptr;
        if (field == nullptr) return false;
        value = *field;
        return true;
    };
    applier->write = [this, findEntity](const std::string& target, const std::string& property, double value) {
        if (!std::isfinite(value)) return;
        if (target.rfind("camera:", 0) == 0) { virtualCameras_[target][property] = value; return; }
        std::lock_guard lock(world_.RegistryMutex());
        const auto entity = findEntity(target);
        auto* transform = entity != entt::null ? world_.Registry().try_get<engine::Transform>(entity) : nullptr;
        if (auto* field = transform ? Component(*transform, property) : nullptr) *field = static_cast<float>(value);
    };
    applier->event = [this](const std::string& binding, const std::string& name) {
        if (sequenceEvents_.size() < 256) sequenceEvents_.push_back(binding + ":" + name);
    };
    sequenceApplier_ = std::move(applier);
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
        [this](const std::string& key, std::int64_t index) -> std::int64_t {
            const auto* object = application_.getDynamicObject();
            if (object == nullptr) return 0;
            const auto value = object->getProperty(juce::Identifier(key.c_str()));
            if (const auto* list = value.getArray()) {
                if (index < 0 || index >= list->size()) return 0;
                const auto& elem = (*list)[static_cast<int>(index)];
                if (elem.isInt() || elem.isInt64()) return static_cast<std::int64_t>(static_cast<juce::int64>(elem));
                if (elem.isDouble()) return static_cast<std::int64_t>(static_cast<double>(elem));
                return 0;
            }
            if (index != 0) return 0;
            if (value.isInt() || value.isInt64()) return static_cast<std::int64_t>(static_cast<juce::int64>(value));
            if (value.isDouble()) return static_cast<std::int64_t>(static_cast<double>(value));
            return 0;
        },
        [this](const std::string& key) -> std::string {
            const auto* object = application_.getDynamicObject();
            if (object == nullptr) return {};
            const auto value = object->getProperty(juce::Identifier(key.c_str()));
            return value.isString() ? value.toString().toStdString() : std::string{};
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
            // Each key with its range; on/off keys (no range) become 0 or 1.
            static const std::map<std::string, std::pair<double, double>> ranges{
                { "fog_density", { 0.0, 1.0 } }, { "overcast", { 0.0, 1.0 } }, { "shadow_distance", { 5.0, 1000.0 } },
                { "exposure", { -16.0, 16.0 } }, { "tonemapper", { 0.0, 1.0 } }, { "bloom", { 0.0, 4.0 } },
                { "bloom_threshold", { 0.0, 64.0 } }, { "contrast", { 0.0, 4.0 } }, { "saturation", { 0.0, 4.0 } },
                { "tint_r", { 0.0, 4.0 } }, { "tint_g", { 0.0, 4.0 } }, { "tint_b", { 0.0, 4.0 } }, { "vignette", { 0.0, 1.0 } },
                { "ao_radius", { 0.05, 5.0 } }, { "ao_intensity", { 0.0, 1.0 } }, { "volumetric_quality", { 0.0, 3.0 } },
                { "sky_exposure", { 0.0, 1.0 } } };
            static const std::set<std::string> switches{ "enabled", "shadows", "post", "fxaa", "ao" };
            const auto range = ranges.find(key);
            if (key != "time_of_day" && range == ranges.end() && switches.count(key) == 0) return false;
            if (!std::isfinite(value)) return false;
            if (key == "time_of_day") value = std::fmod(std::fmod(value, 24.0) + 24.0, 24.0);
            else if (range != ranges.end()) value = std::clamp(value, range->second.first, range->second.second);
            else value = value != 0.0 ? 1.0 : 0.0;
            environment_[key] = value;
            if (environmentSink_) environmentSink_(key, value);
            return true;
        },
        [this](const std::string& clip, double x, double y, double z) -> std::int64_t {
            if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return -1;
            return PlayClip(clip, static_cast<float>(x), static_cast<float>(y), static_cast<float>(z));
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
        [this]() -> std::int64_t { return static_cast<std::int64_t>(mixer_.VoiceCount()); },
        [this](const std::string& name, std::int64_t policy) { return PlaySequence(name, policy); },
        [this]() {
            if (!sequence_ || !sequence_->Playing()) return false;
            sequence_->Stop();
            return true;
        },
        [this]() { return sequence_ && sequence_->Playing(); },
        [this]() {
            if (sequenceEvents_.empty()) return std::string{};
            auto next = std::move(sequenceEvents_.front());
            sequenceEvents_.pop_front();
            return next;
        },
        [this]() {
            if (!leaveSink_) return false;
            if (leaving_) return true;   // asked already: a plugin may keep asking every frame until the game closes
            leaving_ = true;
            // Never inside the plugin call: the host may tear this presentation down while it leaves.
            juce::MessageManager::callAsync([sink = leaveSink_] { sink(); });
            return true;
        },
        [this](std::int64_t hand, double amplitude, double seconds) {
            return Haptic(static_cast<int>(hand), static_cast<float>(amplitude), static_cast<float>(seconds));
        },
        [this](const std::string& name, std::int64_t width, std::int64_t height, std::vector<float> values, bool data) {
            return textureSinks_.pixels && textureSinks_.pixels(name, static_cast<int>(width), static_cast<int>(height), values, data);
        },
        [this](const std::string& name, const std::string& key, double value) {
            if (name.empty() || key.empty() || textureParams_.size() > 256) return false;
            textureParams_[name][key] = value;
            return true;
        },
        [this](const std::string& name, const std::string& graph, const std::string& output) {
            if (!textureSinks_.graph) return false;
            const auto params = textureParams_.contains(name) ? textureParams_[name] : std::map<std::string, double>{};
            return textureSinks_.graph(name, graph, output, params);
        },
        [this](const std::string& name) -> std::int64_t { return textureSinks_.generated ? textureSinks_.generated(name) : -1; },
        [this](const std::string& name, const std::string& key, double value) { return SetVolume(name, key, value); },
        [this](const std::string& name) {
            const std::lock_guard<std::mutex> lock(volumesMutex_);
            return runtimeVolumes_.erase(name) > 0;
        },
        [this](const std::string& name) -> std::int64_t {
            return std::find(listenerVolumes_.begin(), listenerVolumes_.end(), name) != listenerVolumes_.end() ? 1 : 0;
        },
        [this](const std::string& chunkKey, const std::string& material, std::vector<float>&& field,
               std::vector<std::uint16_t>&& materialIds, std::array<int, 3> cells, double spacing,
               std::array<double, 3> origin, const engine::LodSeams& seams) -> bool {
            if (!active_ || chunkKey.empty() || chunkKey.size() > 96 || material.size() > 256
                || !std::isfinite(spacing) || spacing <= 0.0 || spacing > 1000.0) return false;
            if (localFields_.size() >= localFieldLimit && !localFields_.contains(chunkKey)) return false;
            for (const auto value : origin) if (!std::isfinite(value)) return false;
            const auto count = static_cast<std::size_t>(engine::FieldSamplesPerAxis(cells[0])) * engine::FieldSamplesPerAxis(cells[1])
                * engine::FieldSamplesPerAxis(cells[2]);
            if (field.size() != count || (!materialIds.empty() && materialIds.size() != count)) return false;
            for (const auto value : field) if (!std::isfinite(value)) return false;
            const auto seq = ++localFieldSeq_;
            localFieldJobs_[chunkKey] = seq;
            clientJobs_.Submit<scene::Geometry>(0,
                [field = std::move(field), materialIds = std::move(materialIds), cells, spacing, origin, material, seams](const engine::JobCancellation& cancel) -> scene::Geometry {
                    if (cancel.Requested()) return {};
                    engine::FieldChunk chunk;
                    chunk.cells = cells;
                    chunk.spacing = static_cast<float>(spacing);
                    chunk.origin = origin;
                    chunk.values = field;
                    std::vector<std::uint16_t> unpackedMats;
                    std::vector<float> unpackedSky;
                    bool hasSky = false;
                    for (const auto raw : materialIds) if ((raw >> 8) != 0) { hasSky = true; break; }
                    if (hasSky) {
                        unpackedMats.resize(materialIds.size());
                        unpackedSky.resize(materialIds.size());
                        for (std::size_t i = 0; i < materialIds.size(); ++i) {
                            const auto raw = materialIds[i];
                            unpackedMats[i] = static_cast<std::uint16_t>(raw & 0xFFu);
                            const auto sb = static_cast<unsigned int>(raw >> 8);
                            unpackedSky[i] = sb == 0 ? 1.0f : static_cast<float>(sb - 1u) / 254.0f;
                        }
                        chunk.materials = unpackedMats;
                        chunk.skyVisibility = unpackedSky;
                    } else {
                        chunk.materials = materialIds;
                    }
                    chunk.faceCoarsening = seams.faces;
                    chunk.lineCoarsening = seams.lines;
                    engine::FieldMesh mesh;
                    std::string err;
                    if (!engine::MeshScalarField(chunk, mesh, err) || mesh.indices.empty()) return {};
                    scene::GeometryData data;
                    data.material = material;
                    data.vertices.resize(mesh.VertexCount());
                    for (std::size_t i = 0; i < data.vertices.size(); ++i) {
                        auto& v = data.vertices[i];
                        for (int a = 0; a < 3; ++a) { v.position[a] = mesh.positions[i * 3 + a]; v.normal[a] = mesh.normals[i * 3 + a]; }
                        v.uv[0] = v.position[0]; v.uv[1] = v.position[2];
                        if (!mesh.materials.empty()) {
                            for (int s = 0; s < 4; ++s) { v.materialIds[s] = static_cast<float>(mesh.materials[i].ids[s]); v.materialWeights[s] = mesh.materials[i].weights[s]; }
                        }
                        if (!mesh.skyVisibility.empty()) v.color[3] = std::clamp(mesh.skyVisibility[i], 0.0f, 1.0f);
                    }
                    data.indices = std::move(mesh.indices);
                    juce::String validation;
                    return scene::ValidateGeometry(std::move(data), validation);
                },
                [this, chunkKey, seq, origin](scene::Geometry&& surface) {
                    const auto job = localFieldJobs_.find(chunkKey);
                    if (job == localFieldJobs_.end() || job->second != seq) return;
                    localFieldJobs_.erase(job);
                    std::lock_guard lock(world_.RegistryMutex());
                    auto& reg = world_.Registry();
                    if (!surface) {
                        if (const auto it = localFields_.find(chunkKey); it != localFields_.end()) {
                            if (reg.valid(it->second)) world_.DestroyEntity(it->second);
                            localFields_.erase(it);
                        }
                        return;
                    }
                    entt::entity e = entt::null;
                    if (const auto it = localFields_.find(chunkKey); it != localFields_.end() && reg.valid(it->second)) {
                        e = it->second;
                    } else {
                        e = reg.create();
                        localFields_[chunkKey] = e;
                    }
                    const engine::DVec3 worldPos{origin[0], origin[1], origin[2]};
                    const auto localOffset = worldPos - clientFrameOrigin_;
                    reg.emplace_or_replace<engine::Transform>(e).position = {static_cast<float>(localOffset.x), static_cast<float>(localOffset.y), static_cast<float>(localOffset.z)};
                    reg.emplace_or_replace<scene::GeneratedSurface>(e, scene::GeneratedSurface{std::move(surface)});
                    reg.emplace_or_replace<scene::ClientLocalTerrain>(e, scene::ClientLocalTerrain{chunkKey, worldPos});
                    reg.emplace_or_replace<scene::Name>(e, scene::Name{juce::String("ClientChunk:" + chunkKey)});
                },
                [this, chunkKey, seq](const std::string&) {
                    if (const auto job = localFieldJobs_.find(chunkKey); job != localFieldJobs_.end() && job->second == seq)
                        localFieldJobs_.erase(job);
                });
            return true;
        },
        [this](const std::string& chunkKey) -> bool {
            localFieldJobs_.erase(chunkKey);
            const auto it = localFields_.find(chunkKey);
            if (it == localFields_.end()) return false;
            {
                std::lock_guard lock(world_.RegistryMutex());
                if (world_.Registry().valid(it->second)) world_.DestroyEntity(it->second);
            }
            localFields_.erase(it);
            return true;
        },
        [this]() -> std::int64_t { return static_cast<std::int64_t>(localFields_.size()); },
        [this](const std::string& key, const std::vector<std::int64_t>& values) -> bool {
            if (cacheDir_ == juce::File{} || key.empty() || key.size() > 64 || values.size() > 524288) return false;
            if (key.front() == '.' || key.find("..") != std::string::npos) return false;
            for (unsigned char c : key) if (!std::isalnum(c) && c != '_' && c != '-' && c != '.') return false;
            cacheDir_.createDirectory();
            const auto file = cacheDir_.getChildFile(juce::String(key) + ".bin");
            const auto tmp = cacheDir_.getChildFile(juce::String(key) + ".tmp");
            std::ofstream out(tmp.getFullPathName().toStdString(), std::ios::binary | std::ios::trunc);
            if (!out) return false;
            const std::uint64_t magic = 0x43414348455631ULL;
            const std::uint64_t n = values.size();
            out.write(reinterpret_cast<const char*>(&magic), sizeof(magic));
            out.write(reinterpret_cast<const char*>(&n), sizeof(n));
            if (n > 0) out.write(reinterpret_cast<const char*>(values.data()), static_cast<std::streamsize>(n * sizeof(std::int64_t)));
            out.close();
            return tmp.moveFileTo(file);
        },
        [this](const std::string& key, std::int64_t* dest, std::int64_t maxCount) -> std::int64_t {
            if (cacheDir_ == juce::File{} || key.empty() || key.size() > 64) return -1;
            if (key.front() == '.' || key.find("..") != std::string::npos) return -1;
            for (unsigned char c : key) if (!std::isalnum(c) && c != '_' && c != '-' && c != '.') return -1;
            const auto file = cacheDir_.getChildFile(juce::String(key) + ".bin");
            if (!file.existsAsFile()) return -1;
            std::ifstream in(file.getFullPathName().toStdString(), std::ios::binary);
            if (!in) return -1;
            std::uint64_t magic = 0, n = 0;
            in.read(reinterpret_cast<char*>(&magic), sizeof(magic));
            in.read(reinterpret_cast<char*>(&n), sizeof(n));
            if (!in || magic != 0x43414348455631ULL || n > 524288) return -1;
            if (dest != nullptr && maxCount > 0 && n > 0) {
                const auto take = static_cast<std::size_t>(std::min<std::uint64_t>(n, static_cast<std::uint64_t>(maxCount)));
                in.read(reinterpret_cast<char*>(dest), static_cast<std::streamsize>(take * sizeof(std::int64_t)));
                if (!in) return -1;
            }
            return static_cast<std::int64_t>(n);
        },
        [this](const std::string& key) -> bool {
            if (cacheDir_ == juce::File{} || key.empty() || key.size() > 64) return false;
            if (key.front() == '.' || key.find("..") != std::string::npos) return false;
            for (unsigned char c : key) if (!std::isalnum(c) && c != '_' && c != '-' && c != '.') return false;
            const auto file = cacheDir_.getChildFile(juce::String(key) + ".bin");
            return !file.existsAsFile() || file.deleteFile();
        }});
    host_.setJobBindings({[this](std::function<void()> run, std::function<void()> deliver) {
        if (!active_) return false;
        clientJobs_.Submit(1, [run = std::move(run)](const engine::JobCancellation&) { run(); }, std::move(deliver));
        return true;
    }});
    // The event an on_client_event hook is handling: its name, and its values through the request-argument accessors
    // (engine_client_event_arg_*). Outside a hook there is no current event and every read is empty.
    host_.setClientEventName([this] { return currentEvent_ ? currentEvent_->name : std::string{}; });
    const auto argument = [this](std::int64_t index) -> const Argument* {
        if (currentEvent_ == nullptr || index < 0 || index >= static_cast<std::int64_t>(currentEvent_->arguments.size())) return nullptr;
        return &currentEvent_->arguments[static_cast<std::size_t>(index)];
    };
    host_.setArgumentBindings({
        [this]() -> std::int64_t { return currentEvent_ ? static_cast<std::int64_t>(currentEvent_->arguments.size()) : 0; },
        [argument](auto index) -> std::int64_t { const auto* a = argument(index); return a ? static_cast<std::int64_t>(a->kind) : -1; },
        [argument](auto index) -> std::int64_t { const auto* a = argument(index); return a && a->kind == Argument::Kind::integer ? a->integer : 0; },
        [argument](auto index) -> double {
            const auto* a = argument(index);
            if (a == nullptr) return 0.0;
            return a->kind == Argument::Kind::number ? a->number : a->kind == Argument::Kind::integer ? static_cast<double>(a->integer) : 0.0;
        },
        [argument](auto index) { const auto* a = argument(index); return a && a->kind == Argument::Kind::boolean && a->boolean; },
        [argument](auto index) { const auto* a = argument(index); return a && a->kind == Argument::Kind::text ? a->text : std::string{}; },
        [argument](auto index) -> std::int64_t {
            const auto* a = argument(index);
            if (a == nullptr) return -1;
            switch (a->kind) {
            case Argument::Kind::text: return static_cast<std::int64_t>(a->text.size());
            case Argument::Kind::floats: return static_cast<std::int64_t>(a->floats.size());
            case Argument::Kind::integers: return static_cast<std::int64_t>(a->integers.size());
            default: return -1;
            }
        },
        [argument](auto index, auto kind, std::uint8_t* out, auto capacity) -> std::int64_t {
            const auto* a = argument(index);
            if (a == nullptr || capacity < 0) return -1;
            const auto copy = [&](const auto& values) -> std::int64_t {
                const auto count = std::min<std::int64_t>(capacity, static_cast<std::int64_t>(values.size()));
                if (out != nullptr && count > 0) std::memcpy(out, values.data(), static_cast<std::size_t>(count) * sizeof(values[0]));
                return static_cast<std::int64_t>(values.size());
            };
            if (kind == 4 && a->kind == Argument::Kind::floats) return copy(a->floats);
            if (kind == 5 && a->kind == Argument::Kind::integers) return copy(a->integers);
            return -1;
        }});
}

ClientPresentation::~ClientPresentation() { Stop(); }

bool ClientPresentation::Start(const runtime::RuntimeGameSource& source, juce::String& error)
{
    Stop();
    leaving_ = false;
    readAudio_ = source.readAudio;
    readSequence_ = source.readSequence;
    if (!source.readPlugins) return true;
    plugins::Catalog catalog;
    if (!source.readPlugins(catalog, error)) return false;
    const auto order = catalog.LoadOrder(false);
    if (order.empty()) return true;
    if (source.readObjectDefinitions && !source.readObjectDefinitions(definitions_, error)) return false;
    std::string message;
    if (!host_.isLoaded() && !host_.loadBundled(message)) { error = juce::String(message); return false; }
    // A client plugin named steam runs Steamworks for this player; give its scripts the bridge and the packaged configuration.
    if (std::any_of(order.begin(), order.end(), [](const auto* plugin) { return plugin->name == "steam"; })) {
        steam::Config steamConfig;
        std::string steamError;
        if (steam::LoadRuntimeConfig([&source](const std::string& path, std::string& text) { return source.readModule && source.readModule(path, text); },
                                     "", steamConfig, steamError)) {
            auto settings = steamConfig.RuntimeSettings();
            if (const auto sdk = juce::SystemStats::getEnvironmentVariable("DJEHUTI_STEAM_SDK", {}); sdk.isNotEmpty()) settings.sdkPath = sdk.toStdString();
            steam::Runtime::Instance().Configure(settings);
        }
        host_.setSteamBridge(steam::MakeSteamBridge());
        steamActive_ = true;
        steamLastState_.clear();
        steamStatusPath_ = steamStatusFile_.empty() ? juce::SystemStats::getEnvironmentVariable("DJEHUTI_STEAM_STATUS", {}).toStdString() : steamStatusFile_;
    }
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

ClientPresentation::PatchCounts ClientPresentation::Patch(const runtime::RuntimeGameSource& source, std::int64_t tick)
{
    using Outcome = frust::EngineFrustHost::PatchOutcome;
    PatchCounts counts;
    if (!active_ || !source.readPlugins) return counts;
    plugins::Catalog catalog;
    juce::String error;
    if (!source.readPlugins(catalog, error)) {
        ++counts.failed;
        counts.modules.add("client plugins: " + error);
        return counts;
    }
    const auto readSibling = [&source](const std::string& name, std::string& text) {
        return source.readModule && source.readModule("plugins/" + name, text);
    };
    for (const auto* plugin : catalog.LoadOrder(false)) {
        if (std::find(plugins_.begin(), plugins_.end(), plugin->name) == plugins_.end()) continue;
        std::string message;
        const auto what = "client plugin " + juce::String(plugin->name);
        switch (host_.patchGamePlugin(plugin->name, plugin->source, readSibling, tick, message)) {
            case Outcome::patched: ++counts.patched; counts.modules.add(what + ": patched"); break;
            case Outcome::unchanged: ++counts.unchanged; break;
            case Outcome::failed: ++counts.failed; counts.modules.add((what + ": failed: " + juce::String(message)).substring(0, 400)); break;
            case Outcome::notLoaded: break;
        }
    }
    return counts;
}

void ClientPresentation::Stop()
{
    steamActive_ = false;
    host_.cancelGameJobs();
    localFieldJobs_.clear();
    if (!decor_.empty() || !localFields_.empty()) {
        std::lock_guard lock(world_.RegistryMutex());
        for (const auto& [handle, entity] : decor_) {
            (void)handle;
            if (world_.Registry().valid(entity)) world_.DestroyEntity(entity);
        }
        for (const auto& [key, entity] : localFields_) {
            (void)key;
            if (world_.Registry().valid(entity)) world_.DestroyEntity(entity);
        }
    }
    decor_.clear();
    localFields_.clear();
    mixer_.StopAll();
    emitterVoices_.clear();
    if (sequence_) sequence_->Stop();
    sequence_.reset();
    sequenceEvents_.clear();
    if (cameraHeld_ && cameraSink_) cameraSink_({}, {}, false);
    cameraHeld_ = false;
    host_.unloadObjectBehaviors();
    plugins_.clear();
    active_ = false;
}

std::vector<ClientPresentation::PreservedLocalChunk> ClientPresentation::PreserveLocalTerrainBeforeRestore()
{
    std::vector<PreservedLocalChunk> out;
    if (localFields_.empty()) return out;
    std::lock_guard lock(world_.RegistryMutex());
    auto& reg = world_.Registry();
    out.reserve(localFields_.size());
    for (const auto& [key, entity] : localFields_) {
        if (!reg.valid(entity)) continue;
        const auto* surf = reg.try_get<scene::GeneratedSurface>(entity);
        const auto* tag = reg.try_get<scene::ClientLocalTerrain>(entity);
        if (surf && surf->data && tag) {
            out.push_back({tag->chunkKey, tag->worldOrigin, surf->data});
        }
    }
    localFields_.clear();
    return out;
}

void ClientPresentation::RestoreLocalTerrainAfterRestore(const std::vector<PreservedLocalChunk>& chunks, engine::DVec3 clientFrameOrigin)
{
    clientFrameOrigin_ = clientFrameOrigin;
    if (chunks.empty()) return;
    std::lock_guard lock(world_.RegistryMutex());
    auto& reg = world_.Registry();
    for (const auto& c : chunks) {
        const auto e = reg.create();
        const auto localOffset = c.worldOrigin - clientFrameOrigin_;
        reg.emplace<engine::Transform>(e).position = {static_cast<float>(localOffset.x), static_cast<float>(localOffset.y), static_cast<float>(localOffset.z)};
        reg.emplace<scene::GeneratedSurface>(e, scene::GeneratedSurface{c.surface});
        reg.emplace<scene::ClientLocalTerrain>(e, scene::ClientLocalTerrain{c.chunkKey, c.worldOrigin});
        reg.emplace<scene::Name>(e, scene::Name{juce::String("ClientChunk:" + c.chunkKey)});
        localFields_[c.chunkKey] = e;
    }
}

void ClientPresentation::Baseline(std::int64_t tick, bool sceneChanged)
{
    if (sceneChanged) {
        host_.cancelGameJobs();
        localFieldJobs_.clear();
        localFields_.clear();
        mixer_.StopAll();
        emitterVoices_.clear();
    }
    if (!active_) return;
    decor_.clear(); // the replaced world took the old decor with it
    if (sequence_) sequence_->Stop(); // its targets belonged to the replaced world
    host_.pluginEvent("on_client_baseline", tick);
    mixer_.Release();
}

std::int64_t ClientPresentation::PlayClip(const std::string& clip, float x, float y, float z)
{
    if (!mixer_.HasClip(clip)) {
        // Clips are decoded on first use from the game's own content, and refused if they are not audio.
        std::vector<std::uint8_t> raw;
        if (!readAudio_ || !readAudio_(clip, raw) || !mixer_.LoadClip(clip, raw.data(), raw.size())) return -1;
    }
    return mixer_.Play(clip, x, y, z);
}

bool ClientPresentation::Haptic(int hand, float amplitude, float seconds)
{
    if (!hapticSink_ || amplitude <= 0.0f || seconds <= 0.0f) return false;
    bool queued = false;
    for (const int h : { 0, 1 })
        if (hand == -1 || hand == h) queued = hapticSink_(h, amplitude, seconds) || queued;
    if (queued) ++hapticsPlayed_;
    return queued;
}

namespace
{
// Reads an engine event's arguments in order, checking each kind.
struct EventReader {
    const std::vector<Argument>& a;
    std::size_t i = 0;
    bool ok = true;
    const Argument* next(Argument::Kind kind)
    {
        if (!ok || i >= a.size() || a[i].kind != kind) { ok = false; return nullptr; }
        return &a[i++];
    }
    std::string text() { const auto* v = next(Argument::Kind::text); return v ? v->text : std::string{}; }
    std::int64_t integer() { const auto* v = next(Argument::Kind::integer); return v ? v->integer : 0; }
    double number() { const auto* v = next(Argument::Kind::number); return v ? v->number : 0.0; }
    std::array<float, 3> vec3()
    {
        const auto* v = next(Argument::Kind::floats);
        if (v == nullptr || v->floats.size() != 3) { ok = false; return {}; }
        return { v->floats[0], v->floats[1], v->floats[2] };
    }
};
} // namespace

void ClientPresentation::Events(std::vector<TransientEvent> events)
{
    for (auto& event : events) {
        // Engine-owned impact feedback (engine_gameplay_* and the impact response): handled whether or not the game has
        // client plugins. engine.impact also reaches plugins, so a game can add its own response.
        if (event.name == "engine.impact") {
            // Materials A and B, point, surface normal, speed, impulse, effect emitter, particle count, sound, volume.
            EventReader r{ event.arguments };
            r.text(); r.text();
            const auto point = r.vec3();
            r.vec3(); r.number(); r.number();
            const auto effect = r.text();
            const auto count = r.integer();
            const auto sound = r.text();
            const auto volume = r.number();
            if (r.ok) {
                if (!effect.empty() && count > 0 && vfxSink_) vfxSink_("spawn", effect, static_cast<int>(count), point);
                if (!sound.empty()) {
                    const auto voice = PlayClip(sound, point[0], point[1], point[2]);
                    if (voice >= 0) { mixer_.Set(voice, "gain", std::clamp(volume, 0.0, 4.0)); ++impactSounds_; }
                }
                ++impactsHandled_;
            }
            if (!active_) continue;
        } else if (event.name == "engine.decal") {
            // Mark id, template decal, point, normal, size, lifetime left (0 = until replaced).
            EventReader r{ event.arguments };
            const auto id = r.integer();
            const auto decal = r.text();
            const auto point = r.vec3();
            const auto normal = r.vec3();
            const auto size = r.number();
            const auto lifetime = r.number();
            if (r.ok && markSink_) { markSink_(id, decal, point, normal, static_cast<float>(size), static_cast<float>(lifetime)); ++marksHandled_; }
            continue;
        } else if (event.name == "engine.decal.batch") {
            // A joining player's backlog: template decal, mark ids, then 8 floats per mark (point, normal, size, lifetime left).
            const auto& a = event.arguments;
            using Kind = Argument::Kind;
            if (a.size() == 3 && a[0].kind == Kind::text && a[1].kind == Kind::integers && a[2].kind == Kind::floats
                && a[2].floats.size() == a[1].integers.size() * 8 && markSink_) {
                for (std::size_t m = 0; m < a[1].integers.size(); ++m) {
                    const float* v = a[2].floats.data() + m * 8;
                    markSink_(a[1].integers[m], a[0].text, { v[0], v[1], v[2] }, { v[3], v[4], v[5] }, v[6], v[7]);
                    ++marksHandled_;
                }
            }
            continue;
        } else if (event.name == "engine.decal.clear") {
            if (markClearSink_) markClearSink_();
            continue;
        } else if (event.name == "engine.haptic") {
            EventReader r{ event.arguments };
            const auto hand = r.integer();
            const auto amplitude = r.number();
            const auto seconds = r.number();
            ++hapticEvents_;
            if (r.ok) Haptic(static_cast<int>(hand), static_cast<float>(amplitude), static_cast<float>(seconds));
            continue;
        } else if (!active_) {
            if (event.name != "engine.vfx") continue;
        }
        if (event.name == "engine.vfx") {
            // Engine-owned: action, emitter, count, position (see engine_gameplay_vfx_*).
            const auto& a = event.arguments;
            using Kind = Argument::Kind;
            if (a.size() >= 4 && a[0].kind == Kind::text && a[1].kind == Kind::text && a[2].kind == Kind::integer
                && a[3].kind == Kind::floats && a[3].floats.size() == 3 && vfxSink_) {
                vfxSink_(a[0].text, a[1].text, static_cast<int>(a[2].integer), { a[3].floats[0], a[3].floats[1], a[3].floats[2] });
                ++vfxEventsHandled_;
            }
            continue;
        }
        currentEvent_ = &event;
        host_.pluginEvent("on_client_event", event.sequence);
        currentEvent_ = nullptr;
        ++eventsHandled_;
        lastEventName_ = event.name;
        lastEventSequence_ = event.sequence;
        lastEventArguments_ = EncodeArguments(event.arguments);
    }
}

void ClientPresentation::Frame(std::int64_t tick, const juce::var& application, engine::Vec3 playerPosition)
{
    if (!active_) return;
    clientJobs_.PumpCompletions(8);
    application_ = application;
    player_ = playerPosition;
    host_.pluginEvent("on_client_frame", tick);
    if (steamActive_ && steam::Runtime::Instance().State() != steamLastState_) {
        // The steam plugin owns the lifecycle (init, pump, shutdown); the host only reports the state it reaches.
        steamLastState_ = steam::Runtime::Instance().State();
        if (!steamStatusPath_.empty()) std::ofstream(steamStatusPath_, std::ios::binary | std::ios::trunc) << steam::Runtime::Instance().StatusJson();
    }
    mixer_.Release();
    const auto now = juce::Time::getMillisecondCounterHiRes() / 1000.0;
    const auto elapsed = lastFrameSeconds_ > 0.0 ? std::clamp(now - lastFrameSeconds_, 0.0, 0.25) : 0.0;
    lastFrameSeconds_ = now;
    if (sequence_ && sequence_->Playing()) {
        sequence_->Advance(elapsed);
        const auto& cameraTarget = sequence_->ActiveCameraTarget();
        if (sequence_->Playing() && !cameraTarget.empty() && cameraSink_) {
            const auto& p = virtualCameras_[cameraTarget];
            const auto get = [&p](const char* key) { const auto f = p.find(key); return f == p.end() ? 0.0f : static_cast<float>(f->second); };
            const float yaw = get("rotation.y"), pitch = get("rotation.x");
            // Yaw turns about +Y (zero looks down -Z); positive pitch looks up.
            cameraSink_({get("position.x"), get("position.y"), get("position.z")},
                        {std::sin(yaw) * std::cos(pitch), std::sin(pitch), -std::cos(yaw) * std::cos(pitch)}, true);
            cameraHeld_ = true;
        }
    }
    if (cameraHeld_ && (!sequence_ || !sequence_->Playing() || sequence_->ActiveCameraTarget().empty())) {
        if (cameraSink_) cameraSink_({}, {}, false);
        cameraHeld_ = false;
    }
}

bool ClientPresentation::PlaySequence(const std::string& name, std::int64_t policy)
{
    if (!active_ || !readSequence_ || policy < 0 || policy > 2) return false;
    std::string text;
    if (!readSequence_(name, text)) return false;
    cinematics::Sequence sequence;
    juce::String error;
    if (!cinematics::Sequence::FromVar(juce::JSON::parse(juce::String(text)), sequence, error)) return false;
    if (!cinematics::Validate(sequence, {}).empty()) return false;
    if (sequence_) sequence_->Stop();
    sequence_ = std::make_unique<cinematics::Player>(std::move(sequence), cinematics::SequenceLibrary{}, *sequenceApplier_);
    std::vector<std::string> missing;
    const auto policies = {cinematics::EndPolicy::hold, cinematics::EndPolicy::restore, cinematics::EndPolicy::loop};
    if (!sequence_->Start(*(policies.begin() + policy), missing)) { sequence_.reset(); return false; }
    lastFrameSeconds_ = 0.0;
    return true;
}

bool ClientPresentation::SetVolume(const std::string& name, const std::string& key, double value)
{
    if (name.empty() || key.empty()) return false;
    const std::lock_guard<std::mutex> lock(volumesMutex_);
    auto found = runtimeVolumes_.find(name);
    if (found == runtimeVolumes_.end()) {
        if (runtimeVolumes_.size() >= 64) return false;
        // A name that matches an authored volume starts from it (and replaces it while the runtime one exists).
        environment::Volume start;
        for (const auto& v : environment::CollectVolumes(world_.Registry()))
            if (v.name == name && !v.water) { start = v; break; }
        start.name = name;
        start.id = "runtime:" + name;
        found = runtimeVolumes_.emplace(name, std::move(start)).first;
    }
    return environment::SetField(found->second, key, value);
}

std::vector<environment::Volume> ClientPresentation::RuntimeVolumes() const
{
    const std::lock_guard<std::mutex> lock(volumesMutex_);
    std::vector<environment::Volume> out;
    out.reserve(runtimeVolumes_.size());
    for (const auto& [name, v] : runtimeVolumes_) out.push_back(v);
    return out;
}

std::vector<environment::Volume> ClientPresentation::SceneVolumes() const
{
    auto volumes = environment::CollectVolumes(world_.Registry());
    const std::lock_guard<std::mutex> lock(volumesMutex_);
    // A runtime volume named like an authored one replaces it.
    volumes.erase(std::remove_if(volumes.begin(), volumes.end(), [this](const environment::Volume& v) {
        return !v.water && runtimeVolumes_.contains(v.name);
    }), volumes.end());
    for (const auto& [name, v] : runtimeVolumes_) volumes.push_back(v);
    return volumes;
}

void ClientPresentation::Listener(engine::Vec3 position, engine::Vec3 forward)
{
    mixer_.SetListener(position.x, position.y, position.z, forward.x, forward.y, forward.z);
    SceneAudio(position);
    mixer_.Release();
}

void ClientPresentation::SceneAudio(engine::Vec3 listener)
{
    struct ZoneAt { std::string key; engine::Vec3 centre; scene::AudioZone zone; };
    struct EmitterAt { std::string key; engine::Vec3 position; scene::AudioEmitter emitter; };
    std::vector<ZoneAt> zones;
    std::vector<EmitterAt> emitters;
    {
        std::lock_guard lock(world_.RegistryMutex());
        const auto& registry = world_.Registry();
        const auto key = [&registry](entt::entity entity) {
            if (const auto* id = registry.try_get<const scene::InstanceId>(entity); id && id->value.isNotEmpty()) return id->value.toStdString();
            return "entity:" + std::to_string(static_cast<std::uint32_t>(entity));
        };
        const auto where = [&registry](entt::entity entity) {
            const auto m = scene::WorldModelMatrix(registry, entity);
            return engine::Vec3{m.mat[12], m.mat[13], m.mat[14]};
        };
        const auto visible = [&registry](entt::entity entity) {
            const auto* flags = registry.try_get<const scene::SceneFlags>(entity);
            return flags == nullptr || flags->visible;
        };
        for (const auto [entity, zone] : registry.view<const scene::AudioZone>().each())
            if (visible(entity)) zones.push_back({key(entity), where(entity), zone});
        for (const auto [entity, emitter] : registry.view<const scene::AudioEmitter>().each())
            if (visible(entity)) emitters.push_back({key(entity), where(entity), emitter});
        // Walls: every visible mesh the client draws, as a box, with its physical material's transmission.
        acoustics_.Clear();
        for (const auto [entity, renderer] : registry.view<const scene::MeshRenderer>().each()) {
            if (!renderer.mesh || !meshBounds_ || !visible(entity)) continue;
            if (const auto* flags = registry.try_get<const scene::SceneFlags>(entity); flags && flags->editorOnly) continue;
            auto world = scene::WorldModelMatrix(registry, entity);
            if (const auto* imported = registry.try_get<const scene::ImportedModelSpace>(entity)) world = world * imported->basis;
            std::array<float, 3> low{}, high{};
            if (!meshBounds_(renderer, low, high)) continue;
            const auto* collider = registry.try_get<const physics::ColliderComponent>(entity);
            if (collider && collider->isSensor) continue;
            acoustics_.Add(world.mat, low, high, audio::AcousticTransmission(collider ? collider->material : std::string{}));
        }
    }

    // The zone a point is in: the highest priority, then the smallest, of the boxes holding it.
    const auto zoneOf = [&zones](engine::Vec3 p) -> const ZoneAt* {
        const ZoneAt* best = nullptr;
        float bestVolume = 0.0f;
        for (const auto& z : zones) {
            const auto& s = z.zone.size;
            if (std::abs(p.x - z.centre.x) > s.x * 0.5f || std::abs(p.y - z.centre.y) > s.y * 0.5f || std::abs(p.z - z.centre.z) > s.z * 0.5f) continue;
            const float volume = s.x * s.y * s.z;
            if (best == nullptr || z.zone.priority > best->zone.priority || (z.zone.priority == best->zone.priority && volume < bestVolume)) {
                best = &z;
                bestVolume = volume;
            }
        }
        return best;
    };

    // Scene emitters: start the ones not yet playing, follow the ones that are, stop the ones that went away.
    for (auto& [key, state] : emitterVoices_) state.seen = false;
    for (const auto& e : emitters) {
        auto& state = emitterVoices_[e.key];
        state.seen = true;
        const auto clip = e.emitter.clip.toStdString();
        if (state.clip != clip) {
            if (state.voice > 0) mixer_.Stop(state.voice);
            state = {};
            state.seen = true;
            state.clip = clip;
        }
        float l = 0, r = 0;
        const bool alive = state.voice > 0 && mixer_.VoiceLevels(state.voice, l, r);
        if (!e.emitter.playing || clip.empty()) {
            if (alive) mixer_.Set(state.voice, "fade_out", 0.25);
            state.voice = -1;
            state.ended = false;   // playing again later starts it from the beginning
            continue;
        }
        if (!alive) {
            if (state.voice > 0 && !e.emitter.loop) state.ended = true;   // a one-shot emitter plays once
            state.voice = -1;
            if (state.ended || state.failed) continue;
            state.voice = PlayClip(clip, e.position.x, e.position.y, e.position.z);
            if (state.voice < 0) { state.failed = true; continue; }   // not audio, or not found: not retried every frame
            const auto& a = e.emitter;
            mixer_.Set(state.voice, "loop", a.loop ? 1 : 0);
            mixer_.Set(state.voice, "spatial", a.spatial ? 1 : 0);
            mixer_.Set(state.voice, "bus", std::clamp(a.bus, 0, audio::RuntimeMixer::busCount - 1));
            mixer_.Set(state.voice, "min_distance", a.minDistance);
            mixer_.Set(state.voice, "max_distance", a.maxDistance);
            if (a.reverb >= 0.0f) mixer_.Set(state.voice, "reverb", a.reverb);
            mixer_.Set(state.voice, "doppler", a.doppler);
            if (a.fadeIn > 0.0f) mixer_.Set(state.voice, "fade_in", a.fadeIn);
        } else {
            mixer_.Move(state.voice, e.position.x, e.position.y, e.position.z);
        }
        // Live settings follow the component (an edit, or a plugin changing it) every frame.
        mixer_.Set(state.voice, "gain", e.emitter.volume);
        mixer_.Set(state.voice, "pitch", e.emitter.pitch);
        mixer_.Set(state.voice, "lowpass", e.emitter.lowpass);
        mixer_.Set(state.voice, "highpass", e.emitter.highpass);
    }
    for (auto it = emitterVoices_.begin(); it != emitterVoices_.end();) {
        if (it->second.seen) { ++it; continue; }
        if (it->second.voice > 0) mixer_.Set(it->second.voice, "fade_out", 0.25);
        it = emitterVoices_.erase(it);
    }

    // Zones: the listener's space sets the reverb; a voice on the other side of a zone's walls is muffled and quieter.
    const auto* here = zoneOf(listener);
    listenerZone_ = here != nullptr ? here->key : std::string();
    // Environmental volumes: the listener's medium (eased over its transition) muffles, quietens and reverberates everything
    // it hears; under water most of all (docs/ENVIRONMENT_VOLUMES.md).
    {
        const auto evaluation = environment::Evaluate(SceneVolumes(), { listener.x, listener.y, listener.z });
        const double now = juce::Time::getMillisecondCounterHiRes() * 0.001;
        listenerMedium_.Update(evaluation, lastVolumeSeconds_ > 0.0 ? static_cast<float>(now - lastVolumeSeconds_) : 0.0f);
        lastVolumeSeconds_ = now;
        listenerVolumes_ = evaluation.names;
        listenerUnderwater_ = evaluation.underwater;
    }
    const auto& medium = listenerMedium_.Current();
    float reverbRoom = 0.0f, reverbDamping = 0.0f, reverbWet = 0.0f, reverbWidth = 1.0f;
    if (here != nullptr) { reverbRoom = here->zone.roomSize; reverbDamping = here->zone.damping; reverbWet = here->zone.wet; reverbWidth = here->zone.width; }
    if (medium.reverbWet > reverbWet) { reverbWet = medium.reverbWet; reverbRoom = medium.reverbRoom; reverbDamping = 0.7f; }
    mixer_.SetReverb(reverbRoom, reverbDamping, reverbWet, reverbWidth);
    zonedVoices_ = 0;
    obstructedVoices_ = 0;
    obstructions_.clear();
    for (const auto& voice : mixer_.Voices()) {
        float gain = 1.0f, lowpass = 20000.0f;
        if (voice.spatial) {
            const auto blocked = acoustics_.Between({ voice.x, voice.y, voice.z }, { listener.x, listener.y, listener.z });
            if (blocked.blockers > 0) {
                gain *= blocked.gain;
                lowpass = std::min(lowpass, blocked.lowpassHz);
                ++obstructedVoices_;
            }
            obstructions_[voice.handle] = blocked;
            const auto* there = zoneOf({voice.x, voice.y, voice.z});
            if (here != nullptr && here != there) { gain *= here->zone.exteriorVolume; lowpass = std::min(lowpass, here->zone.exteriorLowpass); }
            if (there != nullptr && there != here) { gain *= there->zone.exteriorVolume; lowpass = std::min(lowpass, there->zone.exteriorLowpass); }
        }
        gain *= medium.gain;
        lowpass = std::min(lowpass, medium.lowpassHz);
        if (gain < 1.0f || lowpass < 20000.0f) ++zonedVoices_;
        mixer_.SetZone(voice.handle, gain, lowpass);
    }
}

juce::var ClientPresentation::Inspect() const
{
    auto* object = new juce::DynamicObject();
    object->setProperty("active", active_);
    object->setProperty("plugins", static_cast<int>(plugins_.size()));
    object->setProperty("decor", static_cast<int>(decor_.size()));
    object->setProperty("faults", static_cast<int>(host_.moduleFaults().size()));
    object->setProperty("voices", static_cast<int>(mixer_.VoiceCount()));
    {
        auto* events = new juce::DynamicObject();
        events->setProperty("handled", static_cast<juce::int64>(eventsHandled_));
        events->setProperty("lastName", juce::String(lastEventName_));
        events->setProperty("lastSequence", static_cast<juce::int64>(lastEventSequence_));
        events->setProperty("lastArguments", lastEventArguments_);
        events->setProperty("vfx", static_cast<juce::int64>(vfxEventsHandled_));
        events->setProperty("impacts", static_cast<juce::int64>(impactsHandled_));
        events->setProperty("impactSounds", static_cast<juce::int64>(impactSounds_));
        events->setProperty("marks", static_cast<juce::int64>(marksHandled_));
        events->setProperty("hapticEvents", static_cast<juce::int64>(hapticEvents_));
        events->setProperty("hapticsPlayed", static_cast<juce::int64>(hapticsPlayed_));
        object->setProperty("events", juce::var(events));
    }
    {
        auto* seq = new juce::DynamicObject();
        seq->setProperty("playing", sequence_ && sequence_->Playing());
        seq->setProperty("ms", sequence_ ? static_cast<int>(cinematics::Sequence::TicksToSeconds(sequence_->Tick()) * 1000.0) : 0);
        seq->setProperty("camera", sequence_ ? juce::String(sequence_->ActiveCameraTarget()) : juce::String());
        seq->setProperty("pendingEvents", static_cast<int>(sequenceEvents_.size()));
        object->setProperty("sequence", juce::var(seq));
    }
    {
        auto* audioState = new juce::DynamicObject();
        {
            auto* volumes = new juce::DynamicObject();
            juce::Array<juce::var> inside;
            for (const auto& name : listenerVolumes_) inside.add(juce::String(name));
            volumes->setProperty("inside", inside);
            volumes->setProperty("underwater", listenerUnderwater_);
            volumes->setProperty("enters", static_cast<juce::int64>(listenerMedium_.Enters()));
            volumes->setProperty("exits", static_cast<juce::int64>(listenerMedium_.Exits()));
            volumes->setProperty("lowpass", listenerMedium_.Current().lowpassHz);
            volumes->setProperty("gain", listenerMedium_.Current().gain);
            {
                const std::lock_guard<std::mutex> lock(volumesMutex_);
                volumes->setProperty("runtime", static_cast<int>(runtimeVolumes_.size()));
            }
            audioState->setProperty("volumes", juce::var(volumes));
        }
        const auto reverb = mixer_.Reverb();
        audioState->setProperty("listenerZone", juce::String(listenerZone_));
        audioState->setProperty("reverb", juce::Array<juce::var>{reverb.roomSize, reverb.damping, reverb.wet, reverb.width});
        audioState->setProperty("emitters", static_cast<int>(emitterVoices_.size()));
        audioState->setProperty("zonedVoices", zonedVoices_);
        audioState->setProperty("acousticBoxes", static_cast<int>(acoustics_.Size()));
        audioState->setProperty("obstructedVoices", obstructedVoices_);
        audioState->setProperty("peak", mixer_.LastPeak());
        juce::Array<juce::var> list;
        for (const auto& v : mixer_.Voices()) {
            auto* item = new juce::DynamicObject();
            item->setProperty("handle", static_cast<juce::int64>(v.handle));
            item->setProperty("clip", juce::String(v.clip));
            item->setProperty("position", juce::Array<juce::var>{v.x, v.y, v.z});
            item->setProperty("bus", v.bus);
            item->setProperty("level", v.level);
            item->setProperty("gain", v.gain);
            item->setProperty("fade", v.fade);
            item->setProperty("occlusion", v.occlusion);
            if (const auto found = obstructions_.find(v.handle); found != obstructions_.end()) {
                item->setProperty("blockers", found->second.blockers);
                item->setProperty("transmission", found->second.transmission);
                item->setProperty("wallLowpass", found->second.lowpassHz);
            }
            item->setProperty("doppler", v.doppler);
            item->setProperty("lowpass", v.lowpass);
            item->setProperty("highpass", v.highpass);
            item->setProperty("reverbSend", v.reverb);
            item->setProperty("spatial", v.spatial);
            item->setProperty("loop", v.loop);
            item->setProperty("streamed", v.streamed);
            list.add(juce::var(item));
        }
        audioState->setProperty("voices", list);
        object->setProperty("audio", juce::var(audioState));
    }
    auto* environment = new juce::DynamicObject();
    for (const auto& [key, value] : environment_) environment->setProperty(juce::Identifier(key.c_str()), value);
    object->setProperty("environment", juce::var(environment));
    object->setProperty("localFields", static_cast<int>(localFields_.size()));
    std::int64_t localTris = 0;
    {
        std::lock_guard lock(world_.RegistryMutex());
        const auto& reg = world_.Registry();
        for (const auto& [k, ent] : localFields_) {
            (void)k;
            if (!reg.valid(ent)) continue;
            if (const auto* gs = reg.try_get<scene::GeneratedSurface>(ent); gs && gs->data)
                localTris += static_cast<std::int64_t>(gs->data->indices.size() / 3);
        }
    }
    object->setProperty("localFieldTriangles", localTris);
    return juce::var(object);
}
} // namespace ce::gameplay
