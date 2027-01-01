#include "MainComponent.h"
#include "Diagnostics/Unattended.h"
#include "Diagnostics/RenderDiagnostics.h"
#include "DeveloperApi/ProjectFileCommands.h"
#include "Content/ContentLayers.h"
#include "GameUi/GameUiDesigner.h"
#include "VR/PresentationConfig.h"
#include "VR/GameplayVrDemo.h"
#include "Deployment/ExportCommands.h"
#include "Runtime/RuntimeDeveloperInspection.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <mutex>
#include <creation/suite/SuiteStoragePaths.h>
#include <unordered_map>

#include <creation/services/SuiteVfsJsonStore.h>
#include <creation/services/SuiteVfsServiceClient.h>

#include <creation/ui/CreationSuiteLogos.h>
#include "Assets/AssetPackStore.h"
#include "Assets/EngineAssetPack.h"
#include "Character/CharacterSpawn.h"
#include "Diagnostics/EngineLog.h"
#include "Import/Importers/GltfAssetImporter.h"
#include "Scene/AssetPlacement.h"
#include "Scene/Components.h"
#include "Scene/EngineSceneSerializer.h"
#include "Scene/ObjectDefinitionNaming.h"
#include "Scene/ObjectDefinitions.h"
#include "Project/EngineGameDocument.h"
#include "Views/NewGameDialog.h"
#include "Views/OpenDocumentDialog.h"
#include "engine/foundation_gameplay.h"
#include "engine/tick_phase.h"

namespace {
constexpr juce::CommandID kRunGameClientCommand = 0x1001;
constexpr juce::CommandID kUndoInteractionCommand = 0x1002;
constexpr juce::CommandID kRedoInteractionCommand = 0x1003;
constexpr juce::CommandID kNewGameCommand = 0x1004;
constexpr juce::CommandID kNewSceneCommand = 0x1005;
constexpr juce::CommandID kSaveCommand = 0x1006;
constexpr juce::CommandID kImportCommand = 0x1007;
constexpr juce::CommandID kNewProjectCommand = 0x1008;
constexpr juce::CommandID kOpenProjectBrowserCommand = 0x1009;
// Editor views (docs/EDITOR_VIEWS.md).
constexpr juce::CommandID kFrameSelectedCommand = 0x100A;
constexpr juce::CommandID kViewPerspectiveCommand = 0x100B;
constexpr juce::CommandID kViewTopCommand = 0x100C;
constexpr juce::CommandID kViewFrontCommand = 0x100D;
constexpr juce::CommandID kViewRightCommand = 0x100E;

// menuItemSelected's ids for the View menu's "jump to panel" entries and the
// Help menu's About box -- plain PopupMenu ids, not routed through the
// ApplicationCommandManager (there's nothing to give these a keyboard
// shortcut or an enabled/disabled state, unlike the File/Edit commands above).
constexpr int kViewPanelItemIdBase = 9000;
constexpr int kViewResetLayoutItemId = 8999;
constexpr int kHelpAboutItemId = 8998;
constexpr int kGameUiDesignerItemId = 8999;
constexpr int kViewVREditorItemId = 8997;
constexpr int kFileOpenGameItemId = 8996;
constexpr int kFileOpenSceneItemId = 8995;
constexpr int kGameRunVrItemId = 8994;
constexpr int kGamePresentationItemId = 8993;
constexpr int kGameVrDemoItemId = 8992;
constexpr int kGameExportItemId=8991;
constexpr int kGameExportDemoItemId=8990;

struct DockPanelMenuEntry { const char* id; const char* label; };
constexpr DockPanelMenuEntry kDockPanelMenuEntries[] = {
    { "viewport", "Scene Viewport" },
    { "scene-graph", "Scene Graph" },
    { "scene-builtins", "Scene Built-ins" },
    { "properties", "Properties" },
    { "input-bindings", "Input Bindings" },
    { "lighting", "Lighting" },
    { "materials", "Materials" },
    { "terrain", "Terrain" },
    { "databases", "Game Databases" },
    { "steam", "Steam" },
    { "content-layers", "Content Layers" },
    { "editor-avatar", "Editor Avatar" },
    { "content-browser", "Content Browser" },
    { "profiler", "Profiler" },
    // "server"/"settings" deliberately not listed here -- both are still
    // non-functional PlaceholderPanel stubs ("coming soon"), which only
    // clutters the dock/menu right now. Not registered below either.
    // serverPanel_/settingsPanel_ themselves are untouched -- trivially
    // reversible once either is real.
    //
    // "pods"/"pod-info" also deliberately not listed here -- unlike every
    // other entry, they don't exist as dock tabs at all until a Pod is
    // open (OpenPodEditor(), called from the Content Browser), and now
    // there's one such pair per currently-open Pod rather than a single
    // fixed pair, so a permanent View-menu entry wouldn't even name the
    // right one. Open a Pod from its Content Browser row/right-click menu
    // instead; once open, its tab is right there to click on directly.
    // Pod/Asset Workflow plan Phase 5.
};

void showOperationError(const juce::String& title, const juce::String& detail)
{
    ce::diagnostics::Alert(juce::MessageBoxIconType::WarningIcon, title, detail);
}

class NonOwningPanelHost final : public juce::Component
{
public:
    explicit NonOwningPanelHost(juce::Component& component) : content(component) { addAndMakeVisible(content); }
    void resized() override { content.setBounds(getLocalBounds()); }
private:
    juce::Component& content;
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(NonOwningPanelHost)
};

}

class MainComponent::EditInputWatcher final : public juce::MouseListener, public juce::FocusChangeListener
{
public:
    explicit EditInputWatcher(MainComponent& owner) : owner_(owner)
    {
        juce::Desktop::getInstance().addGlobalMouseListener(this);
        juce::Desktop::getInstance().addFocusChangeListener(this);
    }
    ~EditInputWatcher() override
    {
        juce::Desktop::getInstance().removeFocusChangeListener(this);
        juce::Desktop::getInstance().removeGlobalMouseListener(this);
    }
    void mouseUp(const juce::MouseEvent&) override { owner_.ScheduleSceneCheckpoint(150); }
    void mouseWheelMove(const juce::MouseEvent&, const juce::MouseWheelDetails&) override { owner_.ScheduleSceneCheckpoint(400); }
    void globalFocusChanged(juce::Component*) override { owner_.ScheduleSceneCheckpoint(0); }

private:
    MainComponent& owner_;
};

MainComponent::MainComponent()
    : MainComponent(StartupProgressCallback{})
{
}

MainComponent::MainComponent(StartupProgressCallback startupProgressCallback)
    : viewport_(world_, interactions_, viewportRenderHost_),
      importPanel_(world_, viewport_, projectSession_),
      djehutiImportWatcher_(world_, viewport_, objectDefinitions_),
      lightPanel_(viewport_),
      materialsPanel_(viewport_, {[this] { return &projectSession_; }, [this] { return activeGame_.assetRoot(); }}),
      terrainPanel_(terrainEditor_, viewport_, {[this] { return &projectSession_; }, [this] { return activeGame_.assetRoot(); }}),
      contentBrowserPanel_(viewport_, importPanel_, podCatalog_, objectDefinitions_),
      startupProgressCallback_(std::move(startupProgressCallback)) {
    ReportStartupProgress("Preparing Engine runtime...", 0.10f);
    physicsWorld_.AttachToWorld(world_);
    // Note: this does NOT keep the storage service alive. RegisterSelf is a no-op for every program except the service
    // (SuiteProcessRegistry.cpp). The service is ensured at startup by SuiteVfsServiceClient::checkService (Main.cpp) and
    // started again on demand by SuiteVfsServiceClient::discover before every VFS operation.
    suiteProcessRegistration_.RegisterSelf("CreationEngine");
    importPanel_.SetObjectDefinitions(&objectDefinitions_);
    // ImportPanel is never mounted as a visible panel (Content Browser owns
    // import UI now) -- its own log_ would otherwise be invisible. Route
    // every import result line into the real engine log instead (visible
    // in the Log window, and persisted to the project's VFS) rather than
    // a transient status-bar line.
    importPanel_.onLogLine = [](const juce::String& line) { ce::diagnostics::EngineLog::Info("Import", line); };
    importPanel_.onContentChanged = [this] { contentBrowserPanel_.Refresh(); };
    inputBindingsPanel_.onCombosChanged = [this] { RefreshComboEventNodes(); };
    // See engineLogVfsWriter_'s own header comment for why this is a
    // one-time call, not something re-wired on every project open/close.
    engineLogVfsWriter_.SetSession(&projectSession_);

    commandManager_.registerAllCommandsForTarget(this);
    // Surface snap rests objects on the terrain too (docs/EDITOR_VIEWS.md).
    viewport_.surfaceRaycast = [this](juce::Vector3D<float> o, juce::Vector3D<float> d, float maxDistance) -> std::optional<float> {
        const auto hit = terrainEditor_.Raycast({o.x, o.y, o.z}, {d.x, d.y, d.z}, maxDistance);
        if (!hit) return std::nullopt;
        return static_cast<float>(*hit);
    };
    commandManager_.getKeyMappings()->addKeyPress(
        kRunGameClientCommand,
        juce::KeyPress('G', juce::ModifierKeys::ctrlModifier | juce::ModifierKeys::shiftModifier, 0));
    commandManager_.getKeyMappings()->addKeyPress(kUndoInteractionCommand, juce::KeyPress('Z', juce::ModifierKeys::ctrlModifier, 0));
    commandManager_.getKeyMappings()->addKeyPress(kRedoInteractionCommand, juce::KeyPress('Y', juce::ModifierKeys::ctrlModifier, 0));
    commandManager_.getKeyMappings()->addKeyPress(kFrameSelectedCommand, juce::KeyPress('F', 0, 0));
    commandManager_.getKeyMappings()->addKeyPress(kViewPerspectiveCommand, juce::KeyPress('1', juce::ModifierKeys::altModifier, 0));
    commandManager_.getKeyMappings()->addKeyPress(kViewTopCommand, juce::KeyPress('2', juce::ModifierKeys::altModifier, 0));
    commandManager_.getKeyMappings()->addKeyPress(kViewFrontCommand, juce::KeyPress('3', juce::ModifierKeys::altModifier, 0));
    commandManager_.getKeyMappings()->addKeyPress(kViewRightCommand, juce::KeyPress('4', juce::ModifierKeys::altModifier, 0));
    addKeyListener(commandManager_.getKeyMappings());

    // Keep the GL host outside the dock tree so switching tabs never tears
    // down its context. It must sit above the dock manager within the Scene
    // Viewport rectangle, however: the dock manager paints an opaque canvas.
    // A real nonzero starting size, not (0,0,0,0) -- JUCE never actually
    // creates the attached OpenGLContext against a component that starts
    // out zero-sized (confirmed by testing: newOpenGLContextCreated()
    // never fires at all, even after later resizes/repositions restore a
    // sane size). syncViewportRenderHost() corrects this to the real
    // on-screen placement as soon as the dock layout runs.
    viewportRenderHost_.setBounds(0, 0, 1280, 720);
    addAndMakeVisible(viewportRenderHost_);
    viewportRenderHost_.setInterceptsMouseClicks(false, false);
    viewport_.addComponentListener(this);

    ReportStartupProgress("Loading Suite settings...", 0.22f);
    juce::String suiteErr;
    suiteSettings_ = suiteSettingsStore_.load(suiteErr);
    loadAppSettings();
    editorAvatarPanel_.SetSelectedAvatar(editorAvatarAssetId_);
    editorAvatarPanel_.onSelectionChanged = [this](const juce::String& assetId) { SetEditorAvatar(assetId); };
    propertiesPanel_.playerCharacterAssetChoices = [] {
        return ce::assets::EngineAssetPack::characterAssetIds();
    };

    ReportStartupProgress("Loading FRust runtime...", 0.36f);
    std::string frustError;
    if (!frustHost_.loadBundled(frustError)) {
        juce::Logger::writeToLog("Djehuti Engine FRust host: " + juce::String(frustError));
    }
    objectDefinitionEditorPanel_ =
        std::make_unique<ce::views::ObjectDefinitionEditorPanel>(objectDefinitions_, podCatalog_, projectSession_);
    objectDefinitionEditorPanel_->installedMaterials = [this] { return viewport_.Catalog().MaterialNames(); };
    objectDefinitionEditorPanel_->partSurfaces = [this](const ce::scene::ObjectComponentEntry& c) {
        std::vector<juce::String> ids;
        const auto asset = viewport_.Catalog().Find(ce::scene::AssetCatalog::PartAssetKey(
            c.meshAssetId, c.meshAssetVersionId, c.meshPackId, c.meshPackVersion, c.meshNodeIndex));
        for (const auto& surface : asset.surfaces) ids.push_back(surface.id);
        return ids;
    };
    contentBrowserPanel_.onAssetOpened = [this](const creation::assets::AssetDescriptor& descriptor) {
        if (descriptor.kind == creation::assets::AssetKind::pod) {
            OpenPodEditor(descriptor.displayName);
        } else if (descriptor.kind == creation::assets::AssetKind::objectDefinition) {
            EnsureObjectDefinitionPanelOpen();
            objectDefinitionEditorPanel_->OpenDefinition(descriptor.displayName);
        } else if (descriptor.kind == creation::assets::AssetKind::game) {
            for (const auto& game : games_)
                if (game.catalogAssetId == descriptor.id) { selectGame(game.id); return; }
        } else if (descriptor.kind == creation::assets::AssetKind::scene) {
            // Content Browser browses every scene project-wide, not just
            // the active game's -- find which game owns this scene first,
            // switching games via selectGame (which already does the
            // save-then-load dance) before selecting the scene itself.
            for (const auto& game : games_) {
                for (const auto& scene : game.scenes) {
                    if (scene.catalogAssetId != descriptor.id) continue;
                    if (game.id != activeGame_.id) selectGame(game.id);
                    selectScene(scene.id);
                    return;
                }
            }
        }
    };
    contentBrowserPanel_.onPodCreated = [this](const juce::String& name) { OpenPodEditor(name); };
    contentBrowserPanel_.onObjectDefinitionCreated = [this](const juce::String& id) {
        EnsureObjectDefinitionPanelOpen();
        objectDefinitionEditorPanel_->OpenDefinition(id);
    };
    contentBrowserPanel_.onGameDeleteRequested = [this](const juce::String& catalogAssetId) {
        juce::String targetGameId;
        for (const auto& game : games_)
            if (game.catalogAssetId == catalogAssetId) { targetGameId = game.id; break; }
        if (targetGameId.isEmpty()) return;

        juce::String error;
        const bool wasActive = targetGameId == activeGame_.id;
        if (!ce::project::EngineGameDocumentStore::deleteGame(projectSession_, games_, targetGameId, error)) {
            headerBar_.setStatusText("Could not delete game: " + error);
            return;
        }
        contentBrowserPanel_.Refresh();
        if (wasActive && !games_.isEmpty()) selectGame(games_.getFirst().id);
    };
    contentBrowserPanel_.onSceneDeleteRequested = [this](const juce::String& catalogAssetId) {
        for (auto& game : games_) {
            juce::String targetSceneId;
            for (const auto& scene : game.scenes)
                if (scene.catalogAssetId == catalogAssetId) { targetSceneId = scene.id; break; }
            if (targetSceneId.isEmpty()) continue;

            juce::String error;
            if (!DeleteScene(game.id, targetSceneId, error)) headerBar_.setStatusText("Could not delete scene: " + error);
            return;
        }
    };
    // Editor UI/Workflow Overhaul plan, Phase 4: Content Browser's row
    // context menu's Rename action for Game/Scene rows -- same catalogAssetId
    // -> internal-id lookup shape as onGameDeleteRequested/onSceneDeleteRequested
    // above, reusing RenameGame/RenameScene (previously only reachable from
    // the now-deleted Explorer panel).
    contentBrowserPanel_.onGameRenameRequested = [this](const juce::String& catalogAssetId) {
        for (const auto& game : games_)
            if (game.catalogAssetId == catalogAssetId) { RenameGame(game.id); return; }
    };
    contentBrowserPanel_.onSceneRenameRequested = [this](const juce::String& catalogAssetId) {
        for (const auto& game : games_)
            for (const auto& scene : game.scenes)
                if (scene.catalogAssetId == catalogAssetId) { RenameScene(game.id, scene.id); return; }
    };
    // Content Browser is the only source that produces this description
    // shape (see ContentBrowserPanel::AssetRow::mouseDrag). Placement lives
    // here, not in ViewportComponent or ContentBrowserPanel, because it
    // needs projectSession_/objectDefinitions_/suiteSettings_ together --
    // an asset browser's job ends at "this asset exists"; where it lands
    // in a scene is this class's call, not the browser's or the importer's.
    viewport_.onAssetDropped = [this](const juce::String& description, juce::Point<int> localPosition) {
        HandleAssetDropped(description, localPosition);
    };
    sceneBuiltinsPanel_.onCreateBuiltIn = [this](ce::scene::BuiltInKind kind) { CreateBuiltIn(kind); };
    sceneGraphPanel_.onEntitySelected = [this](entt::entity entity) { interactions_.select(entity); };
    frustHost_.setActiveGameIdProvider([this] { return activeGame_.id.toStdString(); });
    frustHost_.setActiveSceneIdProvider([this] { return activeScene_.id.toStdString(); });
    // Backs core.asset.exists (Node/Behavior Graph Foundations plan Phase
    // 8, the first real capability node) -- a real query against
    // ProjectSession's asset catalog, not a stub.
    frustHost_.setAssetExistsProvider([this](const std::string& name) {
        if (!projectSession_.isValid()) return false;
        const juce::String target(name);
        for (const auto& asset : projectSession_.getManifest().assetCatalog.query({}))
            if (asset.displayName == target) return true;
        return false;
    });
    frustHost_.setInputActionSystem(&inputActionSystem_);
    runtimeFrustHost_.setInputActionSystem(&inputActionSystem_);
    // A running script edits and queries the authored terrain through the same validated edit path the brush uses (message
    // thread: the editor's runtime ticks there).
    runtimeFrustHost_.setTerrainBindings({
        [this](std::int64_t op, double x, double y, double z, double radius, double strength, std::int64_t material) {
            if (op < 0 || op > 4 || material < 0 || material > ce::engine::terrainMaximumMaterial) return false;
            ce::engine::TerrainEdit edit;
            edit.op = static_cast<ce::engine::TerrainBrushOp>(op);
            edit.centre = {x, y, z};
            edit.radius = radius;
            edit.strength = strength;
            edit.material = static_cast<std::uint16_t>(material);
            std::string error;
            return terrainEditor_.Edit(edit, error);
        },
        [this](double ox, double oy, double oz, double dx, double dy, double dz, double maxDistance) {
            const auto length = std::sqrt(dx * dx + dy * dy + dz * dz);
            if (!(length > 1.0e-9) || !std::isfinite(length)) return -1.0;
            const auto hit = terrainEditor_.Raycast({ox, oy, oz}, {dx / length, dy / length, dz / length}, maxDistance);
            return hit ? *hit : -1.0;
        },
        [this](double x, double z) {
            const auto height = terrainEditor_.HeightAt(x, z);
            return height ? *height : ce::frust::EngineFrustHost::terrainNoHeight;
        }});
    frustHost_.setPhysicsWorld(&physicsWorld_);

    headerBar_.setAppTitle("Djehuti Engine");
    headerBar_.setLogoImage(creation::ui::getSuiteLogoImage(creation::ui::SuiteLogoId::engine));
    headerBar_.setProjectLabel("Project: Untitled Engine");
    headerBar_.audioButton.setButtonText("Engine");
    headerBar_.tourButton.setButtonText("Tools");
    headerBar_.setTransportButtonVisible(CreationSuiteHeaderBar::TransportButtonSlot::rewind, false);
    headerBar_.setTransportButtonVisible(CreationSuiteHeaderBar::TransportButtonSlot::fastForward, false);
    headerBar_.setTransportButtonVisible(CreationSuiteHeaderBar::TransportButtonSlot::record, false);
    headerBar_.setTransportButtonVisible(CreationSuiteHeaderBar::TransportButtonSlot::loop, false);
    headerBar_.setTransportButtonVisible(CreationSuiteHeaderBar::TransportButtonSlot::click, false);
    headerBar_.setSeparatePauseButtonVisible(true);
    suiteShellController_.attach(headerBar_,
                                 {
                                     "Djehuti Engine",
                                     creation::assets::SuiteAppDomain::engine,
                                     juce::Colour(0xff15181d),
                                     creation::ui::SuiteAssetManagerCapability{ "Djehuti Engine", creation::assets::SuiteAppDomain::engine, { ".frust" }, { ".frust" } }
                                 },
                                 [this](const juce::String& status)
                                 {
                                     headerBar_.setStatusText(status);
                                 });
    suiteShellController_.onProjectOpenRequested = [this](const juce::String& projectId)
    {
        openProject(projectId);
    };
    headerBar_.onProjectMenuRequested = [this]
    {
        suiteShellController_.showProjectBrowser();
    };
    addAndMakeVisible(headerBar_);
    const auto executeTransport = [this](ce::developer::RuntimeAction action) {
        const juce::ScopedValueSetter<bool> allowDialogs(showPlayErrors_, true);
        try {
            runtimeCommands_.Execute(action);
        } catch (const ce::developer::Failure&) {
            // SetPlaying and StopRuntime already report actionable editor errors.
        }
    };
    headerBar_.onPlay = [this, executeTransport] {
        using namespace ce::developer;
        const auto phase = RuntimePhase();
        if (phase != Phase::running)
            executeTransport(phase == Phase::paused ? RuntimeAction::resume : RuntimeAction::start);
    };
    headerBar_.onPause = [executeTransport] { executeTransport(ce::developer::RuntimeAction::pause); };
    headerBar_.onStop = [executeTransport] { executeTransport(ce::developer::RuntimeAction::stop); };
    SetPlaybackStatus("Editing");

    inputBindingsPanel_.onGameUpdated = [this](const ce::project::GameDocumentInfo& updated, juce::String& error) {
        activeGame_ = updated;
        for (auto& game : games_)
            if (game.id == updated.id) { game = updated; break; }
        return ce::project::EngineGameDocumentStore::saveGames(projectSession_, games_, error);
    };

    menuBar_ = std::make_unique<juce::MenuBarComponent>(static_cast<juce::MenuBarModel*>(this));
    // No suite-wide dark LookAndFeel is set here either (see Creation
    // Station's MainComponent for the same fix/comment) -- without explicit
    // colours MenuBarComponent's default LookAndFeel_V4 scheme renders dark
    // text on a dark bar, invisible against this app's navy chrome.
    menuBar_->setColour(juce::TextButton::buttonColourId, juce::Colour(0xff1c2230));
    menuBar_->setColour(juce::TextButton::buttonOnColourId, juce::Colour(0xff2a3244));
    menuBar_->setColour(juce::TextButton::textColourOffId, juce::Colours::white);
    menuBar_->setColour(juce::TextButton::textColourOnId, juce::Colours::white);
    addAndMakeVisible(*menuBar_);
    propertiesPanel_.onEntityDestroying = [this](entt::entity entity) {
        auto& host = runtimeWorldRunner_.IsPlaying() ? runtimeFrustHost_ : frustHost_;
        host.notifyObjectDestroyed(entity, static_cast<std::int64_t>(world_.CurrentTick()));
    };
    // Editor UI/Workflow Overhaul plan, Phase 5 (Decision 4): object-first
    // Pod creation. If the selected entity already has an attached Pod,
    // just open its editor (the first one, if it somehow has more than
    // one -- no picker UI for that yet). If it has none, create one now
    // via the same logic the Create menu uses and attach it immediately,
    // so the code is connected from the instant it exists rather than a
    // separate later step.
    propertiesPanel_.onOpenEditorRequested = [this](entt::entity entity) {
        juce::String podName;
        {
            std::lock_guard<std::mutex> lock(world_.RegistryMutex());
            auto& registry = world_.Registry();
            if (!registry.valid(entity)) return;
            if (const auto* attachments = registry.try_get<ce::scene::BehaviorAttachments>(entity);
                attachments != nullptr && !attachments->podIds.empty()) {
                podName = attachments->podIds.front();
            }
        }
        if (podName.isEmpty()) {
            podName = contentBrowserPanel_.CreateNewPod(ce::frust::PodKind::Behavior);
            if (podName.isEmpty()) return; // creation failed; already reported to the user.
            std::lock_guard<std::mutex> lock(world_.RegistryMutex());
            auto& registry = world_.Registry();
            if (!registry.valid(entity)) return;
            registry.get_or_emplace<ce::scene::BehaviorAttachments>(entity).podIds.push_back(podName);
        }
        OpenPodEditor(podName);
    };
    ReportStartupProgress("Building editor workspace...", 0.58f);
    initialiseDockingWorkspace();

    dockManager_->activatePanel("viewport");
    SetPlaying(false);

    setSize(1400, 900);
    editInputWatcher_ = std::make_unique<EditInputWatcher>(*this);
    startTimerHz(30);
    textureBuilder_ = std::make_unique<ce::assets::GpuTextureBuilder>([this] { return &projectSession_; });

    if (StartDeveloperApi()) {
        FinishStartupProgress("Djehuti Engine is ready for developer automation.");
        return;
    }
    // The project, game and scene open on the first timer turn (timerCallback), not inside this constructor, so the
    // window answers and paints between building the workspace and loading the scene.
    ReportStartupProgress("Opening Suite project...", 0.78f);
    startupProjectRetryPending_ = true;
    nextStartupProjectRetrySeconds_ = 0.0;
}

