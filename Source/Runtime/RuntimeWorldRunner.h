#pragma once

#include <functional>

#include <juce_data_structures/juce_data_structures.h>

#include "Material/MaterialAssets.h"
#include "Plugins/GamePlugins.h"
#include "Project/EngineGameDocument.h"
#include "Content/ContentLayers.h"
#include "GameUi/Localization.h"
#include "Diagnostics/Profiler.h"

namespace ce::assets { struct GameResources; }
namespace ce::physics { class PhysicsWorld; }
namespace ce::frust { class EngineFrustHost; class PodCatalog; struct PodEntry; }
namespace ce::scene { class ObjectDefinitionCatalog; }

namespace ce::runtime
{

// A game and its content source belong to one runtime. Disk paths and the
// rendering/input devices never enter the simulation loop.
struct RuntimeGameSource
{
    project::GameDocumentInfo game;
    std::function<bool(const project::SceneDocumentInfo&, juce::ValueTree&, juce::String&)> readScene;
    std::function<bool(frust::PodCatalog&, juce::String&)> readPods;
    // The game's authored object definitions (the runtime-spawnable catalog). Optional: a game with none cannot spawn objects.
    std::function<bool(scene::ObjectDefinitionCatalog&, juce::String&)> readObjectDefinitions;
    std::function<bool(const std::string&)> assetExists;
    std::function<bool(const std::string&, std::string&)> readModule;
    std::vector<std::string> comboNames;
    // The game's material graph assets, compiled and with their texture references resolved (no GL needed). Empty for a source
    // with none.
    std::function<material::MaterialLibrary()> loadMaterials;
    // The raw bytes of the authored terrain asset with this name (docs/TERRAIN_AUTHORING.md); false with a sentence in `error`.
    std::function<bool(const std::string&, std::vector<std::uint8_t>&, std::string&)> loadTerrain;
    // The game's plugins (Plugins/GamePlugins.h), discovered and validated; a server runtime loads the server and shared ones.
    // Optional: a game with none has none.
    std::function<bool(plugins::Catalog&, juce::String&)> readPlugins;
    // The raw bytes of a game sound, for the runtime mixer. Optional. `asset:<id or version id>` names a registered audio asset
    // (AssetKind::audio) in the game's catalog, by stable identity, whichever app published it; any other name is a file under
    // the game's code root, audio/<name>.
    std::function<bool(const std::string&, std::vector<std::uint8_t>&)> readAudio;
    // A cinematic sequence document (cinematics/<name>.sequence.json under the code root), as JSON text. Optional.
    std::function<bool(const std::string&, std::string&)> readSequence;
    // The content layers this source was composed from (Content/ContentLayers.h, docs/CONTENT_LAYERS.md). A non-empty
    // contentError refuses the start: a stack with an unknown, invalid or out-of-order layer never runs. contentLayers is the
    // report shown to the author and in inspection; the identity and layer identities go into the network compatibility check.
    juce::String contentError, contentSummary, contentIdentity;
    juce::StringArray contentLayerIdentities;
    juce::var contentLayers;
    // Authored game content documents under the code root's content/ folder (docs/ITEMS_AND_INVENTORY.md, "Item content"):
    // item and socket definitions, container layouts, a plugin's tables. Content layers compose them file by file, so a
    // layer adds items with new files and replaces one by shipping the same path. Optional: a source with none has none.
    std::function<bool(const std::string&, std::string&)> readContent;
    std::function<std::vector<std::string>(const std::string&)> listContent;
};

RuntimeGameSource FromResources(assets::GameResources,project::GameDocumentInfo);
// An authored game with the project's content layers in its saved load order; `layersOption` ("a,b" or "none") overrides the
// order for one run, so a combination can be tried without changing the project.
RuntimeGameSource FromProject(creation::assets::ProjectSession session, project::GameDocumentInfo game,
                              const juce::String& layersOption = {});
// A composed layer stack and its report.
RuntimeGameSource FromStack(const content::Stack& stack, project::GameDocumentInfo game);

class RuntimeWorldRunner final
{
public:
    static constexpr float defaultStepSeconds = 1.0f / 30.0f;

    struct Hooks
    {
        std::function<void(float)> afterPhysics;
        std::function<void()> beforeSceneChange;
        std::function<void()> afterSceneChange;
        std::function<bool()> canChangeScene;
        std::function<bool(const project::SceneDocumentInfo&, juce::ValueTree&, juce::String&)> prepareScene;
    };

    RuntimeWorldRunner(engine::World& world, physics::PhysicsWorld& physics, frust::EngineFrustHost& frust,
                       float stepSeconds = defaultStepSeconds);
    ~RuntimeWorldRunner();

