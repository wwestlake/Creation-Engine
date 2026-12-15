#pragma once

#include "Environment/EnvironmentVolumes.h"
#include <mutex>
#include <array>
#include <cstdint>
#include <deque>
#include <memory>
#include <functional>
#include <map>
#include <unordered_map>
#include <vector>

#include <entt/entt.hpp>
#include <juce_core/juce_core.h>

#include "Audio/AcousticGeometry.h"
#include "Audio/RuntimeMixer.h"
#include "Cinematics/Sequence.h"
#include "Frust/EngineFrustHost.h"
#include "Gameplay/GameplayProtocol.h"
#include "Runtime/RuntimeWorldRunner.h"
#include "Scene/GeneratedGeometry.h"
#include "Scene/ObjectDefinitions.h"
#include "engine/job_scheduler.h"

namespace ce::scene { struct MeshRenderer; }

namespace ce::gameplay
{
// Client-side presentation scripting (Order 005, Phase 3). It runs the game's client and shared plugins on one client, against what
// the server has already replicated, and lets them make decorative objects that exist only here: no entity is created on the
// server, nothing is replicated, and a client plugin cannot reach an authoritative function (the plugin catalog refuses it).
// A baseline resynchronisation replaces the client's world, so decor is forgotten and the plugins are told to rebuild it.
class ClientPresentation final
{
public:
    explicit ClientPresentation(engine::World& world);
    ~ClientPresentation();

    // Loads the client and shared plugins. A game with none is valid and leaves this inactive. On failure, `error` says why.
    bool Start(const runtime::RuntimeGameSource& source, juce::String& error);
    void Stop();
    // Live patching of the client and shared plugins this presentation runs (docs/LIVE_PATCHING.md), re-read from `source`:
    // the same contract as RuntimeWorldRunner::Patch. Plugins are patched in place; one the game adds or drops takes effect
    // when the client starts again.
    struct PatchCounts
    {
        int patched = 0, unchanged = 0, failed = 0;
        juce::StringArray modules;
    };
    PatchCounts Patch(const runtime::RuntimeGameSource& source, std::int64_t tick);
    // Where the Steam status (Runtime::StatusJson) is written whenever its state changes while the steam plugin runs. Empty:
    // DJEHUTI_STEAM_STATUS, else nowhere. Set before Start.
    void SetSteamStatusFile(std::string path) { steamStatusFile_ = std::move(path); }
    [[nodiscard]] bool Active() const noexcept { return active_; }

    // The world was replaced by a fresh baseline: forget local decor (it went with the old world) and tell the plugins.
    // `sceneChanged` false is a resynchronisation of the same scene (a remote client's periodic keyframe): sounds carry on
    // (scene emitters are matched again by instance id, plugin voices keep their handles) and client-local terrain persists.
    void Baseline(std::int64_t tick, bool sceneChanged = true);
    // Preserve & reattach client-local reconstructed volumetric terrain across same-scene server baseline restores (zero flicker/GPU re-upload).
    struct PreservedLocalChunk { std::string chunkKey; engine::DVec3 worldOrigin{}; scene::Geometry surface; };
    std::vector<PreservedLocalChunk> PreserveLocalTerrainBeforeRestore();
    void RestoreLocalTerrainAfterRestore(const std::vector<PreservedLocalChunk>& chunks, engine::DVec3 clientFrameOrigin);
    // Sandboxed local disk directory for persistent client region caches (engine_client_cache_*).
    void SetCacheDirectory(juce::File dir) { cacheDir_ = std::move(dir); }
    void SetClientFrameOrigin(engine::DVec3 origin) { clientFrameOrigin_ = origin; }
    [[nodiscard]] std::size_t LocalFieldCount() const noexcept { return localFields_.size(); }
    // Once per presented frame, with the replicated application values and this player's own position (client frame).
    void Frame(std::int64_t tick, const juce::var& application, engine::Vec3 playerPosition);
    // Transient events the server sent this player, oldest first: each runs every plugin's on_client_event(sequence) hook,
    // which reads the event with engine_client_event_name and engine_client_event_arg_*. Call before Frame.
    void Events(std::vector<TransientEvent> events);