MainComponent::~MainComponent() {
    WaitForSaveIdle();
    editInputWatcher_.reset();
    removeKeyListener(commandManager_.getKeyMappings());
    stopTimer();
    developerFixtureClientApi_.reset();
    developerFixtureClient_.reset();
    developerApi_.reset();
    if (playModeSceneSnapshot_.isValid()) StopRuntime();
    if (auto host = GameDataHost()) host->Close();
    steamPanel_.reset();
    contentLayersPanel_.reset();
    steamService_.reset();
    if (developerDiscoveryId_.isNotEmpty()) {
        creation::services::SuiteVfsServiceClient registry;
        if (registry.discover())
            registry.deregisterApp("engine-developer", developerDiscoveryId_);
    }
    gameClients_.clear();
}

void MainComponent::ReportStartupProgress(const juce::String& statusText, float progress)
{
    if (startupProgressCallback_)
        startupProgressCallback_(statusText, juce::jlimit(0.0f, 1.0f, progress));
}

void MainComponent::FinishStartupProgress(const juce::String& statusText)
{
    if (startupReadyReported_)
        return;

    startupReadyReported_ = true;
    ReportStartupProgress(statusText, 1.0f);
}

void MainComponent::paint(juce::Graphics& g) {
    g.fillAll(juce::Colour(0xff15181d));
}

void MainComponent::resized() {
    auto bounds = getLocalBounds();

    headerBar_.setBounds(bounds.removeFromTop(CreationSuiteHeaderBar::preferredHeight));
    if (menuBar_ != nullptr) menuBar_->setBounds(bounds.removeFromTop(28));

    if (dockManager_ != nullptr) dockManager_->setBounds(bounds);

    // Also synced here, not just from the viewport_ ComponentListener
    // callbacks above: viewport_'s own bounds/visible-flag can already be
    // in their final state by the time the real top-level window first
    // becomes visible (isShowing() only just turned true, with nothing on
    // viewport_ itself changing to fire a listener callback), which would
    // otherwise leave viewportRenderHost_ parked off-canvas forever.
    syncViewportRenderHost();
}

void MainComponent::getAllCommands(juce::Array<juce::CommandID>& commands)
{
    commands.add(kRunGameClientCommand);
    commands.add(kUndoInteractionCommand);
    commands.add(kRedoInteractionCommand);
    commands.add(kNewGameCommand);
    commands.add(kNewSceneCommand);
    commands.add(kSaveCommand);
    commands.add(kImportCommand);
    commands.add(kNewProjectCommand);
    commands.add(kOpenProjectBrowserCommand);
    commands.add(kFrameSelectedCommand);
    commands.add(kViewPerspectiveCommand);
    commands.add(kViewTopCommand);
    commands.add(kViewFrontCommand);
    commands.add(kViewRightCommand);
}

void MainComponent::getCommandInfo(juce::CommandID commandID, juce::ApplicationCommandInfo& result)
{
    if (commandID == kRunGameClientCommand)
    {
        result.setInfo("Run Game Client", "Open an isolated game client window", "Game", {});
        result.addDefaultKeypress('G', juce::ModifierKeys::ctrlModifier | juce::ModifierKeys::shiftModifier);
    }
    if (commandID == kUndoInteractionCommand)
    {
        result.setInfo("Undo", "Undo the last scene or graph edit", "Edit", {});
        result.addDefaultKeypress('Z', juce::ModifierKeys::ctrlModifier);
    }
    if (commandID == kRedoInteractionCommand)
    {
        result.setInfo("Redo", "Redo the last undone scene or graph edit", "Edit", {});
        result.addDefaultKeypress('Y', juce::ModifierKeys::ctrlModifier);
    }
    if (commandID == kNewGameCommand)
        result.setInfo("New Game", "Add a new game to this Suite project", "File", {});
    if (commandID == kNewSceneCommand)
    {
        result.setInfo("New Scene", "Add a new scene to the active game", "File", {});
        result.setActive(!activeGame_.id.isEmpty());
    }
    if (commandID == kSaveCommand)
    {
        result.setInfo("Save", "Save the active game and scene", "File", {});
        result.addDefaultKeypress('S', juce::ModifierKeys::ctrlModifier);
    }
    if (commandID == kImportCommand)
        result.setInfo("Import...", "Open a file browser to import assets", "File", {});
    if (commandID == kNewProjectCommand)
        result.setInfo("New Project...", "Create a new Suite project for Djehuti Engine", "Project", {});
    if (commandID == kOpenProjectBrowserCommand)
        result.setInfo("Open Project Browser...", "Browse and switch Suite projects", "Project", {});
    if (commandID == kFrameSelectedCommand) {
        result.setInfo("Frame Selected", "Move the view to frame the selected object", "View", {});
        result.addDefaultKeypress('F', 0);
        result.setActive(interactions_.selected() != entt::null);
    }
    const auto viewCommand = [&](juce::CommandID id, const char* name, const char* description, char key, ce::EditorViewMode mode) {
        if (commandID != id) return;
        result.setInfo(name, description, "View", {});
        result.addDefaultKeypress(key, juce::ModifierKeys::altModifier);
        result.setTicked(viewport_.GetEditorViewMode() == mode);
    };
    viewCommand(kViewPerspectiveCommand, "Perspective View", "The fly camera", '1', ce::EditorViewMode::perspective);
    viewCommand(kViewTopCommand, "Top View", "A parallel view straight down", '2', ce::EditorViewMode::top);
    viewCommand(kViewFrontCommand, "Front View", "A parallel view along -Z", '3', ce::EditorViewMode::front);
    viewCommand(kViewRightCommand, "Right View", "A parallel view along -X", '4', ce::EditorViewMode::right);
}

bool MainComponent::perform(const juce::ApplicationCommandTarget::InvocationInfo& info)
{
    if (info.commandID == kRunGameClientCommand)
    {
        openGameClient();
        return true;
    }
    if (info.commandID == kUndoInteractionCommand) {
        if (auto* graph = FocusedGraphPanel()) return graph->UndoGraphEdit();
        return UndoSceneEdit();
    }
    if (info.commandID == kRedoInteractionCommand) {
        if (auto* graph = FocusedGraphPanel()) return graph->RedoGraphEdit();
        return RedoSceneEdit();
    }
    if (info.commandID == kNewGameCommand) { createGame(); return true; }
    if (info.commandID == kNewSceneCommand) { createScene(); return true; }
    if (info.commandID == kSaveCommand) { saveSessionToDisk(true, true); return true; }
    if (info.commandID == kImportCommand)
    {
        if (dockManager_ != nullptr) dockManager_->activatePanel("content-browser");
        importPanel_.BrowseAndImport();
        return true;
    }
    if (info.commandID == kNewProjectCommand) { createNewProject(); return true; }
    if (info.commandID == kOpenProjectBrowserCommand) { suiteShellController_.showProjectBrowser(); return true; }
    if (info.commandID == kFrameSelectedCommand) return viewport_.FrameEntity();
    if (info.commandID == kViewPerspectiveCommand) { viewport_.SetEditorViewMode(ce::EditorViewMode::perspective); return true; }
    if (info.commandID == kViewTopCommand) { viewport_.SetEditorViewMode(ce::EditorViewMode::top); return true; }
    if (info.commandID == kViewFrontCommand) { viewport_.SetEditorViewMode(ce::EditorViewMode::front); return true; }
    if (info.commandID == kViewRightCommand) { viewport_.SetEditorViewMode(ce::EditorViewMode::right); return true; }
    return false;
}

juce::StringArray MainComponent::getMenuBarNames()
{
    return { "File", "Edit", "View", "Game", "Project", "Help" };
}

juce::PopupMenu MainComponent::getMenuForIndex(int topLevelMenuIndex, const juce::String&)
{
    juce::PopupMenu menu;

    if (topLevelMenuIndex == 0) // File
    {
        menu.addCommandItem(&commandManager_, kNewGameCommand);
        menu.addCommandItem(&commandManager_, kNewSceneCommand);
        menu.addSeparator();

        menu.addItem(kFileOpenGameItemId, "Open Game...", !games_.isEmpty());
        menu.addItem(kFileOpenSceneItemId, "Open Scene...", !activeGame_.scenes.isEmpty());
        menu.addSeparator();
        menu.addCommandItem(&commandManager_, kSaveCommand);
        menu.addSeparator();
        menu.addCommandItem(&commandManager_, kImportCommand);
        return menu;
    }

    if (topLevelMenuIndex == 1) // Edit
    {
        menu.addCommandItem(&commandManager_, kUndoInteractionCommand);
        menu.addCommandItem(&commandManager_, kRedoInteractionCommand);
        return menu;
    }

    if (topLevelMenuIndex == 2) // View
    {
        int itemId = kViewPanelItemIdBase;
        for (const auto& entry : kDockPanelMenuEntries)
            menu.addItem(itemId++, entry.label);
        menu.addSeparator();
        menu.addCommandItem(&commandManager_, kFrameSelectedCommand);
        menu.addCommandItem(&commandManager_, kViewPerspectiveCommand);
        menu.addCommandItem(&commandManager_, kViewTopCommand);
        menu.addCommandItem(&commandManager_, kViewFrontCommand);
        menu.addCommandItem(&commandManager_, kViewRightCommand);
        menu.addSeparator();
        menu.addItem(kViewVREditorItemId, "Enable VR Editor", true, viewport_.IsVREditorEnabled());
        menu.addItem(kViewResetLayoutItemId, "Reset Layout");
        return menu;
    }

    if (topLevelMenuIndex == 3) // Game
    {
        menu.addCommandItem(&commandManager_, kRunGameClientCommand);
        const auto available=projectSession_.isValid() && activeGame_.id.isNotEmpty();
        menu.addItem(kGameRunVrItemId,"Run in VR",available && !activeScene_.id.isEmpty() &&
            activeGame_.vr.presentation!=ce::engine::vr::Presentation::desktop);
        menu.addItem(kGamePresentationItemId,"Gameplay Presentation...",available);
        menu.addItem(kGameVrDemoItemId,"Create OpenXR Gameplay Lab",projectSession_.isValid());
        menu.addItem(kGameExportItemId,"Export Standalone Game...",available);
        menu.addItem(kGameExportDemoItemId,"Create Deployment Lab",projectSession_.isValid());
        menu.addItem(kGameUiDesignerItemId,"Interface Designer...",available);
        return menu;
    }

    if (topLevelMenuIndex == 4) // Project
    {
        menu.addCommandItem(&commandManager_, kNewProjectCommand);
        menu.addCommandItem(&commandManager_, kOpenProjectBrowserCommand);
        return menu;
    }

    menu.addItem(kHelpAboutItemId, "About Djehuti Engine"); // Help
    return menu;
}