    RuntimeWorldRunner(const RuntimeWorldRunner&) = delete;
    RuntimeWorldRunner& operator=(const RuntimeWorldRunner&) = delete;

    bool Start(RuntimeGameSource source, project::SceneDocumentInfo scene, juce::ValueTree initialState = {},
               const std::function<bool(juce::String&)>& prepareHost = {}, engine::Tick initialTick = 0);
    void Stop();

    // Called once for each scheduled tick or explicit step. All operations
    // run on the runtime owner's thread. Device acquisition is host-owned.
    void Tick(const Hooks& hooks = {});
    bool PrepareAddedEntities();
    // A streamed world adds entities as regions load, so a behavior can first be needed in the middle of a tick. Compiling a
    // behavior takes long enough to stall a tick (and drop the connected clients), so with this set every Behavior Pod the game
    // defines is loaded when the world starts, not when its first entity appears. A Pod that fails to load here is reported
    // and skipped; it only fails the world when an entity actually attaches it.
    void SetPreloadAllBehaviors(bool enabled) noexcept { preloadAllBehaviors_ = enabled; }

    // Live patching (docs/LIVE_PATCHING.md): re-reads the game's Behavior Pods and server/shared plugins from the source the world
    // was started with and swaps every changed module into the running world (EngineFrustHost::patch*). A module whose new
    // source does not compile keeps running as it was and is reported; a plugin the game now declares is loaded, and one it no
    // longer declares is unloaded. Runs on the runtime owner's thread, between ticks.
    struct PatchReport
    {
        bool running = false;
        int patched = 0, unchanged = 0, failed = 0, added = 0, removed = 0;
        juce::StringArray modules;    // "behavior <id>: patched", "plugin <name>: failed: <message>", ...
        double milliseconds = 0.0;
        std::uint64_t tick = 0;
        [[nodiscard]] juce::var Describe() const;
    };
    PatchReport Patch();
    [[nodiscard]] const PatchReport& LastPatch() const noexcept { return lastPatch_; }
    [[nodiscard]] int PatchRuns() const noexcept { return patchRuns_; }

    [[nodiscard]] bool LoadTerrain(const std::string& name, std::vector<std::uint8_t>& raw, std::string& error) const
    {
        if (!source_.loadTerrain) { error = "This game has no terrain assets."; return false; }
        return source_.loadTerrain(name, raw, error);
    }
    [[nodiscard]] const juce::String& ContextId() const noexcept { return contextId_; }
    [[nodiscard]] const project::GameDocumentInfo& Game() const noexcept { return source_.game; }
    [[nodiscard]] const project::SceneDocumentInfo& Scene() const noexcept { return scene_; }
    [[nodiscard]] const juce::String& LastError() const noexcept { return error_; }
    [[nodiscard]] bool IsPlaying() const noexcept { return playing_; }
    [[nodiscard]] float StepSeconds() const noexcept { return stepSeconds_; }
    // The material graph assets the game was started with and what loading them found. Problems do not stop the world: a
    // material with an unresolvable texture is reported here and in the log, and the rest of the world runs.
    [[nodiscard]] const material::MaterialLibrary& Materials() const noexcept { return materials_; }
    [[nodiscard]] juce::var MaterialDiagnostics() const { return materials_.Describe(); }
    // Per-system cost of a simulation tick (docs/PROFILER.md) and the graph trace of what scripts did.
    [[nodiscard]] juce::var DescribeProfile() const { return profiler_.Describe(); }
    [[nodiscard]] juce::var DescribeNavigation() const;
    [[nodiscard]] juce::var DescribeTrace(int limit, const std::string& function = {}, std::int64_t entity = -1) const;

private:
    localization::StringTable stringTable_;   // engine_text_lookup: loaded lazily from content localization/strings.json
    bool stringTableLoaded_ = false;
    // Records which nodes of a graph Pod call each host function, for the graph trace.
    void NoteGraphNodes(const std::string& id, const frust::PodEntry& entry);
    bool LoadBehaviors();
    bool LoadPlugins();
    void LoadMaterials();
    material::MaterialLibrary materials_;
    bool preloadAllBehaviors_ = false;
    PatchReport lastPatch_;
    int patchRuns_ = 0;
    void ApplyTransition(const Hooks& hooks);

    engine::World& world_;
    physics::PhysicsWorld& physics_;
    frust::EngineFrustHost& frust_;
    diagnostics::Profiler profiler_{ "tick" };
    const float stepSeconds_;
    const juce::String contextId_ = juce::Uuid().toString();
    RuntimeGameSource source_;
    project::SceneDocumentInfo scene_;
    juce::String pendingScene_;
    juce::String error_;
    bool playing_ = false;
};

} // namespace ce::runtime