    // Where the outdoors settings a plugin makes go (the viewport that draws them). Keys: enabled (0/1), time_of_day (hours),
    // fog_density, overcast. The last value of each is also kept here for diagnostics.
    void SetEnvironmentSink(std::function<void(const std::string&, double)> sink) { environmentSink_ = std::move(sink); }
    // The built-in engine.vfx server event (engine_gameplay_vfx_*): action, emitter name or instance id, count, world
    // position. Handled by the engine, not passed to client plugins.
    using VfxSink = std::function<void(const std::string& action, const std::string& emitter, int count, const std::array<float, 3>& position)>;
    void SetVfxSink(VfxSink sink) { vfxSink_ = std::move(sink); }
    std::int64_t VfxEventsHandled() const { return vfxEventsHandled_; }
    // Server impact marks (engine.decal): id, template decal (name or instance id), point, surface normal, size factor,
    // lifetime left in seconds (0 = until replaced). Kept by the viewport, not the world: a resynchronised world keeps them.
    using MarkSink = std::function<void(std::int64_t, const std::string&, const std::array<float, 3>&, const std::array<float, 3>&, float, float)>;
    void SetMarkSink(MarkSink sink) { markSink_ = std::move(sink); }
    void SetMarkClearSink(std::function<void()> sink) { markClearSink_ = std::move(sink); }
    // Haptic pulses on this player's controllers (engine.haptic, engine_client_haptic): hand 0 left or 1 right, amplitude,
    // seconds; false when it cannot play (no headset).
    void SetHapticSink(std::function<bool(int, float, float)> sink) { hapticSink_ = std::move(sink); }
    // Runtime textures (docs/RUNTIME_TEXTURES.md): where engine_client_texture_* go, normally the client's viewport.
    struct TextureSinks {
        std::function<bool(const std::string& name, int width, int height, const std::vector<float>& linearRgba, bool data)> pixels;
        std::function<bool(const std::string& name, const std::string& graph, const std::string& output,
                           const std::map<std::string, double>& params)> graph;
        std::function<std::int64_t(const std::string& name)> generated;   // finished images, -1 when the last one failed
    };
    void SetTextureSinks(TextureSinks sinks) { textureSinks_ = std::move(sinks); }
    // Environmental volumes made or changed by this client's FRust (engine_client_volume_*); any thread.
    [[nodiscard]] std::vector<environment::Volume> RuntimeVolumes() const;
    // A drawn mesh's bounds in its own space, for the acoustic geometry (walls that muffle sound). Set by a host that draws;
    // without it no wall blocks sound (audio zones still apply).
    using MeshBounds = std::function<bool(const scene::MeshRenderer&, std::array<float, 3>&, std::array<float, 3>&)>;
    void SetMeshBounds(MeshBounds bounds) { meshBounds_ = std::move(bounds); }
    [[nodiscard]] std::size_t DecorCount() const noexcept { return decor_.size(); }
    // The runtime audio this client's plugins drive. The window plays it through a device; a test renders it directly.
    [[nodiscard]] audio::RuntimeMixer& Mixer() noexcept { return mixer_; }
    // Where the player hears from (the camera), once per frame. Also plays the scene's Audio Emitters and applies its Audio
    // Zones (the listener's reverb, sounds muffled through walls), with or without client plugins.
    void Listener(engine::Vec3 position, engine::Vec3 forward);
    // Where a playing cinematic sequence puts the camera: called each frame with (position, forward, true) while a sequence has an
    // active camera, and once with active=false when it lets go. The sequence directs presentation only; the server stays authoritative.
    void SetCameraSink(std::function<void(engine::Vec3, engine::Vec3, bool)> sink) { cameraSink_ = std::move(sink); }
    // What engine_client_leave_game does: the host closes the game for this player (its window, or the Player's world). It is
    // called later on the message thread, never from inside the plugin. Unset: the request is refused.
    void SetLeaveSink(std::function<void()> sink) { leaveSink_ = std::move(sink); }
    // Test and tool access: plays a sequence by name (policy 0 hold, 1 restore, 2 loop).
    bool PlaySequence(const std::string& name, std::int64_t policy);
    [[nodiscard]] juce::var Inspect() const;

private:
    engine::World& world_;
    frust::EngineFrustHost host_;
    std::string steamStatusFile_, steamStatusPath_, steamLastState_;
    bool steamActive_ = false;
    scene::ObjectDefinitionCatalog definitions_;
    std::unordered_map<std::int64_t, entt::entity> decor_;
    std::int64_t nextHandle_ = 1;
    juce::var application_;
    engine::Vec3 player_{};
    std::vector<std::string> plugins_;
    std::map<std::string, double> environment_;
    audio::RuntimeMixer mixer_;
    std::function<bool(const std::string&, std::string&)> readSequence_;
    std::unique_ptr<cinematics::Applier> sequenceApplier_;
    std::unique_ptr<cinematics::Player> sequence_;
    std::map<std::string, std::map<std::string, double>> virtualCameras_; // target "camera:<name>" -> its properties
    std::deque<std::string> sequenceEvents_;
    std::function<void(engine::Vec3, engine::Vec3, bool)> cameraSink_;
    std::function<void()> leaveSink_;
    bool leaving_ = false;
    bool cameraHeld_ = false;
    double lastFrameSeconds_ = 0.0;
    std::function<bool(const std::string&, std::vector<std::uint8_t>&)> readAudio_;
    std::function<void(const std::string&, double)> environmentSink_;
    VfxSink vfxSink_;
    std::int64_t vfxEventsHandled_ = 0;
    MarkSink markSink_;
    std::function<void()> markClearSink_;
    std::function<bool(int, float, float)> hapticSink_;
    TextureSinks textureSinks_;
    MeshBounds meshBounds_;
    audio::AcousticGeometry acoustics_;                       // rebuilt from the drawn meshes every audio update
    std::map<std::int64_t, audio::Obstruction> obstructions_;  // by voice, for inspection
    int obstructedVoices_ = 0;
    std::map<std::string, std::map<std::string, double>> textureParams_;   // staged per texture name
    mutable std::mutex volumesMutex_;
    std::map<std::string, environment::Volume> runtimeVolumes_;           // by name
    environment::Transition listenerMedium_;
    std::vector<std::string> listenerVolumes_;
    bool listenerUnderwater_ = false;
    double lastVolumeSeconds_ = 0.0;
    std::int64_t impactsHandled_ = 0, impactSounds_ = 0, marksHandled_ = 0, hapticEvents_ = 0, hapticsPlayed_ = 0;
    std::int64_t PlayClip(const std::string& clip, float x, float y, float z);
    void SceneAudio(engine::Vec3 listener);
    bool SetVolume(const std::string& name, const std::string& key, double value);
    [[nodiscard]] std::vector<environment::Volume> SceneVolumes() const;
    struct EmitterVoice { std::int64_t voice = -1; std::string clip; bool ended = false, failed = false; bool seen = false; };
    std::unordered_map<std::string, EmitterVoice> emitterVoices_;   // scene emitter (instance id) -> its voice
    std::string listenerZone_;
    int zonedVoices_ = 0;
    bool Haptic(int hand, float amplitude, float seconds);
    bool active_ = false;
    const TransientEvent* currentEvent_ = nullptr;
    std::uint64_t eventsHandled_ = 0;
    std::string lastEventName_;
    std::int64_t lastEventSequence_ = 0;
    juce::var lastEventArguments_;
    engine::JobScheduler clientJobs_{4};
    std::unordered_map<std::string, entt::entity> localFields_;
    std::unordered_map<std::string, std::uint64_t> localFieldJobs_;
    std::uint64_t localFieldSeq_ = 0;
    engine::DVec3 clientFrameOrigin_{};
    juce::File cacheDir_;
    static constexpr std::size_t decorLimit = 4096;
    static constexpr std::size_t localFieldLimit = 2048;
};
} // namespace ce::gameplay