void MainComponent::menuItemSelected(int menuItemID, int topLevelMenuIndex)
{
    if (topLevelMenuIndex == 0) // File
    {
        if (menuItemID == kFileOpenGameItemId) { showOpenGameDialog(); return; }
        if (menuItemID == kFileOpenSceneItemId) { showOpenSceneDialog(); return; }
    }

    if (topLevelMenuIndex == 2) // View
    {
        if (menuItemID == kViewVREditorItemId)
        {
            const bool enabled = !viewport_.IsVREditorEnabled();
            viewport_.SetVREditorEnabled(enabled);
            headerBar_.setStatusText(enabled ? "Connecting VR editor..." : "VR editor disconnected; desktop rendering active.");
            return;
        }
        if (menuItemID == kViewResetLayoutItemId)
        {
            if (dockManager_ != nullptr) dockManager_->resetLayout();
            return;
        }
        const auto index = menuItemID - kViewPanelItemIdBase;
        if (index >= 0 && index < static_cast<int>(std::size(kDockPanelMenuEntries)) && dockManager_ != nullptr) {
            const juce::String id = kDockPanelMenuEntries[static_cast<std::size_t>(index)].id;
            // "input-bindings" isn't part of the default eager-docked
            // layout (nothing should be, per the user's own stated intent
            // -- just not yet applied to every panel) -- register it lazily
            // on first open, same shape as OpenPodEditor().
            if (id == "input-bindings") EnsureInputBindingsPanelOpen();
            else if (id == "lighting") EnsureLightPanelOpen();
            else if (id == "materials") EnsureMaterialsPanelOpen();
            else if (id == "terrain") EnsureTerrainPanelOpen();
            else if (id == "databases") EnsureDatabasePanelOpen();
            else if (id == "steam") EnsureSteamPanelOpen();
            else if (id == "content-layers") EnsureContentLayersPanelOpen();
            else if (id == "profiler") EnsureProfilerPanelOpen();
            else dockManager_->activatePanel(id);
        }
        return;
    }

    if (menuItemID==kGameExportItemId) {
        if (projectSession_.isValid() && activeGame_.id.isNotEmpty()) {
            saveSessionToDisk(false);
            // A shipped game uploads compressed textures: make any that are missing or stale before the package is read.
            juce::StringArray problems;
            if (const int built=ce::assets::BuildGpuTexturesNow(projectSession_,false,problems); built>0)
                juce::Logger::writeToLog("Export: compressed "+juce::String(built)+" texture(s) first.");
            for (const auto& problem : problems) juce::Logger::writeToLog("Export: texture compression: "+problem);
            ce::deployment::ShowExportDialog(projectSession_,activeGame_);
        }
        return;
    }
    if (menuItemID == kGameVrDemoItemId || menuItemID==kGameExportDemoItemId) {
        ce::project::GameDocumentInfo game;
        ce::project::SceneDocumentInfo scene;
        juce::String error;
        const bool deployment=menuItemID==kGameExportDemoItemId;
        const auto installed=deployment ? ce::deployment::InstallExportDemo(projectSession_,game,scene,error)
            : ce::vr::InstallDemo(projectSession_,game,scene,error);
        if (installed) {
            games_.add(game);
            if (LoadGameAndScene(game,scene,error)) headerBar_.setStatusText(game.name+" is ready.");
            else headerBar_.setStatusText(error);
        } else showOperationError("Could Not Create Game Lab",error);
        return;
    }
    if (menuItemID == kGameRunVrItemId) { openGameClient(true); return; }
    if (menuItemID == kGamePresentationItemId) { configureGamePresentation(); return; }
    if (menuItemID == kGameUiDesignerItemId) {
        if (projectSession_.isValid() && activeGame_.id.isNotEmpty()) {
            const auto identity=projectSession_.getProjectId()+"/"+activeGame_.id;
            if (!uiDesigner_ || uiDesignerGame_!=identity) {
                uiDesigner_=ce::gameui::openDesigner(projectSession_,activeGame_);
                uiDesignerGame_=identity;
            } else {
                uiDesigner_->setVisible(true);
                uiDesigner_->toFront(true);
            }
        }
        return;
    }

    if (menuItemID == kHelpAboutItemId)
    {
        juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::InfoIcon, "Djehuti Engine",
                                               juce::String("Djehuti Engine ") + ProjectInfo::versionString + "\n\n"
                                               + juce::String(juce::CharPointer_UTF8("Copyright \xc2\xa9 2026 William W. Westlake, Jr.\n"))
                                               + "Author: William W. Westlake, Jr.\n"
                                               "Publisher: LagDaemon Software\n"
                                               "Contact: wwestlake@lagdaemon.com\n"
                                               "https://lagdaemon.com\n\n"
                                               "Part of Djehuti Suite.");
    }
}

void MainComponent::configureGamePresentation()
{
    if (!projectSession_.isValid() || activeGame_.id.isEmpty()) return;
    using namespace ce::engine::vr;
    const auto gameId=activeGame_.id;
    const auto projectId=projectSession_.getProjectId();
    auto* dialog=new juce::AlertWindow("Gameplay Presentation","Choose the supported presentations and default VR controls.",
        juce::MessageBoxIconType::NoIcon);
    const auto& settings=activeGame_.vr;
    dialog->addComboBox("presentation",{"Desktop","Virtual reality","Desktop and virtual reality"},"Presentation");
    dialog->getComboBoxComponent("presentation")->setSelectedId(static_cast<int>(settings.presentation)+1);
    dialog->addComboBox("stance",{"Standing","Seated"},"Player stance");
    dialog->getComboBoxComponent("stance")->setSelectedId(settings.seated ? 2 : 1);
    dialog->addComboBox("turn",{"Smooth turning","Snap turning"},"Turning");
    dialog->getComboBoxComponent("turn")->setSelectedId(settings.snap ? 2 : 1);
    dialog->addComboBox("moveHand",{"Left stick","Right stick"},"Movement stick");
    dialog->getComboBoxComponent("moveHand")->setSelectedId(settings.moveHand==Hand::right ? 2 : 1);
    dialog->addComboBox("moveStyle",{"Sideways turns","Sideways steps"},"Movement stick sideways");
    dialog->getComboBoxComponent("moveStyle")->setSelectedId(settings.moveTurns ? 1 : 2);
    dialog->addComboBox("pointerHand",{"Left hand","Right hand","Both hands"},"Pointer and select");
    dialog->getComboBoxComponent("pointerHand")->setSelectedId(static_cast<int>(settings.pointerHand)+1);
    dialog->addComboBox("mirror",{"Off","Left eye","Right eye"},"Desktop mirror");
    dialog->getComboBoxComponent("mirror")->setSelectedId(static_cast<int>(settings.mirror)+1);
    dialog->addComboBox("tracking",{"Player only","Replicate to nearby players"},"Tracking visibility");
    dialog->getComboBoxComponent("tracking")->setSelectedId(settings.replicateTracking ? 2 : 1);
    // Stick feel. Each field shows its accepted range; values outside it are clamped when the catalog is read.
    for (const auto& field : ce::vr::kLocomotionFields)
        dialog->addTextEditor(field.name,juce::String(settings.*field.member,2),
            juce::String(field.name)+" ("+juce::String(field.low,2)+" to "+juce::String(field.high,2)+")");
    dialog->addButton("Save",1,juce::KeyPress(juce::KeyPress::returnKey));
    dialog->addButton("Cancel",0,juce::KeyPress(juce::KeyPress::escapeKey));
    juce::Component::SafePointer<MainComponent> self(this);
    dialog->enterModalState(true,juce::ModalCallbackFunction::create([self,dialog,projectId,gameId](int result) {
        if (!self || result!=1 || self->projectSession_.getProjectId()!=projectId || self->activeGame_.id!=gameId) return;
        auto candidate=self->activeGame_;
        const auto choose=[&](const char* id){return dialog->getComboBoxComponent(id)->getSelectedId();};
        candidate.vr.presentation=static_cast<Presentation>(choose("presentation")-1);
        candidate.vr.seated=choose("stance")==2;
        candidate.vr.snap=choose("turn")==2;
        candidate.vr.moveHand=choose("moveHand")==2 ? Hand::right : Hand::left;
        candidate.vr.moveTurns=choose("moveStyle")==1;
        candidate.vr.pointerHand=static_cast<Hands>(choose("pointerHand")-1);
        candidate.vr.mirror=static_cast<Mirror>(choose("mirror")-1);
        candidate.vr.replicateTracking=choose("tracking")==2;
        juce::ValueTree locomotion("GameplayPresentation");
        for (const auto& field : ce::vr::kLocomotionFields) {
            const auto text=dialog->getTextEditorContents(field.name).trim();
            if (text.containsOnly("0123456789.-") && text.containsAnyOf("0123456789"))
                locomotion.setProperty(field.name,text.getFloatValue(),nullptr);
        }
        ce::vr::ReadLocomotion(locomotion,candidate.vr);
        auto games=self->games_;
        for (int i=0;i<games.size();++i) if (games[i].id==gameId) {
            games.set(i,candidate);
            break;
        }
        juce::String error;
        if (ce::project::EngineGameDocumentStore::saveGames(self->projectSession_,games,error) && self->projectSession_.commit(error)) {
            self->activeGame_=std::move(candidate);
            self->games_=std::move(games);
            self->headerBar_.setStatusText("Gameplay presentation saved.");
        } else self->headerBar_.setStatusText(error);
    }),true);
}

void MainComponent::openGameClient(bool vr)
{
    if (!projectSession_.isValid() || activeGame_.id.isEmpty() || activeScene_.id.isEmpty()) {
        headerBar_.setStatusText("Open a game and scene before running a client.");
        return;
    }
    if (!playModeSceneSnapshot_.isValid())
        saveSessionToDisk(false);
    // The game's catalog (presentation and control settings among it) is read again from the project for every run, so a
    // change saved to the project since the editor loaded it (by another tool, the Developer API or a player-settings
    // reset) is what the game runs with, not the copy the editor held from when the project opened.
    {
        juce::Array<ce::project::GameDocumentInfo> games;
        juce::String error;
        if (ce::project::EngineGameDocumentStore::loadGames(projectSession_, games, error)) {
            for (const auto& game : games)
                if (game.id == activeGame_.id) activeGame_ = game;
        } else {
            juce::Logger::writeToLog("Game > Run: could not re-read the game catalog (" + error + "); using the loaded copy.");
        }
    }
    std::erase_if(gameClients_, [](const auto& client) { return !client->isVisible(); });
    const auto sceneState = playModeSceneSnapshot_.isValid()
        ? playModeSceneSnapshot_ : ce::scene::EngineSceneSerializer::serializeScene(world_);
    gameClients_.push_back(std::make_unique<ce::runtime::GameClientWindow>(
        nextClientNumber_++, sceneState, activeGame_, activeScene_, projectSession_, suiteSettings_,true,vr));
    gameClients_.back()->SetGameDataHost(GameDataHost());
    headerBar_.setStatusText("Running " + juce::String(gameClients_.size()) + " game client" + (gameClients_.size() == 1 ? "" : "s"));
}

void MainComponent::componentMovedOrResized(juce::Component& component, bool, bool)
{
    if (&component == &viewport_) syncViewportRenderHost();
}

void MainComponent::componentVisibilityChanged(juce::Component& component)
{
    if (&component == &viewport_) syncViewportRenderHost();
}

void MainComponent::syncViewportRenderHost()
{
    if (viewport_.isShowing()) {
        viewportRenderHost_.setBounds(getLocalArea(&viewport_, viewport_.getLocalBounds()));
        // The viewport component is an input proxy inside the dock panel;
        // its actual OpenGL pixels are rendered by this sibling host. Bring
        // the host forward after docking has laid out its opaque background.
        viewportRenderHost_.toFront(false);
    } else {
        // Parked off-canvas, not hidden -- see viewportRenderHost_'s
        // header comment for why setVisible(false) is off the table here.
        // Same size as its last on-screen placement (irrelevant while
        // parked, but keeps the next on-screen restore's aspect ratio
        // sane for one frame if a resize happens to land while off-canvas).
        const auto size = viewportRenderHost_.getLocalBounds();
        viewportRenderHost_.setBounds(-100000, -100000, size.getWidth(), size.getHeight());
    }
}

void MainComponent::initialiseDockingWorkspace()
{
    dockManager_ = std::make_unique<CreationDock::DockManager>(*this);
    addAndMakeVisible(*dockManager_);
    dockManager_->registerPanel("viewport", "Scene Viewport", std::make_unique<NonOwningPanelHost>(viewport_), CreationDock::DockTargetZone::CenterTab);
    dockManager_->registerPanel("scene-graph", "Scene Graph", std::make_unique<NonOwningPanelHost>(sceneGraphPanel_), CreationDock::DockTargetZone::Left);
    dockManager_->registerPanel("scene-builtins", "Scene Built-ins", std::make_unique<NonOwningPanelHost>(sceneBuiltinsPanel_), CreationDock::DockTargetZone::Left);
    dockManager_->registerPanel("properties", "Properties", std::make_unique<NonOwningPanelHost>(propertiesPanel_), CreationDock::DockTargetZone::Right);
    dockManager_->registerPanel("editor-avatar", "Editor Avatar", std::make_unique<NonOwningPanelHost>(editorAvatarPanel_), CreationDock::DockTargetZone::Right);
    // "pods"/"pod-info" deliberately NOT registered here -- they exist only
    // while a Pod is open, via OpenPodEditor(), one pair per open Pod
    // (Editor UI/Workflow Overhaul plan, Phase 5). "input-bindings"/
    // "lighting"/"materials" are the same lazy shape
    // (EnsureInputBindingsPanelOpen()/EnsureLightPanelOpen()/
    // EnsureMaterialsPanelOpen(), called from the View menu instead of
    // Content Browser) -- unlike Pods they ARE listed in
    // kDockPanelMenuEntries/the View menu (there's exactly one of each,
    // not one per opened asset), they just aren't part of the default
    // eager-docked layout the panels above are. Materials specifically
    // was missed when this lazy pattern was first applied to Input
    // Bindings/Lighting -- a real bug (an editor for a specific Material
    // asset has no reason to be open before any Material is being edited,
    // same reasoning as every other on-demand editor here).
    // "assets" (the old standalone Import screen) is gone -- import/export/
    // browse/place all live in Content Browser now. importPanel_ itself
    // stays alive as backing logic (importer registry, audio catalog) that
    // Content Browser and Reimport call into; it's never mounted as a panel.
    // Docked at the Bottom (not a CenterTab) so it's open by default --
    // this is meant to be glanced at constantly while building a scene,
    // not a screen you navigate to.
    dockManager_->registerPanel("content-browser", "Content Browser", std::make_unique<NonOwningPanelHost>(contentBrowserPanel_), CreationDock::DockTargetZone::Bottom);
    // "server"/"settings" not registered -- see kDockPanelMenuEntries'
    // comment above.
    dockManager_->registerPanel("log", "Log", std::make_unique<NonOwningPanelHost>(logPanel_), CreationDock::DockTargetZone::Bottom);
}

void MainComponent::OpenPodEditor(const juce::String& podName) {
    if (dockManager_ == nullptr || podName.isEmpty()) return;

    const auto editorId = "pod-editor-" + podName;
    const auto infoId = "pod-info-" + podName;

    if (openPodEditors_.find(podName) == openPodEditors_.end()) {
        OpenPodEditorEntry entry;
        entry.editor = std::make_unique<ce::views::PodEditorPanel>(frustHost_, podCatalog_, projectSession_);
        entry.info = std::make_unique<ce::views::PodInfoPanel>(podCatalog_, projectSession_, entry.editor->Graph(),
                                                                entry.editor->Registry());
        // PodEditorPanel no longer owns the Pod's identity/interface UI or
        // the node inspector itself, PodInfoPanel does.
        entry.editor->onOpenPodChanged = [info = entry.info.get()](const juce::String& name) { info->SetOpenPod(name); };
        entry.editor->onSelectedNodeChanged = [info = entry.info.get()](ce::node_system::NodeId id) { info->SetSelectedNode(id); };
        entry.editor->onSaved = [this](const juce::String&) { RequestLivePatch(); };
        entry.info->onGraphValueChanged = [editor = entry.editor.get()] { editor->NoteGraphEdited(); };
        entry.editor->OpenPod(podName);

        auto* editorPanel = dockManager_->registerPanel(editorId, podName, std::make_unique<NonOwningPanelHost>(*entry.editor),
                                                         CreationDock::DockTargetZone::CenterTab);
        editorPanel->onCloseRequested = [this, podName](CreationDock::DockPanel*) { ClosePodEditor(podName); };
        auto* infoPanel = dockManager_->registerPanel(infoId, "Pod: " + podName, std::make_unique<NonOwningPanelHost>(*entry.info),
                                                       CreationDock::DockTargetZone::Right);
        infoPanel->onCloseRequested = [this, podName](CreationDock::DockPanel*) { ClosePodEditor(podName); };

        openPodEditors_[podName] = std::move(entry);
    }
    dockManager_->activatePanel(editorId);
}

void MainComponent::EnsureInputBindingsPanelOpen() {
    if (dockManager_ == nullptr) return;

    if (!dockManager_->isRegistered("input-bindings")) {
        auto* panel = dockManager_->registerPanel("input-bindings", "Input Bindings",
                                                   std::make_unique<NonOwningPanelHost>(inputBindingsPanel_),
                                                   CreationDock::DockTargetZone::Right);
        // Deferred via callAsync -- see ClosePodEditor's comment for why
        // (destroying a DockPanel synchronously from inside its own tab's
        // close handler, still on the call stack, is a confirmed crash).
        panel->onCloseRequested = [this](CreationDock::DockPanel*) {
            juce::MessageManager::callAsync([this] {
                if (dockManager_ != nullptr) dockManager_->unregisterPanel("input-bindings");
            });
        };
    }
    dockManager_->activatePanel("input-bindings");
}

void MainComponent::EnsureDatabasePanelOpen() {
    if (dockManager_ == nullptr) return;

    if (!dockManager_->isRegistered("databases")) {
        databasePanel_ = std::make_unique<ce::views::DatabasePanel>([this] { return GameDataHost(); });
        auto* panel = dockManager_->registerPanel("databases", "Game Databases",
                                                   std::make_unique<NonOwningPanelHost>(*databasePanel_),
                                                   CreationDock::DockTargetZone::Right);
        // Deferred via callAsync -- same reason as EnsureInputBindingsPanelOpen above.
        panel->onCloseRequested = [this](CreationDock::DockPanel*) {
            juce::MessageManager::callAsync([this] {
                if (dockManager_ != nullptr) dockManager_->unregisterPanel("databases");
                databasePanel_.reset();
            });
        };
    } else if (databasePanel_) {
        databasePanel_->Refresh();
    }
    dockManager_->activatePanel("databases");
}

void MainComponent::EnsureSteamPanelOpen() {
    if (dockManager_ == nullptr) return;

    if (!dockManager_->isRegistered("steam")) {
        steamPanel_ = std::make_unique<ce::views::SteamPanel>([this] { return SteamService(); });
        auto* panel = dockManager_->registerPanel("steam", "Steam",
                                                   std::make_unique<NonOwningPanelHost>(*steamPanel_),
                                                   CreationDock::DockTargetZone::Right);
        panel->onCloseRequested = [this](CreationDock::DockPanel*) {
            juce::MessageManager::callAsync([this] {
                if (dockManager_ != nullptr) dockManager_->unregisterPanel("steam");
                steamPanel_.reset();
            });
        };
    } else if (steamPanel_) {
        steamPanel_->Refresh();
    }
    dockManager_->activatePanel("steam");
}

void MainComponent::EnsureProfilerPanelOpen() {
    if (dockManager_ == nullptr) return;
    if (!dockManager_->isRegistered("profiler")) {
        profilerPanel_ = std::make_unique<ce::views::ProfilerPanel>([this] { return DescribeProfile(40); });
        auto* panel = dockManager_->registerPanel("profiler", "Profiler", std::make_unique<NonOwningPanelHost>(*profilerPanel_),
                                                   CreationDock::DockTargetZone::Bottom);
        panel->onCloseRequested = [this](CreationDock::DockPanel*) {
            juce::MessageManager::callAsync([this] {
                if (dockManager_ != nullptr) dockManager_->unregisterPanel("profiler");
                profilerPanel_.reset();
            });
        };
    }
    dockManager_->activatePanel("profiler");
}

juce::var MainComponent::DescribeProfile(int traceLimit, const std::string& function, std::int64_t entity) {
    using ce::developer::Object;
    const auto frame = viewport_.FrameTimes();
    const bool running = runtimeWorldRunner_.IsPlaying();
    return Object({{"frame", Object({{"fps", frame.fps}, {"frameMsAverage", frame.frameMsAverage}, {"frameMsP99", frame.frameMsP99},
                                     {"frameMsMax", frame.frameMsMax}, {"renderCpuMsAverage", frame.cpuMsAverage}})},
                   {"render", viewport_.DescribeRenderProfile()},
                   {"tick", running ? runtimeWorldRunner_.DescribeProfile() : juce::var()},
                   {"running", running},
                   {"trace", runtimeWorldRunner_.DescribeTrace(traceLimit, function, entity)}});
}

void MainComponent::EnsureContentLayersPanelOpen() {
    if (dockManager_ == nullptr) return;
    if (!dockManager_->isRegistered("content-layers")) {
        ce::views::ContentLayersPanel::Access access;
        access.report = [this] { return ContentLayerReport(nullptr); };
        access.preview = [this](const juce::StringArray& order) { return ContentLayerReport(&order); };
        access.save = [this](const juce::StringArray& order) { return SaveContentLoadOrder(order); };
        contentLayersPanel_ = std::make_unique<ce::views::ContentLayersPanel>(std::move(access));
        auto* panel = dockManager_->registerPanel("content-layers", "Content Layers",
                                                   std::make_unique<NonOwningPanelHost>(*contentLayersPanel_),
                                                   CreationDock::DockTargetZone::Right);
        panel->onCloseRequested = [this](CreationDock::DockPanel*) {
            juce::MessageManager::callAsync([this] {
                if (dockManager_ != nullptr) dockManager_->unregisterPanel("content-layers");
                contentLayersPanel_.reset();
            });
        };
    } else if (contentLayersPanel_) {
        contentLayersPanel_->Refresh();
    }
    dockManager_->activatePanel("content-layers");
}

juce::var MainComponent::ContentLayerReport(const juce::StringArray* order) const {
    if (!projectSession_.isValid() || activeGame_.id.isEmpty()) {
        auto empty = juce::var(new juce::DynamicObject());
        empty.getDynamicObject()->setProperty("summary", "No game is open.");
        return empty;
    }
    const auto base = ce::assets::ProjectResources(projectSession_);
    const auto stack = order ? ce::content::Compose(base, ce::content::ProjectLayers(base, activeGame_), *order, {}, "preview")
                             : ce::content::ProjectStack(base, activeGame_);
    auto report = stack.Report();
    report.getDynamicObject()->setProperty("summary", stack.Summary());
    return report;
}

juce::String MainComponent::SaveContentLoadOrder(const juce::StringArray& order) {
    if (!projectSession_.isValid() || activeGame_.id.isEmpty()) return "No game is open.";
    const auto base = ce::assets::ProjectResources(projectSession_);
    const auto stack = ce::content::Compose(base, ce::content::ProjectLayers(base, activeGame_), order, {}, "save");
    if (!stack.ok()) return stack.Error();
    if (!projectSession_.writeEntry(ce::content::ProjectLayerRoot(activeGame_) + ce::content::loadOrderName,
                                    ce::content::EncodeLoadOrder(order)))
        return projectSession_.getLastWriteError();
    juce::Logger::writeToLog("Content layer load order saved: " + stack.Summary());
    return {};
}

std::shared_ptr<ce::steam::EditorSteamService> MainComponent::SteamService() {
    std::lock_guard lock(gameDataMutex_);
    if (!steamService_) {
        ce::steam::EditorSteamService::Environment environment;
        environment.current = [this] {
            std::lock_guard inner(gameDataMutex_);
            return steamGame_;
        };
        environment.workRoot = creation::suite::getCacheDirectory(suiteSettings_).getChildFile("EngineData").getChildFile("Steam");
        environment.secretsDirectory = creation::suite::getCacheDirectory(suiteSettings_).getChildFile("Secrets").getChildFile("Steam");
        steamService_ = std::make_shared<ce::steam::EditorSteamService>(std::move(environment));
    }
    return steamService_;
}

void MainComponent::EnsureLightPanelOpen() {
    if (dockManager_ == nullptr) return;

    if (!dockManager_->isRegistered("lighting")) {
        auto* panel = dockManager_->registerPanel("lighting", "Lighting",
                                                   std::make_unique<NonOwningPanelHost>(lightPanel_),
                                                   CreationDock::DockTargetZone::Right);
        // Deferred via callAsync -- same reason as EnsureInputBindingsPanelOpen above.
        panel->onCloseRequested = [this](CreationDock::DockPanel*) {
            juce::MessageManager::callAsync([this] {
                if (dockManager_ != nullptr) dockManager_->unregisterPanel("lighting");
            });
        };
    }
    dockManager_->activatePanel("lighting");
}

void MainComponent::EnsureMaterialsPanelOpen() {
    if (dockManager_ == nullptr) return;

    if (!dockManager_->isRegistered("materials")) {
        auto* panel = dockManager_->registerPanel("materials", "Materials",
                                                   std::make_unique<NonOwningPanelHost>(materialsPanel_),
                                                   CreationDock::DockTargetZone::CenterTab);
        // Deferred via callAsync -- same reason as EnsureInputBindingsPanelOpen/
        // EnsureLightPanelOpen above.
        panel->onCloseRequested = [this](CreationDock::DockPanel*) {
            juce::MessageManager::callAsync([this] {
                if (dockManager_ != nullptr) dockManager_->unregisterPanel("materials");
            });
        };
    }
    dockManager_->activatePanel("materials");
}

void MainComponent::RunTerrainVerification(const juce::File& output) {
    juce::String projectError;
    ensureProjectSessionActive(projectError);   // these run before the first timer turn
    EnsureTerrainPanelOpen();
    terrainVerification_ = std::make_unique<ce::terrain::TerrainVerification>(ce::terrain::TerrainVerification::Context{
        terrainEditor_, terrainPanel_, viewport_, physicsWorld_, world_, output,
        [](bool ok) {
            if (auto* application = juce::JUCEApplication::getInstance()) {
                application->setApplicationReturnValue(ok ? 0 : 2);
                application->quit();
            }
        }});
}

void MainComponent::RunTerrainDemo(const juce::File& output) {
    juce::String projectError;
    ensureProjectSessionActive(projectError);   // these run before the first timer turn
    EnsureTerrainPanelOpen();
    terrainDemo_ = std::make_unique<ce::terrain::TerrainDemo>(ce::terrain::TerrainDemo::Context{
        terrainEditor_, terrainPanel_, viewport_, physicsWorld_, world_, output,
        [](bool ok) {
            if (auto* application = juce::JUCEApplication::getInstance()) {
                application->setApplicationReturnValue(ok ? 0 : 2);
                application->quit();
            }
        }});
}

void MainComponent::EnsureTerrainPanelOpen() {
    if (dockManager_ == nullptr) return;
    if (!dockManager_->isRegistered("terrain")) {
        auto* panel = dockManager_->registerPanel("terrain", "Terrain", std::make_unique<NonOwningPanelHost>(terrainPanel_),
                                                   CreationDock::DockTargetZone::Right);
        panel->onCloseRequested = [this](CreationDock::DockPanel*) {
            juce::MessageManager::callAsync([this] {
                if (dockManager_ != nullptr) dockManager_->unregisterPanel("terrain");
            });
        };
    }
    dockManager_->activatePanel("terrain");
}

void MainComponent::ClosePodEditor(const juce::String& podName) {
    if (dockManager_ == nullptr) return;
    // Deferred, not synchronous: this is called from DockTab::mouseDown
    // (via onCloseRequested), which is still on the call stack for the
    // very tab being closed -- destroying its DockPanel (and the
    // PodEditorPanel/PodInfoPanel it wraps) while that event handler is
    // still executing is a real, reproduced crash (confirmed via a
    // Windows crash dump: access violation reading freed memory, right at
    // entry to this function, called directly from DockTab::mouseDown
    // still on the stack). juce::MessageManager::callAsync runs the
    // actual teardown on the next message-loop iteration instead, once
    // the click has fully finished being handled -- the standard JUCE
    // fix for "don't destroy a component from inside its own callback."
    juce::MessageManager::callAsync([this, podName] {
        if (dockManager_ == nullptr) return;
        dockManager_->unregisterPanel("pod-editor-" + podName);
        dockManager_->unregisterPanel("pod-info-" + podName);
        // Unlike the old single-instance version, this instance is fully
        // destroyed (not kept around with stale content reset) -- a
        // closed Pod editor has nowhere for stale content to leak into
        // next time, since OpenPodEditor always constructs a fresh pair
        // on next open.
        openPodEditors_.erase(podName);
    });
}

void MainComponent::EnsureObjectDefinitionPanelOpen() {
    if (dockManager_ == nullptr) return;
    if (!dockManager_->isRegistered("object-definition")) {
        auto* panel = dockManager_->registerPanel("object-definition", "Object Definition",
                                                   std::make_unique<NonOwningPanelHost>(*objectDefinitionEditorPanel_),
                                                   CreationDock::DockTargetZone::Right);
        panel->onCloseRequested = [this](CreationDock::DockPanel*) { CloseObjectDefinitionPanel(); };
    }
    dockManager_->activatePanel("object-definition");
}

void MainComponent::CloseObjectDefinitionPanel() {
    if (dockManager_ == nullptr) return;
    dockManager_->unregisterPanel("object-definition");
}

bool MainComponent::beginAutomaticPlayerPossession(bool placeAtSpawn, juce::String& error)
{
    if (activeGame_.playerSlots.isEmpty()) { error = "The active Game has no Player Slot."; return false; }
    const auto& slot = activeGame_.playerSlots.getFirst();
    ce::runtime::PossessionRequest request;
    request.controllerId = "editor-local";
    request.inputContext = "editor-play";
    request.authority = "local";
    {
        std::lock_guard<std::mutex> lock(world_.RegistryMutex());
        auto& registry = world_.Registry();
        const auto spawns = registry.view<ce::scene::PossessionSpawn, ce::engine::Transform>();
        entt::entity spawn = entt::null;
        for (const auto entity : spawns)
            if (spawns.get<ce::scene::PossessionSpawn>(entity).playerSlotId == slot.id) { spawn = entity; break; }
        if (spawn == entt::null) { error = "The Scene has no Possession Spawn for " + slot.displayName + "."; return false; }

        const auto& spawnConfig = spawns.get<ce::scene::PossessionSpawn>(spawn);
        if (spawnConfig.characterAssetId.isEmpty()) {
            error = "Player Start has no Character Asset selected for " + slot.displayName + ".";
            return false;
        }

        entt::entity character = ce::character::FindSpawnedCharacter(registry, slot.id);
        if (character == entt::null)
        {
            ce::character::SpawnRequest spawnRequest;
            spawnRequest.characterAssetId = spawnConfig.characterAssetId;
            spawnRequest.slotId = slot.id;
            spawnRequest.displayName = slot.displayName;
            spawnRequest.marker = spawns.get<ce::engine::Transform>(spawn);
            spawnRequest.areaWidth = spawnConfig.areaWidth;
            spawnRequest.areaDepth = spawnConfig.areaDepth;
            character = ce::character::SpawnCharacter(world_, viewport_.Catalog(), spawnRequest, error);
            if (character == entt::null) return false;
        }
        else if (placeAtSpawn)
            registry.get<ce::engine::Transform>(character).position = spawns.get<ce::engine::Transform>(spawn).position;

        const auto& instance = registry.get<ce::scene::CharacterInstanceRef>(character);
        request.subjectEntityId = static_cast<std::int64_t>(entt::to_integral(character));
        request.subjectInstanceId = instance.instanceId;
        request.capsuleRadiusMeters = static_cast<float>(instance.state.getWithDefault("capsuleRadiusMeters", 0.3));
        request.capsuleHalfHeightMeters = static_cast<float>(instance.state.getWithDefault("capsuleHalfHeightMeters", 0.9));
    }
    if (!possessionService_.possessCharacter(request, error)) return false;
    // Starting in follow mode makes a newly spawned character observable.
    // First-person remains an explicit camera-mode choice, never an
    // inherited surprise from an earlier editor play session.
    cameraDirector_.setMode(ce::runtime::CameraMode::follow);
    cameraDirector_.attach(request.subjectEntityId);
    viewport_.EnterPossessedMode();
    return true;
}

void MainComponent::releaseEditorPossession()
{
    possessionService_.release();
    cameraDirector_.detach();
    viewport_.ClearDirectedCameraPose();
    viewport_.ExitPossessedMode();
}

std::shared_ptr<ce::gamedata::GameDataHost> MainComponent::GameDataHost() const
{
    std::lock_guard lock(gameDataMutex_);
    return gameData_;
}

std::shared_ptr<ce::developer::ProjectFiles> MainComponent::ProjectFiles() const
{
    std::lock_guard lock(gameDataMutex_);
    return projectFiles_;
}

void MainComponent::RefreshGameData()
{
    std::shared_ptr<ce::gamedata::GameDataHost> previous;
    {
        std::lock_guard lock(gameDataMutex_);
        previous = std::move(gameData_);
        projectFiles_ = (projectSession_.isValid() && activeGame_.id.isNotEmpty())
            ? ce::runtime::MakeProjectCodeFiles(projectSession_, activeGame_.codeRoot()) : nullptr;
        // A code file written or removed while the game runs is patched into it (docs/LIVE_PATCHING.md).
        if (projectFiles_) {
            const auto safe = juce::Component::SafePointer<MainComponent>(this);
            const auto patchLater = [safe] {
                juce::MessageManager::callAsync([safe] { if (safe != nullptr) safe->RequestLivePatch(); });
            };
            projectFiles_->write = [write = projectFiles_->write, patchLater](const std::string& path, const std::string& text, std::string& error) {
                const bool written = write(path, text, error);
                if (written) patchLater();
                return written;
            };
            projectFiles_->remove = [remove = projectFiles_->remove, patchLater](const std::string& path) {
                const bool removed = remove(path);
                if (removed) patchLater();
                return removed;
            };
        }
    }
    if (previous) previous->Close();   // flushes unsaved edits to the project first
    {
        std::lock_guard lock(gameDataMutex_);
        steamGame_ = {projectSession_, activeGame_};
    }
    if (steamPanel_) steamPanel_->Refresh();
    if (contentLayersPanel_) contentLayersPanel_->Refresh();
    if (!projectSession_.isValid() || activeGame_.id.isEmpty()) {
        if (databasePanel_) databasePanel_->Refresh();
        return;
    }
    const auto root = creation::suite::getCacheDirectory(suiteSettings_).getChildFile("EngineData")
                          .getChildFile(projectSession_.getProjectId()).getChildFile(activeGame_.id);
    juce::String error;
    auto opened = ce::runtime::OpenGameData(std::make_shared<ce::runtime::ProjectGameDataVfs>(projectSession_),
                                            projectSession_.getProjectId(), activeGame_, root.getFullPathName(), "sqlite", true, error);
    if (!opened) {
        juce::Logger::writeToLog("Game data: " + error);
        return;
    }
    {
        std::lock_guard lock(gameDataMutex_);
        gameData_ = std::move(opened.host);
    }
    if (databasePanel_) databasePanel_->Refresh();
}

bool MainComponent::StartDeveloperApi()
{
    using namespace ce::developer;
    try {
        auto settings = ReadSettings();
        if (!settings.enabled) return false;
        const bool fixtureOnly = settings.allowFixture &&
            juce::SystemStats::getEnvironmentVariable("DJEHUTI_DEV_FIXTURE_ONLY", {}) == "1";
        settings.allowAuthored = !fixtureOnly;
        auto mount = MakeTestMount(settings);
        const auto fixtureClientPort = fixtureOnly
            ? juce::SystemStats::getEnvironmentVariable("DJEHUTI_DEV_RUNTIME_CLIENT_PORT", {}).getIntValue() : 0;
        if (fixtureClientPort > 0 && fixtureClientPort <= 65535) {
            auto clientSettings = settings;
            clientSettings.port = fixtureClientPort;
            developerFixtureClient_ = std::make_unique<ce::runtime::GameClientWindow>(
                1, juce::ValueTree{}, ce::project::GameDocumentInfo{}, ce::project::SceneDocumentInfo{},
                creation::assets::ProjectSession{}, suiteSettings_, false);
            developerFixtureClientApi_ = std::make_unique<DeveloperApi>(std::move(clientSettings), "editor",
                JUCE_APPLICATION_VERSION_STRING, developerFixtureClient_->Commands());
            const auto port = developerFixtureClientApi_->Start();
            juce::Logger::writeToLog("Runtime fixture client API http://127.0.0.1:" + juce::String(port));
        }
        developerApi_ = std::make_unique<DeveloperApi>(std::move(settings), "editor",
            JUCE_APPLICATION_VERSION_STRING, runtimeCommands_, std::move(mount));
        developerApi_->SetGameData([this] { return GameDataHost(); });
        developerApi_->SetProjectFiles([this] { return ProjectFiles(); });
        developerApi_->SetSceneAuthoring([this](ce::developer::SceneAction action, const ce::developer::Value& arguments) {
            return ExecuteSceneCommand(action, arguments);
        });
        developerApi_->SetSteam([this]() -> std::shared_ptr<ce::steam::Service> {
            {
                std::lock_guard lock(gameDataMutex_);
                if (!steamGame_.valid()) return nullptr;
            }
            return SteamService();
        });
        const auto port = developerApi_->Start();
        const auto url = "http://127.0.0.1:" + juce::String(port);
        if (!fixtureOnly) {
            developerDiscoveryId_ = juce::Uuid().toString();
            creation::services::SuiteVfsServiceClient registry;
            if (registry.discover())
                registry.registerApp(Object({{"app", "engine-developer"}, {"kind", "suite"}, {"apiVersion", "1.0.0"},
                    {"processMode", "editor"}, {"baseUrl", url}, {"instance", developerDiscoveryId_},
                    {"pid", (juce::int64) creation::services::SuiteProcessRegistry::CurrentProcessId()}}));
        }
        juce::Logger::writeToLog("Developer API " + url);
        return fixtureOnly;
    } catch (const Failure& failure) {
        developerFixtureClientApi_.reset();
        developerFixtureClient_.reset();
        developerApi_.reset();
        juce::Logger::writeToLog(failure.message);
    } catch (...) {
        developerFixtureClientApi_.reset();
        developerFixtureClient_.reset();
        developerApi_.reset();
        juce::Logger::writeToLog("Developer API could not start.");
    }
    return false;
}

ce::developer::Phase MainComponent::RuntimePhase() const
{
    using ce::developer::Phase;
    return isPlaying_ ? Phase::running : playModeSceneSnapshot_.isValid() ? Phase::paused : Phase::stopped;
}

ce::developer::RuntimeOperations MainComponent::RuntimeOperations()
{
    using namespace ce::developer;
    return {
        [this] { return RuntimePhase(); },
        [this] { return world_.CurrentTick(); },
        [this](Source source) {
            fixtureRuntime_ = source == Source::fixture;
            SetPlaying(true);
            if (!isPlaying_) fixtureRuntime_ = false;
            return isPlaying_;
        },
        [this] { SetPlaying(false); },
        [this] { SetPlaying(true); return isPlaying_; },
        [this] { return StopRuntime(); },
        [this] { RunRuntimeFrame(); },
        [this] {
            auto diagnostics = ce::runtime::RuntimeDiagnostics(runtimeWorldRunner_, world_, fixtureRuntime_);
            Put(diagnostics, "playing", isPlaying_);
            Put(diagnostics, "editorStatus", playbackStatus_);
            {
                const auto frame = viewport_.FrameTimes();
                const auto memory = ce::ReadProcessMemory();
                Put(diagnostics, "performance", Object({{"fps", frame.fps}, {"frameMsAverage", frame.frameMsAverage},
                    {"frameMsP99", frame.frameMsP99}, {"frameMsMax", frame.frameMsMax}, {"renderCpuMsAverage", frame.cpuMsAverage},
                    {"workingSetMB", static_cast<double>(memory.workingSetBytes) / 1048576.0},
                    {"privateMB", static_cast<double>(memory.privateBytes) / 1048576.0}}));
            }
            return diagnostics;
        },
        [this] { return gameClients_.empty() ? Object() : gameClients_.back()->Content().InspectUiRaw(); },
        [this](const auto& command) { return !gameClients_.empty() && gameClients_.back()->Commands().InjectUi(command); },
        [this] { return gameClients_.empty() ? Object() : gameClients_.back()->Content().InspectVrRaw(); },
        [this](const auto& command) { return !gameClients_.empty() && gameClients_.back()->Commands().InjectVr(command); },
        [this](const ce::developer::Value& arguments) {
            if (!projectSession_.isValid() || activeGame_.id.isEmpty() || activeScene_.id.isEmpty())
                Reject("not_ready", "Open a game and scene before running a client.", 409);
            openGameClient(static_cast<bool>(Get(arguments, "vr")));
            return Object({{"clients", static_cast<int>(gameClients_.size())}, {"game", activeGame_.name}, {"scene", activeScene_.name}});
        },
        [this] {
            for (auto& client : gameClients_) client->closeButtonPressed();
            gameClients_.clear();
            headerBar_.setStatusText("Game clients closed");
            return true;
        },
        [this](const ce::developer::Value& arguments) {
            if (gameClients_.empty()) Reject("no_client", "No game client is running.", 409);
            return gameClients_.back()->Content().InspectClient(arguments);
        },
        [this](const ce::developer::Value& command) {
            if (gameClients_.empty()) Reject("no_client", "No game client is running.", 409);
            return gameClients_.back()->Content().InjectDesktop(command);
        },
        [this] {
            if (gameClients_.empty()) Reject("no_client", "No game client is running.", 409);
            return gameClients_.back()->Content().Capture();
        },
        [this](const ce::developer::Value& arguments) {
            if (gameClients_.empty()) Reject("no_client", "No game client is running.", 409);
            return gameClients_.back()->Content().CaptureAudio(static_cast<double>(Get(arguments, "seconds")));
        },
        [this] { return PatchRunningGame(); }
    };
}

ce::developer::Value MainComponent::PatchRunningGame()
{
    using namespace ce::developer;
    livePatchQueued_ = false;
    auto result = Object({{"editor", runtimeWorldRunner_.IsPlaying() ? runtimeWorldRunner_.Patch().Describe() : juce::var()}});
    juce::Array<juce::var> clients;
    for (auto& client : gameClients_)
        if (client->isVisible()) clients.add(client->Content().Patch());
    Put(result, "clients", clients);
    return result;
}

void MainComponent::RequestLivePatch()
{
    if (livePatchQueued_) return;
    livePatchQueued_ = true;
    juce::MessageManager::callAsync([safe = juce::Component::SafePointer<MainComponent>(this)] {
        if (safe != nullptr && safe->livePatchQueued_) (void)safe->PatchRunningGame();
    });
}

void MainComponent::ScheduleSceneCheckpoint(int delayMs)
{
    const auto due = juce::Time::getMillisecondCounterHiRes() + delayMs;
    if (sceneCheckpointDueMs_ <= 0.0 || due < sceneCheckpointDueMs_ || delayMs > 0) sceneCheckpointDueMs_ = due;
}

void MainComponent::CheckpointScene(const juce::String& label)
{
    sceneCheckpointDueMs_ = 0.0;
    if (RuntimePhase() != ce::developer::Phase::stopped || isPlaying_ || !projectSession_.isValid() || activeScene_.id.isEmpty()) return;
    (void)sceneHistory_.Checkpoint(label);
}

bool MainComponent::UndoSceneEdit()
{
    if (RuntimePhase() != ce::developer::Phase::stopped || isPlaying_) return false;
    CheckpointScene("Edit");   // an edit not yet recorded becomes its own step first
    entt::entity touched = entt::null;
    if (!sceneHistory_.Undo(touched)) return false;
    interactions_.noteRestored(touched);
    if (projectSession_.isValid()) viewport_.ResolveProjectAssets(projectSession_, suiteSettings_);
    sceneGraphPanel_.Refresh();
    propertiesPanel_.Refresh();
    viewport_.RefreshDesktopGizmo();
    viewport_.MarkFrameSnapshotDirty();
    headerBar_.setStatusText("Undo" + (sceneHistory_.RedoLabel().isEmpty() ? juce::String() : ": " + sceneHistory_.RedoLabel()));
    return true;
}

bool MainComponent::RedoSceneEdit()
{
    if (RuntimePhase() != ce::developer::Phase::stopped || isPlaying_) return false;
    CheckpointScene("Edit");   // a new edit since the undo ends the redo history
    entt::entity touched = entt::null;
    if (!sceneHistory_.Redo(touched)) return false;
    interactions_.noteRestored(touched);
    if (projectSession_.isValid()) viewport_.ResolveProjectAssets(projectSession_, suiteSettings_);
    sceneGraphPanel_.Refresh();
    propertiesPanel_.Refresh();
    viewport_.RefreshDesktopGizmo();
    viewport_.MarkFrameSnapshotDirty();
    headerBar_.setStatusText("Redo" + (sceneHistory_.UndoLabel().isEmpty() ? juce::String() : ": " + sceneHistory_.UndoLabel()));
    return true;
}

ce::interaction::GraphUndoTarget* MainComponent::FocusedGraphPanel() const
{
    for (auto* component = juce::Component::getCurrentlyFocusedComponent(); component != nullptr; component = component->getParentComponent())
        if (auto* target = dynamic_cast<ce::interaction::GraphUndoTarget*>(component)) return target;
    return nullptr;
}

ce::interaction::GraphUndoTarget* MainComponent::GraphPanel(const juce::String& panel, const juce::String& pod)
{
    if (panel == "material") return &materialsPanel_;
    if (pod.isNotEmpty()) {
        const auto found = openPodEditors_.find(pod);
        return found != openPodEditors_.end() ? found->second.editor.get() : nullptr;
    }
    return openPodEditors_.empty() ? nullptr : openPodEditors_.rbegin()->second.editor.get();
}

void MainComponent::SetPlaybackStatus(const juce::String& text)
{
    playbackStatus_ = text;
    headerBar_.setStatusText(text);
}

bool MainComponent::StopRuntime()
{
    SetPlaying(false);
    runtimeWorldRunner_.Stop();
    if (playModeSceneSnapshot_.isValid()) {
        if (!ce::project::EngineGameDocumentStore::restoreSceneState(world_, activeScene_, playModeSceneSnapshot_)) {
            SetPlaybackStatus("Could not restore the authored scene after Play.");
            return false;
        }
        playModeSceneSnapshot_ = {};
        if (projectSession_.isValid()) viewport_.ResolveProjectAssets(projectSession_, suiteSettings_);
    }
    fixtureRuntime_ = false;
    interactions_.select(entt::null);
    frustHost_.prepareLevel(static_cast<std::int64_t>(world_.CurrentTick()));
    sceneGraphPanel_.Refresh();
    propertiesPanel_.Refresh();
    // The authored scene is back as it was before Play: the history continues from it.
    sceneHistory_.Rebase();
    SetPlaybackStatus("Stopped");
    return true;
}

bool MainComponent::ScriptsReadyForPlay() {
    if (scriptsPreparedForPlay_) { scriptsPreparedForPlay_ = false; return true; }
    const auto cache = juce::SystemStats::getEnvironmentVariable("FRUST_JIT_CACHE", "1").toLowerCase();
    if (fixtureRuntime_ || !projectSession_.isValid() || activeGame_.id.isEmpty() || cache.startsWithChar('0') || cache.startsWithChar('f')
        || juce::SystemStats::getEnvironmentVariable("FRUST_JIT_CACHE_DIR", {}).isEmpty())
        return true;
    if (scriptPrep_ != nullptr) return false;   // already compiling
    scriptPrepReport_ = std::make_unique<juce::TemporaryFile>(".txt");
    scriptPrep_ = std::make_unique<juce::ChildProcess>();
    const auto exe = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getFullPathName();
    if (!scriptPrep_->start({exe, "--prepare-game-scripts", projectSession_.getProjectId(), activeGame_.id,
                             scriptPrepReport_->getFile().getFullPathName()}, 0)) {
        scriptPrep_.reset();
        scriptPrepReport_.reset();
        return true;   // could not start the helper: compile in this process as before
    }
    juce::Logger::writeToLog("[startup] Compiling the game's scripts in a separate process before Play.");
    SetPlaybackStatus("Compiling the game's scripts (separate process); Play starts when they are ready...");
    return false;
}

void MainComponent::PollScriptPreparation() {
    if (scriptPrep_ == nullptr || scriptPrep_->isRunning()) return;
    const auto exitCode = scriptPrep_->getExitCode();
    const auto report = scriptPrepReport_ != nullptr ? scriptPrepReport_->getFile().loadFileAsString() : juce::String();
    scriptPrep_.reset();
    scriptPrepReport_.reset();
    if (exitCode != 0) {
        SetPlaybackStatus("Cannot start Play: " + (report.isEmpty() ? juce::String("the game script compiler failed.") : report));
        return;
    }
    scriptsPreparedForPlay_ = true;
    SetPlaying(true);
    scriptsPreparedForPlay_ = false;
}

void MainComponent::SetPlaying(bool playing) {
    if (isPlaying_ == playing) {
        return;
    }

    if (playing) {
        const bool newSession = !playModeSceneSnapshot_.isValid();
        if (newSession && !ScriptsReadyForPlay()) return;
        // Edits made just before Play are recorded before the world becomes the running game.
        if (newSession && projectSession_.isValid() && activeScene_.id.isNotEmpty()) (void)sceneHistory_.Checkpoint("Edit");
        juce::String error;
        bool ready = false;
        if (newSession) {
            playModeSceneSnapshot_ = ce::scene::EngineSceneSerializer::serializeScene(world_);
            if (!playModeSceneSnapshot_.isValid()) {
                SetPlaybackStatus("Could not save the scene before Play.");
                return;
            }

            auto scene = activeScene_;
            auto source = fixtureRuntime_ ? ce::runtime::DeveloperFixture() : ce::runtime::FromProject(projectSession_, activeGame_);
            if (fixtureRuntime_) scene = source.game.scenes.isEmpty() ? ce::project::SceneDocumentInfo{} : source.game.scenes.getFirst();
            for (const auto& combo : inputActionSystem_.Bindings().combos) {
                const auto name = combo.name.toStdString();
                if (std::find(source.comboNames.begin(), source.comboNames.end(), name) == source.comboNames.end())
                    source.comboNames.push_back(name);
            }

            ready = runtimeWorldRunner_.Start(std::move(source), std::move(scene),
                fixtureRuntime_ ? juce::ValueTree{} : playModeSceneSnapshot_,
                [this](juce::String& failure) {
                    if (fixtureRuntime_) return true;
                    if (projectSession_.isValid()) viewport_.ResolveProjectAssets(projectSession_, suiteSettings_);
                    return beginAutomaticPlayerPossession(true, failure);
                });
            if (!ready) {
                error = runtimeWorldRunner_.LastError();
                StopRuntime();
            }
        } else {
            ready = fixtureRuntime_ || beginAutomaticPlayerPossession(false, error);
        }
        if (!ready) {
            SetPlaybackStatus("Cannot start Play: " + error);
            if (showPlayErrors_) ce::diagnostics::Alert(juce::MessageBoxIconType::WarningIcon,
                "Cannot Start Play", "Play cannot start.\n\n" + error + "\n\nFix the scene setup, then press Play again.");
            return;
        }
        isPlaying_ = true;
        viewport_.SetPlaying(true);
    } else {
        isPlaying_ = false;
        // Pause intentionally returns control to the editor camera while
        // retaining the live scene. Stop subsequently restores its snapshot.
        releaseEditorPossession();
        viewport_.SetPlaying(false);
    }
    headerBar_.setPlaybackVisualState(isPlaying_, false);
    SetPlaybackStatus(isPlaying_ ? "Playing" : "Paused - editor camera restored");
}

void MainComponent::timerCallback() {
    PollScriptPreparation();
    if (startupProjectRetryPending_ && !projectSession_.isValid()) {
        const double nowSeconds = juce::Time::getMillisecondCounterHiRes() / 1000.0;
        if (nowSeconds >= nextStartupProjectRetrySeconds_) {
            juce::String projectError;
            if (startupProjectRetryAttempts_ > 0)
                ReportStartupProgress("Opening Suite project... attempt " + juce::String(startupProjectRetryAttempts_ + 1), 0.82f);
            if (ensureProjectSessionActive(projectError)) {
                startupProjectRetryPending_ = false;
                saveAppSettings();
                ReportStartupProgress("Preparing first viewport frame...", 0.94f);
            } else if (++startupProjectRetryAttempts_ >= 6) {
                headerBar_.setStatusText("Project setup: " + projectError);
                startupProjectRetryPending_ = false;
                FinishStartupProgress("Project setup needs attention.");
                ce::diagnostics::Alert(
                    juce::MessageBoxIconType::WarningIcon,
                    "Project Setup Failed",
                    "Djehuti Engine could not open a suite project after the VFS service became available.\n\n" + projectError);
            } else {
                nextStartupProjectRetrySeconds_ = nowSeconds + 0.75;
            }
        }
    }

    // Catch-all for viewportRenderHost_ sync (see its own comment):
    // viewport_'s bounds/visible flag can already be in their final state
    // before the top-level window itself actually becomes visible, so
    // neither the ComponentListener callbacks nor MainComponent::resized()
    // are guaranteed to fire again at the moment isShowing() actually
    // flips true. Cheap at 30 Hz -- just an isShowing() check plus,
    // ordinarily, a no-op setBounds once already in sync.
    syncViewportRenderHost();

    // Editor UI/Workflow Overhaul plan, Phase 3: Properties is now driven
    // directly by whatever ViewportComponent::desktopPick selects (via
    // EditorInteraction), independent of Hierarchy (removed) ever existing.
    if (const auto selection = interactions_.takeSelectionChange())
    {
        propertiesPanel_.SetSelectedEntity(*selection);
        sceneGraphPanel_.SetSelectedEntity(*selection);
        viewport_.RefreshDesktopGizmo();
        viewport_.MarkFrameSnapshotDirty();
    }
    if (interactions_.takeTransformChange()) {
        propertiesPanel_.Refresh();
        viewport_.RefreshDesktopGizmo();
        viewport_.MarkFrameSnapshotDirty();
    }
    // Scene undo checkpoints (docs/EDITOR_UNDO.md): a gizmo drag that ended (mouse or VR controller), a release or focus change
    // somewhere in the editor (EditInputWatcher), and once a second while a text field is being typed into.
    if (interactions_.takeEditFinished()) ScheduleSceneCheckpoint(0);
    {
        const auto now = juce::Time::getMillisecondCounterHiRes();
        if (sceneCheckpointDueMs_ > 0.0 && now >= sceneCheckpointDueMs_ && !juce::ModifierKeys::currentModifiers.isAnyMouseButtonDown())
            CheckpointScene("Edit");
        if (now - lastTypingCheckpointMs_ >= 1000.0) {
            lastTypingCheckpointMs_ = now;
            if (dynamic_cast<juce::TextEditor*>(juce::Component::getCurrentlyFocusedComponent()) != nullptr) {
                if (auto* graph = FocusedGraphPanel()) (void)graph;   // graph panels record their own edits
                else CheckpointScene("Edit");
            }
        }
    }
    if (developerFixtureClientApi_)
        developerFixtureClientApi_->PumpOwner();
    if (developerApi_) {
        const juce::ScopedValueSetter<bool> suppressDialogs(showPlayErrors_, false);
        developerApi_->PumpOwner();
    }
    if (isPlaying_) {
        RunRuntimeFrame();
    }
    // Engine Loop Decoupling plan, Phase 2: publish a fresh FrameSnapshot
    // every tick, unconditionally -- not just while isPlaying_. The
    // viewport renders continuously either way (orbiting the camera while
    // stopped, previewing an inspector edit), so it needs a snapshot
    // refreshed on the same cadence regardless of Play state. This is the
    // one place per tick that resolves MeshAssetReferences and advances
    // every Animator now (moved out of ViewportComponent::renderOpenGL()
    // -- see its own comment).
    viewport_.PublishFrameSnapshot();

    if (!startupReadyReported_) {
        if (projectSession_.isValid())
            FinishStartupProgress(activeScene_.id.isNotEmpty() ? "Djehuti Engine is ready." : "Djehuti Engine is ready; no Scene is open.");
        else if (!startupProjectRetryPending_)
            FinishStartupProgress("Djehuti Engine is ready for project setup.");
    }
}

void MainComponent::RunRuntimeFrame()
{
    if (!fixtureRuntime_)
        inputActionSystem_.PollOncePerFrame(juce::TopLevelWindow::getActiveTopLevelWindow() == getTopLevelComponent());
    runtimeWorldRunner_.Tick({
        [this](float dt) { UpdatePossessedCharacter(dt); },
        [this] { releaseEditorPossession(); },
        [this] {
            if (projectSession_.isValid()) viewport_.ResolveProjectAssets(projectSession_, suiteSettings_);
            if (!fixtureRuntime_ && isPlaying_) {
                juce::String ignored;
                beginAutomaticPlayerPossession(true, ignored);
            }
            interactions_.select(entt::null);
            sceneGraphPanel_.Refresh();
            propertiesPanel_.Refresh();
            SetPlaybackStatus("Runtime scene: " + runtimeWorldRunner_.Scene().name);
        }
    });
}

void MainComponent::UpdatePossessedCharacter(float physicsElapsedSeconds)
{
    if (!possessionService_.isPossessing())
        return;

    ce::character::RefreshCharacterBodies(world_, viewport_.Catalog(), [](const juce::String& problem) {
        juce::Logger::writeToLog(problem);
    });

    if (inputActionSystem_.WasActionPressed("CameraMode"))
        cameraDirector_.cycleMode();

    const auto cameraForward = viewport_.CameraForward();
    const float forwardYawRadians = std::atan2(cameraForward.x, -cameraForward.z);
    possessionService_.tick(forwardYawRadians, physicsElapsedSeconds);

    juce::Vector3D<float> feetPosition;
    {
        std::lock_guard<std::mutex> registryLock(world_.RegistryMutex());
        const auto entityHandle = static_cast<entt::entity>(possessionService_.subjectEntityId());
        if (world_.Registry().valid(entityHandle)) {
            const auto& transform = world_.Registry().get<ce::engine::Transform>(entityHandle);
            feetPosition = { transform.position.x, transform.position.y, transform.position.z };
        }
    }
    viewport_.SetPossessedFeetPosition(feetPosition);
    juce::Vector3D<float> cameraPosition, cameraTarget;
    if (cameraDirector_.update(world_, physicsWorld_, cameraForward, cameraPosition, cameraTarget))
        viewport_.SetDirectedCameraPose(cameraPosition, cameraTarget);
}

void MainComponent::createNewProject()
{
    if (playModeSceneSnapshot_.isValid() && !StopRuntime()) return;
    auto* prompt = new juce::AlertWindow("Create New Engine Project",
                                         "Enter a name for your new Djehuti Engine project container:",
                                         juce::MessageBoxIconType::QuestionIcon);
    prompt->addTextEditor("projectName", "");
    prompt->addButton("Create Project", 1);
    prompt->addButton("Cancel", 0);

    auto options = juce::Component::SafePointer<MainComponent>(this);
    prompt->enterModalState(true, juce::ModalCallbackFunction::create([options, prompt](int result) mutable
    {
        std::unique_ptr<juce::AlertWindow> dialog(prompt);
        if (result != 1 || options == nullptr)
            return;

        auto name = dialog->getTextEditorContents("projectName").trim();
        if (name.isEmpty())
        {
            juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::WarningIcon, "Project Error", "Project name cannot be empty.");
            return;
        }

        juce::String err;
        if (! creation::assets::ProjectWorkspaceService::createProject(options->suiteSettings_, creation::assets::SuiteAppDomain::engine, name, "1.0.0", "1.0.0", options->projectSession_, err))
        {
            ce::diagnostics::Alert(juce::MessageBoxIconType::WarningIcon, "Project Error", err);
            return;
        }

        options->headerBar_.setProjectLabel("Project: " + options->projectSession_.getManifest().projectName);
        options->loadPodsForActiveProject();
        juce::String activateError;
        if (!options->openActiveGame(activateError))
            options->headerBar_.setStatusText("Created project, but could not open its game: " + activateError);
        options->saveAppSettings();
        options->headerBar_.setStatusText("Created project: " + options->projectSession_.getManifest().projectName);
    }), true);
}

void MainComponent::openProject(const juce::String& projectId)
{
    if (playModeSceneSnapshot_.isValid() && !StopRuntime()) return;
    WaitForSaveIdle();
    juce::String err;
    if (! creation::assets::ProjectWorkspaceService::openProject(suiteSettings_, projectId, projectSession_, err))
    {
        juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::WarningIcon, "Project Error", err);
        return;
    }

    headerBar_.setProjectLabel("Project: " + projectSession_.getManifest().projectName);
    loadPodsForActiveProject();
    if (!openActiveGame(err)) {
        headerBar_.setStatusText("Project opened, but its game could not load: " + err);
        return;
    }
    saveAppSettings();
}

void MainComponent::saveSessionToDisk(bool userInitiated, bool inBackground)
{
    if (playModeSceneSnapshot_.isValid()) {
        if (userInitiated) headerBar_.setStatusText("Stop the runtime before saving the authored scene.");
        return;
    }
    if (! projectSession_.isValid())
    {
        if (userInitiated)
            headerBar_.setStatusText("No active project session to save.");
        return;
    }

    if (activeGame_.id.isEmpty() || activeScene_.id.isEmpty()) {
        if (userInitiated) headerBar_.setStatusText("No active game scene to save.");
        return;
    }
    if (inBackground) {
        SaveActiveSceneInBackground(userInitiated);
        return;
    }
    juce::String error;
    if (!SaveActiveScene(error)) {
        headerBar_.setStatusText(error);
        return;
    }
    if (userInitiated)
        headerBar_.setStatusText("Saved " + activeGame_.name + " / " + activeScene_.name);
}

void MainComponent::SaveActiveSceneInBackground(bool userInitiated)
{
    if (playModeSceneSnapshot_.isValid() || !projectSession_.isValid() || activeGame_.id.isEmpty() || activeScene_.id.isEmpty()) return;
    {
        std::lock_guard<std::mutex> lock(backgroundSave_.mutex);
        if (backgroundSave_.running) {
            backgroundSave_.again = true;   // one more save, from the world as it is when this one has finished
            backgroundSave_.againUser = backgroundSave_.againUser || userInitiated;
            return;
        }
    }
    // Message thread, short: an independent copy of the world as it is now.
    const auto game = activeGame_;
    const auto scene = activeScene_;
    auto document = ce::project::EngineGameDocumentStore::captureSceneDocument(game, scene, world_);
    backgroundSave_.before = projectSession_.getManifest();
    backgroundSave_.session = projectSession_;
    backgroundSave_.gameName = game.name;
    backgroundSave_.sceneName = scene.name;
    backgroundSave_.userInitiated = userInitiated;
    {
        std::lock_guard<std::mutex> lock(backgroundSave_.mutex);
        backgroundSave_.running = true;
        backgroundSave_.finished = false;
    }
    if (userInitiated) headerBar_.setStatusText("Saving " + game.name + " / " + scene.name + "...");
    juce::Component::SafePointer<MainComponent> self(this);
    backgroundSave_.worker = std::thread([this, self, game, scene, document = std::move(document)]() mutable {
        juce::String error;
        bool ok = ce::project::EngineGameDocumentStore::persistSceneDocument(backgroundSave_.session, game, scene, document, error);
        if (ok && !backgroundSave_.session.commit(error)) { error = "Project save failed: " + error; ok = false; }
        else if (!ok) error = "Scene save failed: " + error;
        {
            std::lock_guard<std::mutex> lock(backgroundSave_.mutex);
            backgroundSave_.ok = ok;
            backgroundSave_.error = error;
            backgroundSave_.finished = true;
        }
        juce::MessageManager::callAsync([self] { if (self != nullptr) self->FinishBackgroundSave(); });
    });
}

void MainComponent::FinishBackgroundSave()
{
    bool again = false, againUser = false;
    {
        std::lock_guard<std::mutex> lock(backgroundSave_.mutex);
        if (!backgroundSave_.running || !backgroundSave_.finished) return;
    }
    if (backgroundSave_.worker.joinable()) backgroundSave_.worker.join();
    juce::String error;
    bool ok;
    {
        std::lock_guard<std::mutex> lock(backgroundSave_.mutex);
        ok = backgroundSave_.ok;
        error = backgroundSave_.error;
        backgroundSave_.running = false;
        backgroundSave_.finished = false;
        again = backgroundSave_.again;
        againUser = backgroundSave_.againUser;
        backgroundSave_.again = backgroundSave_.againUser = false;
    }
    juce::String adoptError;
    if (ok && !projectSession_.adoptCommitted(backgroundSave_.before, backgroundSave_.session, adoptError)) {
        juce::Logger::writeToLog("[project] background save committed but could not be adopted: " + adoptError);
        ok = false;
        error = "The save finished but this session could not take it over: " + adoptError;
    }
    backgroundSave_.session = {};
    if (!ok) headerBar_.setStatusText(error);
    else if (backgroundSave_.userInitiated) headerBar_.setStatusText("Saved " + backgroundSave_.gameName + " / " + backgroundSave_.sceneName);
    if (again) SaveActiveSceneInBackground(againUser);
}

void MainComponent::WaitForSaveIdle()
{
    if (backgroundSave_.worker.joinable()) backgroundSave_.worker.join();
    {
        std::lock_guard<std::mutex> lock(backgroundSave_.mutex);
        backgroundSave_.again = backgroundSave_.againUser = false;   // the caller saves the current world itself
    }
    FinishBackgroundSave();
}

bool MainComponent::SaveActiveScene(juce::String& error)
{
    WaitForSaveIdle();
    ce::diagnostics::RenderDiagnostics::ScopedBlock diagBlock("SaveActiveScene (scene serialise + manifest commit)", 0.0);
    if (playModeSceneSnapshot_.isValid()) { error = "Stop the runtime before saving the authored scene."; return false; }
    if (!projectSession_.isValid()) { error = "No active project session to save."; return false; }
    if (activeGame_.id.isEmpty() || activeScene_.id.isEmpty()) { error = "No active game scene to save."; return false; }
    juce::String sceneError;
    if (!ce::project::EngineGameDocumentStore::saveScene(projectSession_, activeGame_, activeScene_, world_, sceneError)) {
        error = "Scene save failed: " + sceneError;
        return false;
    }
    juce::String commitError;
    ce::diagnostics::RenderDiagnostics::ScopedBlock commitBlock("SaveActiveScene: manifest commit", 0.0);
    if (!projectSession_.commit(commitError)) {
        error = "Project save failed: " + commitError;
        return false;
    }
    return true;
}

void MainComponent::loadSessionFromDisk()
{
    juce::String error;
    if (!openActiveGame(error) && error.isNotEmpty()) headerBar_.setStatusText("Scene load failed: " + error);
}

bool MainComponent::openActiveGame(juce::String& errorMessage)
{
    if (!projectSession_.isValid()) {
        errorMessage = "No Suite project is open.";
        return false;
    }
    ReportStartupProgress("Opening active Game document...", 0.84f);
    // A project with no game catalog is a known first-open state. Its
    // generated Game and entry Scene must become active immediately; this is
    // explicit first-project initialization, not a fallback for an existing
    // project's intentionally empty selection.
    const bool creatingInitialGame = !projectSession_.containsEntry(ce::project::EngineGameDocumentStore::catalogPath);
    juce::Array<ce::project::GameDocumentInfo> games;
    if (!ce::project::EngineGameDocumentStore::ensureInitialGame(projectSession_, games, errorMessage)) return false;
    games_ = games;
    if (creatingInitialGame && !games_.isEmpty()) {
        const auto& initialGame = games_.getFirst();
        ce::project::SceneDocumentInfo initialScene;
        for (const auto& scene : initialGame.scenes)
            if (scene.id == initialGame.entrySceneId) { initialScene = scene; break; }
        if (initialScene.id.isEmpty() && !initialGame.scenes.isEmpty())
            initialScene = initialGame.scenes.getFirst();
        return LoadGameAndScene(initialGame, initialScene, errorMessage);
    }
    return LoadLastOpenedGameAndScene(errorMessage);
}

bool MainComponent::LoadLastOpenedGameAndScene(juce::String& errorMessage)
{
    if (!projectSession_.isValid()) {
        errorMessage = "No Suite project is open.";
        return false;
    }
    ReportStartupProgress("Restoring last open Game and Scene...", 0.86f);

    juce::String settingsError;
    const auto settings = creation::services::SuiteVfsJsonStore::loadJson("engine-settings.json", settingsError);
    const auto* settingsObject = settings.getDynamicObject();
    juce::String lastGameId;
    juce::String lastSceneId;
    if (settingsObject != nullptr)
    {
        // Recent documents are keyed by Suite project. A Game ID only has
        // meaning inside its project, so a global last-opened pair caused a
        // different project to open an empty editor at startup.
        const auto recentDocuments = settingsObject->getProperty("recentDocuments");
        if (const auto* byProject = recentDocuments.getDynamicObject())
        {
            const auto projectDocument = byProject->getProperty(projectSession_.getProjectId());
            if (const auto* document = projectDocument.getDynamicObject())
            {
                lastGameId = document->getProperty("gameId").toString();
                lastSceneId = document->getProperty("sceneId").toString();
            }
        }

        // One-time compatibility with settings written before recency was
        // project-scoped. Never use a pair belonging to a different project.
        if (lastGameId.isEmpty()
            && settingsObject->getProperty("lastOpenedProjectId").toString() == projectSession_.getProjectId())
        {
            lastGameId = settingsObject->getProperty("lastOpenedGameId").toString();
            lastSceneId = settingsObject->getProperty("lastOpenedSceneId").toString();
        }
    }

    ce::project::GameDocumentInfo resolvedGame;
    for (const auto& game : games_)
        if (game.id == lastGameId) { resolvedGame = game; break; }
    if (resolvedGame.id.isEmpty()) {
        // Nothing was last-opened for this project (or it no longer exists).
        // Open nothing; do not substitute a game merely because it exists.
        // Clear any world still live from a previously opened project too.
        {
            std::lock_guard<std::mutex> lock(world_.RegistryMutex());
            world_.Registry().clear();
        }
        world_.ResetTick();
        activeGame_ = {};
        activeScene_ = {};
        RefreshGameData();
        return true;
    }

    ce::project::SceneDocumentInfo resolvedScene;
    for (const auto& scene : resolvedGame.scenes)
        if (scene.id == lastSceneId) { resolvedScene = scene; break; }
    if (resolvedScene.id.isEmpty())
        for (const auto& scene : resolvedGame.scenes)
            if (scene.id == resolvedGame.entrySceneId) { resolvedScene = scene; break; }
    // If still empty, LoadGameAndScene below sets up the game context with
    // no scene loaded -- no scenes.getFirst() blind fallback.

    return LoadGameAndScene(resolvedGame, resolvedScene, errorMessage);
}

bool MainComponent::LoadGameAndScene(const ce::project::GameDocumentInfo& game, const ce::project::SceneDocumentInfo& scene,
                                     juce::String& errorMessage)
{
    WaitForSaveIdle();
    if (playModeSceneSnapshot_.isValid() && !StopRuntime()) {
        errorMessage = "Could not stop the current runtime.";
        return false;
    }
    activeGame_ = game;
    RefreshGameData();
    ReportStartupProgress("Loading Game: " + game.name, 0.88f);
    juce::String inputBindingsError;
    inputActionSystem_.LoadForGame(projectSession_, activeGame_, inputBindingsError);
    if (inputBindingsError.isNotEmpty()) {
        errorMessage = "Could not load the Game Input Mapping: " + inputBindingsError;
        return false;
    }
    RefreshComboEventNodes();
    inputBindingsPanel_.SetActiveGame(activeGame_);
    importPanel_.SetProjectContent(&projectSession_, activeGame_.assetRoot());
    djehutiImportWatcher_.SetProjectContent(&projectSession_, projectSession_.getProjectId(), activeGame_.assetRoot());
    contentBrowserPanel_.SetProjectContent(&projectSession_);

    if (scene.id.isEmpty()) {
        ReportStartupProgress("Opening Game with no active Scene...", 0.91f);
        // Game context is set up, but there's no scene to load -- a real,
        // reachable "game open, nothing rendering" state, not an error.
        // "The void scene": the viewport shows only its own always-drawn
        // grid/free-fly camera (Render/ViewportComponent.cpp -- neither is
        // gated on scene state), so the world_ registry itself must
        // actually be cleared here -- EngineGameDocumentStore::loadScene
        // (which we're not calling) is normally what does this via
        // EngineSceneSerializer::restoreScene's own reg.clear(). Skipping
        // that without clearing here would leave whatever scene was
        // previously loaded still rendering.
        {
            std::lock_guard<std::mutex> lock(world_.RegistryMutex());
            world_.Registry().clear();
        }
        world_.ResetTick();
        activeScene_ = {};
        interactions_.select(entt::null);
        propertiesPanel_.SetSelectedEntity(entt::null);
        sceneHistory_.Reset();
        sceneGraphPanel_.Refresh();
        headerBar_.setProjectLabel("Project: " + projectSession_.getManifest().projectName + " | " + activeGame_.name);
        saveAppSettings();
        return true;
    }

    ReportStartupProgress("Loading Scene: " + scene.name, 0.91f);
    if (!ce::project::EngineGameDocumentStore::loadScene(projectSession_, activeGame_, scene, world_, errorMessage)) return false;
    activeScene_ = scene;
    ReportStartupProgress("Resolving project assets...", 0.93f);
    viewport_.ResolveProjectAssetsAsync(projectSession_, suiteSettings_);   // models load on a worker; the editor stays responsive
    ReportStartupProgress("Preparing runtime level...", 0.95f);
    frustHost_.prepareLevel(static_cast<std::int64_t>(world_.CurrentTick()));
    interactions_.select(entt::null);
    propertiesPanel_.SetSelectedEntity(entt::null);
    sceneHistory_.Reset();
    sceneGraphPanel_.Refresh();
    propertiesPanel_.Refresh();
    headerBar_.setProjectLabel("Project: " + projectSession_.getManifest().projectName + " | " + activeGame_.name + " / " + activeScene_.name);
    saveAppSettings();
    ReportStartupProgress("Preparing first viewport frame...", 0.97f);
    return true;
}

void MainComponent::RefreshComboEventNodes()
{
    std::vector<std::string> comboNames;
    for (const auto& combo : inputActionSystem_.Bindings().combos) comboNames.push_back(combo.name.toStdString());
    std::string error;
    if (!frustHost_.RefreshComboEventNodes(comboNames, error))
        headerBar_.setStatusText("Could not register input combo events: " + juce::String(error));
}

void MainComponent::CreateBuiltIn(ce::scene::BuiltInKind kind)
{
    if (activeScene_.id.isEmpty())
    {
        ce::diagnostics::Alert(juce::MessageBoxIconType::WarningIcon,
                                               "No Scene Open", "Open a Scene before adding a built-in.");
        return;
    }

    const auto entity = CreateBuiltInAt(kind, ce::scene::ToVec3(viewport_.SpawnPosition()));
    interactions_.select(entity);
    sceneGraphPanel_.Refresh();
    juce::String name;
    {
        std::lock_guard<std::mutex> lock(world_.RegistryMutex());
        if (const auto* label = world_.Registry().try_get<ce::scene::Name>(entity)) name = label->value;
    }
    headerBar_.setStatusText("Added " + name + " to the scene.");
}

entt::entity MainComponent::CreateBuiltInAt(ce::scene::BuiltInKind kind, ce::engine::Vec3 placement)
{
    const auto markerAsset = viewport_.Catalog().Find("Cube");
    entt::entity entity = entt::null;
    juce::String name;
    float markerScale = 0.45f;
    ce::engine::Tint tint;
    tint.color = { 0.20f, 0.75f, 1.0f };

    switch (kind)
    {
        case ce::scene::BuiltInKind::playerStart:
            name = "Player Start";
            markerScale = 0.55f;
            tint.color = { 0.25f, 0.85f, 0.35f };
            break;
        case ce::scene::BuiltInKind::spawner: name = "Spawner"; break;
        case ce::scene::BuiltInKind::cameraMarker:
            name = "Camera Marker";
            tint.color = { 1.0f, 0.70f, 0.20f };
            break;
        case ce::scene::BuiltInKind::triggerVolume:
            name = "Trigger Volume";
            markerScale = 1.25f;
            tint.color = { 0.95f, 0.30f, 0.65f };
            break;
        case ce::scene::BuiltInKind::waypoint:
            name = "Waypoint";
            markerScale = 0.30f;
            tint.color = { 0.85f, 0.45f, 1.0f };
            break;
        case ce::scene::BuiltInKind::audioEmitter:
            name = "Audio Emitter";
            tint.color = { 1.0f, 0.55f, 0.15f };
            break;
        case ce::scene::BuiltInKind::pointLight:
            name = "Point Light";
            markerScale = 0.20f;
            tint.color = { 1.0f, 0.95f, 0.6f };
            break;
        case ce::scene::BuiltInKind::spotLight:
            name = "Spot Light";
            markerScale = 0.20f;
            tint.color = { 1.0f, 0.85f, 0.4f };
            break;
        case ce::scene::BuiltInKind::particleEmitter:
            name = "Particle Emitter";
            markerScale = 0.15f;
            tint.color = { 1.0f, 0.5f, 0.2f };
            break;
        case ce::scene::BuiltInKind::audioZone:
            // The zone's box is its own size field; the marker only shows where its centre is.
            name = "Audio Zone";
            markerScale = 0.3f;
            tint.color = { 0.3f, 0.6f, 1.0f };
            break;
        case ce::scene::BuiltInKind::impactResponse:
            // A table entry, not a thing in the world: no marker.
            name = "Impact Response";
            markerScale = 1.0f;
            break;
        case ce::scene::BuiltInKind::decal:
            // The entity's scale scales the decal's box, so it starts at 1; the decal itself shows where it is (no marker).
            name = "Decal";
            markerScale = 1.0f;
            break;
    }

    {
        std::lock_guard<std::mutex> lock(world_.RegistryMutex());
        auto& registry = world_.Registry();
        entity = world_.CreateEntity();
        registry.emplace<ce::scene::InstanceId>(entity, ce::scene::InstanceId{ juce::Uuid().toString() });
        registry.emplace<ce::scene::Name>(entity, ce::scene::Name{ name });
        ce::scene::Transform transform;
        transform.position = placement;
        transform.scale = { markerScale, markerScale, markerScale };
        registry.emplace<ce::scene::Transform>(entity, transform);
        registry.emplace<ce::scene::Parent>(entity, ce::scene::Parent{});
        registry.emplace<ce::scene::SceneFlags>(entity, ce::scene::SceneFlags{ true, false, true });
        registry.emplace<ce::scene::SceneBuiltIn>(entity, ce::scene::SceneBuiltIn{ kind });
        registry.emplace<ce::engine::Tint>(entity, tint);

        // The marker is engine-authored visualization, not a project asset.
        // It is rendered only while editing; its built-in components remain
        // present when Play starts.
        if (markerAsset.mesh != nullptr && kind != ce::scene::BuiltInKind::decal && kind != ce::scene::BuiltInKind::impactResponse)
        {
            registry.emplace<ce::scene::MeshRenderer>(entity, ce::scene::MeshRenderer{ markerAsset.mesh, markerAsset.material });
            registry.emplace<ce::scene::MeshAssetReference>(entity, ce::scene::MeshAssetReference{
                markerAsset.assetId, markerAsset.versionId, markerAsset.packId, markerAsset.packVersion });
        }

        if (kind == ce::scene::BuiltInKind::playerStart || kind == ce::scene::BuiltInKind::spawner)
            registry.emplace<ce::scene::Spawner>(entity, ce::scene::Spawner{ juce::Uuid().toString(), true, 1, 0.0f });
        if (kind == ce::scene::BuiltInKind::playerStart)
            registry.emplace<ce::scene::PossessionSpawn>(entity, ce::scene::PossessionSpawn{ "player-1" });
        if (kind == ce::scene::BuiltInKind::pointLight || kind == ce::scene::BuiltInKind::spotLight) {
            ce::scene::LightSource light;
            if (kind == ce::scene::BuiltInKind::spotLight) {
                light.kind = ce::scene::LightSource::Kind::spot;
                light.intensity = 20.0f;
                // A new spot points straight down (its -Z turned to -Y), the usual ceiling light.
                registry.get<ce::scene::Transform>(entity).eulerRotationRadians.x = -juce::MathConstants<float>::halfPi;
            }
            registry.emplace<ce::scene::LightSource>(entity, light);
        }
        if (kind == ce::scene::BuiltInKind::particleEmitter)
            registry.emplace<ce::scene::ParticleEmitter>(entity);
        if (kind == ce::scene::BuiltInKind::decal)
            registry.emplace<ce::scene::Decal>(entity);
        if (kind == ce::scene::BuiltInKind::impactResponse)
            registry.emplace<ce::scene::ImpactResponse>(entity);
        if (kind == ce::scene::BuiltInKind::audioEmitter)
            registry.emplace<ce::scene::AudioEmitter>(entity);
        if (kind == ce::scene::BuiltInKind::audioZone)
            registry.emplace<ce::scene::AudioZone>(entity);
    }
    return entity;
}

void MainComponent::HandleAssetDropped(const juce::String& description, juce::Point<int> localPosition)
{
    const auto parts = juce::StringArray::fromTokens(description, "|", "");
    if (parts.size() < 5 || parts[0] != "asset") return;
    const auto kind = creation::assets::assetKindFromStorageToken(parts[1]);
    const auto id = parts[2];
    const auto versionId = parts[3];
    const auto displayName = parts[4];

    // Ray-cast the drop point against the ground plane (y=0, same
    // convention FoundationGameplay's own ground uses) so an asset lands
    // roughly where it was dropped rather than always at a fixed spot in
    // front of the camera; SpawnPosition() is only the fallback for a ray
    // that can't hit that plane (e.g. dropped above the horizon, looking
    // up).
    auto dropPosition = ce::scene::ToVec3(viewport_.SpawnPosition());
    juce::Vector3D<float> rayOrigin, rayDirection;
    if (viewport_.desktopRay(localPosition.toFloat(), rayOrigin, rayDirection) && rayDirection.y < -0.001f) {
        const float t = -rayOrigin.y / rayDirection.y;
        dropPosition = ce::scene::ToVec3(juce::Vector3D<float>{ rayOrigin.x + rayDirection.x * t, 0.0f,
                                                                 rayOrigin.z + rayDirection.z * t });
    }

    juce::String error;
    if (PlaceAsset(kind, id, versionId, displayName, dropPosition, error) == entt::null)
        headerBar_.setStatusText(error);
    else if (error.isNotEmpty())
        headerBar_.setStatusText(error);
}

entt::entity MainComponent::PlaceAsset(creation::assets::AssetKind kind, const juce::String& id, const juce::String& versionId,
                                       const juce::String& displayName, ce::engine::Vec3 dropPosition, juce::String& message)
{
    // Placing an asset always goes through an Object Definition -- never a
    // bare entity referencing a raw mesh directly. Per
    // docs/ENGINE_ASSET_MANAGEMENT_PLAN.md: "Placing an object creates a
    // scene entity referencing the object asset." A dropped raw mesh gets
    // (or reuses) a single-component wrapper definition so it has a real,
    // reopenable object identity, same as any hand-built Object Definition.
    juce::String definitionId;
    if (kind == creation::assets::AssetKind::render) {
        definitionId = ce::scene::FindWrapperDefinitionForRenderAsset(objectDefinitions_, id);
        if (definitionId.isEmpty()) {
            ce::scene::ObjectDefinition wrapper;
            wrapper.id = ce::scene::GenerateWrapperDefinitionName(objectDefinitions_, displayName);
            wrapper.displayName = displayName;
            ce::scene::ObjectComponentEntry meshComponent;
            meshComponent.kind = ce::scene::ObjectComponentKind::Mesh;
            meshComponent.meshAssetId = id;
            meshComponent.meshAssetVersionId = versionId;
            wrapper.components.push_back(std::move(meshComponent));

            juce::String upsertError;
            if (!objectDefinitions_.upsert(wrapper, upsertError)) {
                message = "Could not place \"" + displayName + "\": " + upsertError;
                return entt::null;
            }
            juce::String saveError;
            if (!objectDefinitions_.Save(projectSession_, wrapper.id, saveError)) {
                message = "Could not place \"" + displayName + "\": " + saveError;
                return entt::null;
            }
            definitionId = wrapper.id;
        }
    } else if (kind == creation::assets::AssetKind::objectDefinition) {
        definitionId = displayName;
    } else {
        message = "Only render assets and object definitions can be placed.";
        return entt::null;
    }

    juce::String error;
    // instantiate() takes the registry lock itself -- don't take it again here.
    const auto result = ce::scene::ObjectFactory::instantiate(world_, objectDefinitions_, definitionId, dropPosition, error);
    if (result.root == entt::null) {
        message = "Could not place \"" + displayName + "\": " + error;
        return entt::null;
    }

    // Materializes the mesh into the runtime GPU cache right away (rather
    // than leaving it to resolve lazily next frame) so a skinned model's
    // Skeleton/Animator can be attached too -- ObjectFactory::instantiate
    // only emplaces MeshAssetReference, not Skeleton/Animator, so that part
    // still happens here. Every Mesh component is now its own child entity
    // (never result.root itself, per ObjectFactory::instantiateDefinition's
    // uniform-child-per-mesh rule) -- find the child actually carrying this
    // asset's MeshAssetReference rather than assuming the root is it.
    viewport_.ResolveProjectAssets(projectSession_, suiteSettings_);
    if (kind == creation::assets::AssetKind::render) {
        const auto asset = viewport_.Catalog().Find(id);
        if (asset.mesh != nullptr) {
            std::lock_guard<std::mutex> lock(world_.RegistryMutex());
            auto& registry = world_.Registry();
            entt::entity meshEntity = entt::null;
            for (const auto candidate : result.entities) {
                if (const auto* ref = registry.try_get<ce::scene::MeshAssetReference>(candidate); ref != nullptr && ref->assetId == id) {
                    meshEntity = candidate;
                    break;
                }
            }
            if (meshEntity != entt::null) {
                if (asset.skeleton != nullptr) registry.emplace<ce::scene::Skeleton>(meshEntity, *asset.skeleton);
                if (asset.animationClips != nullptr && !asset.animationClips->empty())
                    registry.emplace<ce::scene::Animator>(meshEntity, ce::scene::Animator{ asset.animationClips, 0, 0.0f, false, true });
            }
        } else {
            message = "Placed \"" + displayName + "\", but its mesh hasn't loaded yet.";
        }
    }
    return result.root;
}

void MainComponent::selectGame(const juce::String& gameId)
{
    for (const auto& game : games_) {
        if (game.id != gameId) continue;
        if (playModeSceneSnapshot_.isValid() && !StopRuntime()) return;
        saveSessionToDisk(false);
        ce::project::SceneDocumentInfo entryScene;
        for (const auto& scene : game.scenes)
            if (scene.id == game.entrySceneId) { entryScene = scene; break; }
        if (entryScene.id.isEmpty() && !game.scenes.isEmpty()) entryScene = game.scenes.getFirst();
        juce::String error;
        if (!LoadGameAndScene(game, entryScene, error))
            showOperationError("Could Not Open Game", error);
        return;
    }
}

void MainComponent::selectScene(const juce::String& sceneId)
{
    for (const auto& scene : activeGame_.scenes) {
        if (scene.id != sceneId) continue;
        if (playModeSceneSnapshot_.isValid() && !StopRuntime()) return;
        saveSessionToDisk(false);
        juce::String error;
        if (!LoadGameAndScene(activeGame_, scene, error))
            showOperationError("Could Not Open Scene", error);
        return;
    }
}

void MainComponent::showOpenGameDialog()
{
    std::vector<ce::views::OpenDocumentChoice> choices;
    choices.reserve(static_cast<std::size_t>(games_.size()));
    for (const auto& game : games_) {
        choices.push_back({ game.id, game.name,
                            juce::String(game.scenes.size()) + (game.scenes.size() == 1 ? " scene" : " scenes") });
    }

    auto safeThis = juce::Component::SafePointer<MainComponent>(this);
    ce::views::showOpenDocumentDialog("Open Game", "Select a Game to open its entry Scene.", std::move(choices),
        [safeThis](juce::String gameId) {
            if (safeThis != nullptr) safeThis->selectGame(gameId);
        });
}

void MainComponent::showOpenSceneDialog()
{
    if (activeGame_.id.isEmpty()) {
        showOperationError("No Game Open", "Open a Game before selecting one of its Scenes.");
        return;
    }

    std::vector<ce::views::OpenDocumentChoice> choices;
    choices.reserve(static_cast<std::size_t>(activeGame_.scenes.size()));
    for (const auto& scene : activeGame_.scenes) {
        choices.push_back({ scene.id, scene.name,
                            scene.id == activeGame_.entrySceneId ? "Entry Scene" : "Scene in " + activeGame_.name });
    }

    auto safeThis = juce::Component::SafePointer<MainComponent>(this);
    ce::views::showOpenDocumentDialog("Open Scene", "Select a Scene in " + activeGame_.name + ".", std::move(choices),
        [safeThis](juce::String sceneId) {
            if (safeThis != nullptr) safeThis->selectScene(sceneId);
        });
}

void MainComponent::createGame()
{
    auto safeThis = juce::Component::SafePointer<MainComponent>(this);
    ce::views::showNewGameDialog([safeThis](bool created, juce::String name, ce::project::StarterGameTemplate chosenTemplate) {
        if (!created || safeThis == nullptr) return;

        ce::project::GameDocumentInfo game;
        ce::project::SceneDocumentInfo scene;
        juce::String error;
        const auto templateSceneId = chosenTemplate.starterSceneTemplateId.isEmpty() ? "DefaultScene" : chosenTemplate.starterSceneTemplateId;
        if (!ce::project::EngineGameDocumentStore::createGame(safeThis->projectSession_, name, game, scene, error, templateSceneId) ||
            !safeThis->projectSession_.commit(error)) {
            showOperationError("Could Not Create Game", error);
            return;
        }
        safeThis->games_.add(game);

        // createGame() only writes the new scene's document -- it doesn't
        // load it into the live world_, the same gap selectGame/selectScene
        // already fix for switching TO an existing game. Load it here too,
        // required before any starter-content placement below (which needs
        // a live world_ to instantiate into).
        if (!safeThis->LoadGameAndScene(game, scene, error)) {
            safeThis->headerBar_.setStatusText("Created " + game.name + ", but could not load its scene: " + error);
            return;
        }

        safeThis->PlaceStarterContent(chosenTemplate);
        safeThis->headerBar_.setStatusText("Created " + game.name + " / " + scene.name);
    });
}

void MainComponent::PlaceStarterContent(const ce::project::StarterGameTemplate& chosenTemplate)
{
    if (chosenTemplate.starterModelAssetId.isEmpty()) return;

    juce::String error;
    juce::File packDirectory;
    if (!ce::assets::AssetPackStore::materializePack(ce::assets::EngineAssetPack::packId, ce::assets::EngineAssetPack::version,
                                                     packDirectory, error)) {
        headerBar_.setStatusText("Scene created, but starter content could not be loaded: " + error);
        return;
    }
    ce::assets::AssetPackStore::Manifest manifest;
    if (!ce::assets::AssetPackStore::readManifest(ce::assets::EngineAssetPack::packId, ce::assets::EngineAssetPack::version,
                                                  manifest, error)) {
        headerBar_.setStatusText("Scene created, but starter content could not be loaded: " + error);
        return;
    }
    const auto* declared = std::find_if(manifest.assets.begin(), manifest.assets.end(), [&](const auto& asset) {
        return asset.id == chosenTemplate.starterModelAssetId;
    });
    if (declared == manifest.assets.end() || declared->payload.isEmpty()) {
        headerBar_.setStatusText("Scene created, but its starter model \"" + chosenTemplate.starterModelAssetId + "\" was not found in the Engine Pack.");
        return;
    }
    const auto sourceFile = packDirectory.getChildFile(declared->payload);

    ce::import::ImportContext context;
    context.world = &world_;
    context.catalog = &viewport_.Catalog();
    context.viewport = &viewport_;
    context.projectSession = &projectSession_;
    context.gameAssetRoot = activeGame_.assetRoot();
    context.objectDefinitions = &objectDefinitions_;

    ce::import::GltfAssetImporter importer;
    const auto result = importer.Import(sourceFile, context);
    if (!result.success || result.createdAssetId.isEmpty()) {
        headerBar_.setStatusText("Scene created, but starter content import failed: " + result.message);
        return;
    }

    // result.sceneParts already names every independent Object Definition
    // BuildNodeDecomposedDefinitions built for this file (one entry even
    // for the ordinary single-object case) -- no need to separately find-
    // or-build a wrapper here anymore, that was this function's own
    // pre-existing duplicate of decomposition the importer already does
    // correctly. A multi-object starter file (e.g. "Village Block": a
    // house, a road, lamps, each independently positioned) places EVERY
    // part at its own recovered original position -- placing only the
    // first one at the scene's origin was the actual bug behind starter
    // content silently missing most of its own layout.
    int placedCount = 0;
    for (const auto& part : result.sceneParts) {
        ce::engine::Transform placement;
        placement.position = { part.posX, part.posY, part.posZ };
        placement.eulerRotationRadians = { part.rotX, part.rotY, part.rotZ };
        placement.scale = { part.scaleX, part.scaleY, part.scaleZ };
        const auto instantiation = ce::scene::ObjectFactory::instantiate(world_, objectDefinitions_, part.objectDefinitionId,
                                                                          placement.position, error);
        if (instantiation.root == entt::null) {
            headerBar_.setStatusText("Scene created, but \"" + part.displayName + "\" could not be placed: " + error);
            continue;
        }
        // instantiate() only takes a position (see its own signature) --
        // rotation/scale for a placed root aren't part of its contract
        // today (every existing caller places at identity rotation/scale,
        // e.g. drag-and-drop from Content Browser), so set them directly
        // on the freshly-placed root's own Transform afterward.
        {
            std::lock_guard<std::mutex> lock(world_.RegistryMutex());
            if (auto* transform = world_.Registry().try_get<ce::engine::Transform>(instantiation.root)) {
                transform->eulerRotationRadians = placement.eulerRotationRadians;
                transform->scale = placement.scale;
            }
        }
        ++placedCount;
    }
    if (placedCount == 0) {
        headerBar_.setStatusText("Scene created, but starter content could not be placed.");
        return;
    }
    viewport_.ResolveProjectAssets(projectSession_, suiteSettings_);

    // Persist the placement immediately -- a crash right after creation
    // shouldn't lose it.
    juce::String saveSceneError;
    if (ce::project::EngineGameDocumentStore::saveScene(projectSession_, activeGame_, activeScene_, world_, saveSceneError))
        projectSession_.commit(saveSceneError);
}

void MainComponent::createScene()
{
    if (activeGame_.id.isEmpty()) return;
    auto safeThis = juce::Component::SafePointer<MainComponent>(this);
    ce::views::showNewGameDialog([safeThis](bool created, juce::String name, ce::project::StarterGameTemplate chosenTemplate) {
        if (!created || safeThis == nullptr) return;

        ce::project::SceneDocumentInfo scene;
        juce::String error;
        const auto templateSceneId = chosenTemplate.starterSceneTemplateId.isEmpty() ? "DefaultScene" : chosenTemplate.starterSceneTemplateId;
        if (!safeThis->CreateAndOpenScene(name, templateSceneId, scene, error)) {
            showOperationError("Could Not Create Scene", error);
            return;
        }

        safeThis->PlaceStarterContent(chosenTemplate);
        safeThis->headerBar_.setStatusText("Created scene: " + scene.name);
    });
}

bool MainComponent::DeleteScene(const juce::String& gameId, const juce::String& sceneId, juce::String& error)
{
    for (auto& game : games_) {
        if (game.id != gameId) continue;
        const bool wasActive = sceneId == activeScene_.id && game.id == activeGame_.id;
        if (!ce::project::EngineGameDocumentStore::deleteScene(projectSession_, game, sceneId, error)) return false;
        if (game.id == activeGame_.id) activeGame_ = game;
        contentBrowserPanel_.Refresh();
        if (wasActive) selectScene(game.entrySceneId);
        return true;
    }
    error = "No game \"" + gameId + "\" in the project.";
    return false;
}

bool MainComponent::CreateAndOpenScene(const juce::String& name, const juce::String& templateSceneId,
                                       ce::project::SceneDocumentInfo& scene, juce::String& error)
{
    if (activeGame_.id.isEmpty()) { error = "Open a Game before creating a Scene."; return false; }
    if (!ce::project::EngineGameDocumentStore::createScene(projectSession_, activeGame_, name, scene, error, templateSceneId) ||
        !projectSession_.commit(error))
        return false;
    for (auto& game : games_)
        if (game.id == activeGame_.id) game = activeGame_;
    if (!LoadGameAndScene(activeGame_, scene, error)) {
        error = "The created scene could not be loaded: " + error;
        return false;
    }
    return true;
}

void MainComponent::RenameGame(const juce::String& gameId)
{
    const auto* found = std::find_if(games_.begin(), games_.end(), [&](const auto& g) { return g.id == gameId; });
    if (found == games_.end()) return;

    auto* dialog = new juce::AlertWindow("Rename Game", "New name for \"" + found->name + "\":", juce::MessageBoxIconType::QuestionIcon);
    dialog->addTextEditor("name", found->name);
    dialog->addButton("Rename", 1);
    dialog->addButton("Cancel", 0);
    auto safeThis = juce::Component::SafePointer<MainComponent>(this);
    dialog->enterModalState(true, juce::ModalCallbackFunction::create([safeThis, dialog, gameId](int result) mutable {
        std::unique_ptr<juce::AlertWindow> owned(dialog);
        if (result != 1 || safeThis == nullptr) return;
        juce::String error;
        if (!ce::project::EngineGameDocumentStore::renameGame(safeThis->projectSession_, safeThis->games_, gameId,
                                                               owned->getTextEditorContents("name"), error)) {
            safeThis->headerBar_.setStatusText("Could not rename game: " + error);
            return;
        }
        if (safeThis->activeGame_.id == gameId)
            for (const auto& game : safeThis->games_)
                if (game.id == gameId) safeThis->activeGame_ = game;
        safeThis->contentBrowserPanel_.Refresh();
    }), true);
}

void MainComponent::RenameScene(const juce::String& gameId, const juce::String& sceneId)
{
    auto* game = std::find_if(games_.begin(), games_.end(), [&](const auto& g) { return g.id == gameId; });
    if (game == games_.end()) return;
    const auto* scene = std::find_if(game->scenes.begin(), game->scenes.end(), [&](const auto& s) { return s.id == sceneId; });
    if (scene == game->scenes.end()) return;

    auto* dialog = new juce::AlertWindow("Rename Scene", "New name for \"" + scene->name + "\":", juce::MessageBoxIconType::QuestionIcon);
    dialog->addTextEditor("name", scene->name);
    dialog->addButton("Rename", 1);
    dialog->addButton("Cancel", 0);
    auto safeThis = juce::Component::SafePointer<MainComponent>(this);
    dialog->enterModalState(true, juce::ModalCallbackFunction::create([safeThis, dialog, gameId, sceneId](int result) mutable {
        std::unique_ptr<juce::AlertWindow> owned(dialog);
        if (result != 1 || safeThis == nullptr) return;
        auto* targetGame = std::find_if(safeThis->games_.begin(), safeThis->games_.end(),
                                        [&](const auto& g) { return g.id == gameId; });
        if (targetGame == safeThis->games_.end()) return;

        juce::String error;
        if (!ce::project::EngineGameDocumentStore::renameScene(safeThis->projectSession_, *targetGame, sceneId,
                                                                owned->getTextEditorContents("name"), error)) {
            safeThis->headerBar_.setStatusText("Could not rename scene: " + error);
            return;
        }
        if (safeThis->activeGame_.id == gameId) safeThis->activeGame_ = *targetGame;
        if (safeThis->activeScene_.id == sceneId)
            for (const auto& s : targetGame->scenes)
                if (s.id == sceneId) safeThis->activeScene_ = s;
        safeThis->contentBrowserPanel_.Refresh();
    }), true);
}

bool MainComponent::ensureProjectSessionActive(juce::String& errorMessage)
{
    if (projectSession_.isValid())
        return true;

    juce::String settingsError;
    auto settings = creation::services::SuiteVfsJsonStore::loadJson("engine-settings.json", settingsError);
    if (auto* settingsObject = settings.getDynamicObject())
    {
        auto lastProjectId = settingsObject->getProperty("lastOpenedProjectId").toString();
        if (lastProjectId.isNotEmpty())
        {
            if (creation::assets::ProjectWorkspaceService::openProject(suiteSettings_, lastProjectId, projectSession_, errorMessage))
            {
                headerBar_.setProjectLabel("Project: " + projectSession_.getManifest().projectName);
                loadPodsForActiveProject();
                if (!openActiveGame(errorMessage)) return false;
                return true;
            }
        }
    }

    auto availableProjects = creation::assets::ProjectContainerService::listProjects(
        suiteSettings_, errorMessage);

    if (! availableProjects.isEmpty())
    {
        if (creation::assets::ProjectWorkspaceService::openProject(suiteSettings_, availableProjects.getFirst().projectId, projectSession_, errorMessage))
        {
            headerBar_.setProjectLabel("Project: " + projectSession_.getManifest().projectName);
            loadPodsForActiveProject();
            if (!openActiveGame(errorMessage)) return false;
            return true;
        }
    }

    createNewProject();
    return false;
}

void MainComponent::loadPodsForActiveProject()
{
    juce::String error;
    if (!podCatalog_.LoadAll(projectSession_, error))
        headerBar_.setStatusText("Some Pods could not be loaded: " + error);

    juce::String objectDefinitionError;
    if (!objectDefinitions_.LoadAll(projectSession_, objectDefinitionError))
        headerBar_.setStatusText("Some Object Definitions could not be loaded: " + objectDefinitionError);
}

void MainComponent::saveAppSettings()
{
    juce::String loadError;
    auto settings = creation::services::SuiteVfsJsonStore::loadJson("engine-settings.json", loadError);
    auto* object = settings.getDynamicObject();
    if (object == nullptr)
    {
        object = new juce::DynamicObject();
        settings = juce::var(object);
    }
    if (projectSession_.isValid())
        object->setProperty("lastOpenedProjectId", projectSession_.getProjectId());
    if (activeGame_.id.isNotEmpty())
        object->setProperty("lastOpenedGameId", activeGame_.id);
    if (activeScene_.id.isNotEmpty())
        object->setProperty("lastOpenedSceneId", activeScene_.id);
    if (projectSession_.isValid() && activeGame_.id.isNotEmpty() && activeScene_.id.isNotEmpty())
    {
        auto recentDocuments = object->getProperty("recentDocuments");
        auto* byProject = recentDocuments.getDynamicObject();
        if (byProject == nullptr)
        {
            byProject = new juce::DynamicObject();
            object->setProperty("recentDocuments", juce::var(byProject));
        }

        auto* document = new juce::DynamicObject();
        document->setProperty("gameId", activeGame_.id);
        document->setProperty("sceneId", activeScene_.id);
        byProject->setProperty(projectSession_.getProjectId(), juce::var(document));
    }
    object->setProperty("editorAvatarAssetId", editorAvatarAssetId_);

    juce::String errorMessage;
    creation::services::SuiteVfsJsonStore::saveJson("engine-settings.json", settings, errorMessage);
}

void MainComponent::loadAppSettings()
{
    juce::String errorMessage;
    const auto settings = creation::services::SuiteVfsJsonStore::loadJson("engine-settings.json", errorMessage);
    if (const auto* object = settings.getDynamicObject()) {
        const auto savedAvatar = object->getProperty("editorAvatarAssetId").toString();
        if (savedAvatar == "EditorMainMale" || savedAvatar == "EditorMainFemale")
            editorAvatarAssetId_ = savedAvatar;
    }
}

void MainComponent::SetEditorAvatar(const juce::String& assetId)
{
    if (assetId != "EditorMainMale" && assetId != "EditorMainFemale") return;
    editorAvatarAssetId_ = assetId;
    saveAppSettings();
}
