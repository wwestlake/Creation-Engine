#pragma once

#include <map>
#include <mutex>
#include <thread>

#include <JuceHeader.h>
#include <creation/ui/CreationSuiteHeaderBar.h>
#include <creation/ui/SuiteShellController.h>
#include <CreationDock/DockManager.h>

#include "engine/simulation.h"
#include "engine/world.h"
#include "Physics/PhysicsWorld.h"
#include "Frust/EngineFrustHost.h"
#include "Frust/PodCatalog.h"
#include "Input/InputActionSystem.h"
#include "Input/XInputControllerBackend.h"
#include "Input/InputBindingDocumentStore.h"
#include "Interaction/EditorInteraction.h"
#include "Render/ViewportComponent.h"
#include "Scene/ObjectDefinitions.h"
#include "Views/PropertiesPanel.h"
#include "Diagnostics/EngineLogVfsWriter.h"
#include "Views/ContentBrowserPanel.h"
#include "Views/EditorAvatarPanel.h"
#include "Views/InputBindingsPanel.h"
#include "Views/LogPanel.h"
#include "Views/ProfilerPanel.h"
#include "Import/DjehutiImportWatcher.h"
#include "Views/ImportPanel.h"
#include "Views/ObjectDefinitionEditorPanel.h"
#include "Views/PodEditorPanel.h"
#include "Interaction/GraphHistory.h"
#include "Interaction/SceneHistory.h"
#include "Views/PodInfoPanel.h"
#include "Views/LightPanel.h"
#include "Views/MaterialGraphPanel.h"
#include "Views/TerrainPanel.h"
#include "Terrain/TerrainEditor.h"
#include "Terrain/TerrainDemo.h"
#include "Terrain/TerrainVerification.h"
#include "Views/PlaceholderPanel.h"
#include "Views/SceneBuiltinsPanel.h"
#include "Views/SceneGraphPanel.h"
#include "Views/DatabasePanel.h"
#include "Views/SteamPanel.h"
#include "Views/ContentLayersPanel.h"
#include "Steam/EditorSteamService.h"
#include "Runtime/GameClientWindow.h"
#include "Runtime/CameraDirector.h"
#include "Assets/TextureDerivatives.h"
#include "Runtime/PossessionService.h"
#include "Runtime/RuntimeWorldRunner.h"
#include "DeveloperApi/DeveloperApi.h"
#include "Project/EngineGameDocument.h"
#include "Project/StarterGameTemplates.h"

#include <creation/assets/ProjectSession.h>
#include <creation/assets/ProjectWorkspaceService.h>
#include <creation/services/SuiteProcessRegistry.h>
#include <creation/suite/SuiteSettings.h>

// The editor and the runtime are the same executable in different modes
// (capabilities spec, section 1). The top-level shell is a header bar, a
// real menu bar (File/Edit/View/Project/Help, mirroring Creation Station's
// MainComponent-as-MenuBarModel pattern), and the docking workspace itself
// — switching between Scene/Logic/Materials/Assets/Server/Settings is just
// clicking that panel's dock tab or picking it from the View menu; there is
// no separate mode-tab row. A Play/Pause/Stop transport on the header bar
// drives the simulation itself (spec 3.3's "play-in-viewport"). Not every
// dock panel has a real editor yet; some are still PlaceholderPanel
// stand-ins until their own milestones land.
class MainComponent final : public juce::Component,
                            private juce::Timer,
                            public juce::ApplicationCommandTarget,
                            private juce::MenuBarModel,
                            private juce::ComponentListener,
                            public juce::DragAndDropContainer
{
public:
    using StartupProgressCallback = std::function<void(const juce::String& statusText, float progress)>;

    MainComponent();
    explicit MainComponent(StartupProgressCallback startupProgressCallback);
    // Drives the terrain tool through the real viewport and writes captures and a report to `output` (see TerrainVerification).
    void RunTerrainVerification(const juce::File& output);
    void RunTerrainDemo(const juce::File& output);
    ~MainComponent() override;

    void paint(juce::Graphics&) override;
    void resized() override;

    juce::ApplicationCommandTarget* getNextCommandTarget() override { return nullptr; }
    void getAllCommands(juce::Array<juce::CommandID>& commands) override;
    void getCommandInfo(juce::CommandID commandID, juce::ApplicationCommandInfo& result) override;
    bool perform(const juce::ApplicationCommandTarget::InvocationInfo& info) override;

    juce::StringArray getMenuBarNames() override;
    juce::PopupMenu getMenuForIndex(int topLevelMenuIndex, const juce::String& menuName) override;
    void menuItemSelected(int menuItemID, int topLevelMenuIndex) override;

private:
    // Keeps viewportRenderHost_ positioned over viewport_'s own on-screen
    // bounds while Scene Viewport is the active dock tab, and moved
    // off-canvas (same size, parked far outside the window) the rest of
    // the time. See viewportRenderHost_'s own comment for why: JUCE's GL
    // compositing for an attached context renders as its own layer that
    // ignores normal 2D paint occlusion (confirmed empirically -- painting
    // an opaque background over it from a sibling/parent component does
    // NOT hide it), so the only way to keep it always-alive (never
    // setVisible(false), which tears down the context) while also not
    // visually bleeding over whichever other CenterTab is actually active
    // is to move it, not hide it.
    void componentMovedOrResized(juce::Component& component, bool wasMoved, bool wasResized) override;
    void componentVisibilityChanged(juce::Component& component) override;
    void syncViewportRenderHost();

    void timerCallback() override;
    // Engine Loop Decoupling plan, Phase 1: the three ce::engine::
    // EngineTickPhase phases (engine/tick_phase.h) as real, separately-
    // named methods -- timerCallback()'s own isPlaying_ block calls these
    // in order, instead of the phases only existing as an implicit
    // function-call sequence. No behavior change from what timerCallback()
    // already did; physicsElapsedSeconds is threaded through since
    // PostPhysics (possession) needs the same real-elapsed-time value
    // PhysicsResolve computed.
    void RunRuntimeFrame();
    void UpdatePossessedCharacter(float physicsElapsedSeconds);
    bool beginAutomaticPlayerPossession(bool placeAtSpawn, juce::String& error);
    void releaseEditorPossession();
    void SetPlaying(bool playing);
    // Compiles the game's scripts into the persistent cache in a separate process before Play, so the message thread never
    // waits on code generation. True when Play may proceed now; false while the compile runs (Play resumes by itself).
    bool ScriptsReadyForPlay();
    void PollScriptPreparation();
    std::unique_ptr<juce::ChildProcess> scriptPrep_;
    std::unique_ptr<juce::TemporaryFile> scriptPrepReport_;
    bool scriptsPreparedForPlay_ = false;
    bool StopRuntime();
    ce::developer::Phase RuntimePhase() const;
    ce::developer::RuntimeOperations RuntimeOperations();
    // Live patching (docs/LIVE_PATCHING.md): the Play world and every game client take the project's current behaviors and
    // plugins. RequestLivePatch queues one for the next message-loop turn (a code write or a Pod save asks for it).
    ce::developer::Value PatchRunningGame();
    void RequestLivePatch();
    bool livePatchQueued_ = false;
    void SetPlaybackStatus(const juce::String& text);
    bool StartDeveloperApi();
    void initialiseDockingWorkspace();
    void openGameClient(bool vr = false);
    void configureGamePresentation();

    // Editor UI/Workflow Overhaul plan, Phase 5: opens (or, if already
    // open, just activates) an independent PodEditorPanel+PodInfoPanel
    // pair for one specific Pod, registered under a unique DockManager id
    // per Pod name -- several different Pods can be open, each its own
    // dock tab, simultaneously (DockManager::registerPanel already
    // supports arbitrary ids; this is just no longer reusing one fixed
    // "pods"/"pod-info" pair the way the single-instance version did).
    // Called from ContentBrowserPanel's onAssetOpened (an existing Pod row
    // clicked), onPodCreated (a new one just made via the Create menu),
    // and propertiesPanel_'s onOpenEditorRequested (object-first: create +
    // attach + open, all in one, if the selected entity had no Pod yet).
    void OpenPodEditor(const juce::String& podName);
    // Wired to a specific instance's tab-close (X) via onCloseRequested --
    // unregisters and destroys just that one pair, not every open Pod.
    void ClosePodEditor(const juce::String& podName);
    void EnsureInputBindingsPanelOpen();
    // Same lazy-registration shape as EnsureInputBindingsPanelOpen -- the
    // View menu's "Lighting" entry can't just activatePanel("lighting")
    // since lightPanel_ is no longer eagerly registered at startup.
    void EnsureLightPanelOpen();
    void EnsureDatabasePanelOpen();
    void EnsureSteamPanelOpen();
    std::unique_ptr<ce::views::SteamPanel> steamPanel_;
    // The Profiler window (docs/PROFILER.md), opened from View > Profiler; DescribeProfile is also editor.profile.
    void EnsureProfilerPanelOpen();
    std::unique_ptr<ce::views::ProfilerPanel> profilerPanel_;
    juce::var DescribeProfile(int traceLimit, const std::string& function = {}, std::int64_t entity = -1);
    // Content layers of the open game (docs/CONTENT_LAYERS.md): the panel and the content.layers Developer API commands share
    // these. The report composes `order` (the saved load order when null); saving composes first and refuses a broken order.
    void EnsureContentLayersPanelOpen();
    juce::var ContentLayerReport(const juce::StringArray* order) const;
    juce::String SaveContentLoadOrder(const juce::StringArray& order);
    std::unique_ptr<ce::views::ContentLayersPanel> contentLayersPanel_;
    std::unique_ptr<ce::views::DatabasePanel> databasePanel_;
    // Same lazy-registration shape again -- an editor for a specific
    // Material asset has no reason to be open before any Material is
    // being edited (this one was missed when Input Bindings/Lighting
    // first got this treatment, a real bug -- Materials was still
    // eagerly registered/shown at startup).
    void EnsureMaterialsPanelOpen();
    void EnsureTerrainPanelOpen();

    // Same lazy-registration shape as the Pod editor pair above, for the
    // (much smaller) Object Definition editor -- opened from
    // ContentBrowserPanel's Object Definitions section (open an existing
    // one, or a newly-created one).
    void EnsureObjectDefinitionPanelOpen();
    void CloseObjectDefinitionPanel();

    void createNewProject();
    void openProject(const juce::String& projectId);
    void saveSessionToDisk(bool userInitiated = false, bool inBackground = false);
    void loadSessionFromDisk();
    bool openActiveGame(juce::String& errorMessage);
    // Consolidate Game/Scene Loading plan, Phase 1: the one place that
    // decides which Game/Scene should be open and actually loads it --
    // openActiveGame/selectGame/selectScene/createGame/createScene's post-
    // creation load all become thin callers of these two instead of each
    // separately re-implementing the same fallback-resolution + UI-sync
    // tail (ResolveProjectAssets/prepareLevel/content-panel rewiring/
    // saveAppSettings).
    //
    // Restores the exact Game/Scene most recently open for the active Suite
    // project. Project recency is never allowed to leak across projects: if
    // this project has no saved active document, it deliberately opens no
    // Game or Scene rather than selecting an arbitrary available one.
    bool LoadLastOpenedGameAndScene(juce::String& errorMessage);
    // Does the actual load once a specific game/scene have been resolved
    // (by LoadLastOpenedGameAndScene, or directly by selectGame/
    // selectScene/createGame/createScene, which already know exactly
    // which game/scene they mean). `scene.id.isEmpty()` is valid and
    // means "set up the game context, but load no scene" -- another real,
    // reachable state (a Game can exist as active with nothing rendering).
    bool LoadGameAndScene(const ce::project::GameDocumentInfo& game, const ce::project::SceneDocumentInfo& scene,
                          juce::String& errorMessage);
    void selectGame(const juce::String& gameId);
    void selectScene(const juce::String& sceneId);
    void showOpenGameDialog();
    void showOpenSceneDialog();
    void createGame();
    void createScene();
    void RenameGame(const juce::String& gameId);
    void RenameScene(const juce::String& gameId, const juce::String& sceneId);


    // Imports the template's starterModelAssetId (if any) from the Engine
    // Pack and places it at the current scene's origin -- the shared tail
    // of createGame()/createScene() once a starter template is chosen. A
    // no-op if the template names no starter model (e.g. "Empty Scene").
    void PlaceStarterContent(const ce::project::StarterGameTemplate& chosenTemplate);
    bool ensureProjectSessionActive(juce::String& errorMessage);
    void saveAppSettings();
    void loadAppSettings();
    void SetEditorAvatar(const juce::String& assetId);
    void ReportStartupProgress(const juce::String& statusText, float progress);
    void FinishStartupProgress(const juce::String& statusText);
    // Called right after projectSession_ becomes valid (new project,
    // opened project, or restored last-opened project) so podCatalog_
    // reflects whatever Pods that project has already saved.
    void loadPodsForActiveProject();

    // Wired to viewport_.onAssetDropped -- Content Browser drags an asset
    // (see ContentBrowserPanel::AssetRow) onto the Scene Viewport, this
    // materializes it (if needed) and places it. A real named member
    // function rather than inline in the constructor's lambda: an inline
    // version of this exact logic reproducibly hit an MSVC parser bug
    // (bare namespace-qualified aggregate-init statements failing with
    // spurious "dependent type name"/"not a namespace" errors, confirmed
    // via bisection -- the same code compiles clean as an ordinary member
    // function, which every other emplace<>-heavy function in this
    // codebase already is).
    void HandleAssetDropped(const juce::String& description, juce::Point<int> localPosition);
    void CreateBuiltIn(ce::scene::BuiltInKind kind);
    // The non-interactive cores of the editor's authoring actions, shared by its UI and the Developer API's scene commands.
    entt::entity CreateBuiltInAt(ce::scene::BuiltInKind kind, ce::engine::Vec3 position);
    // Root of the placed object, or null. `message` holds why it failed, or a note on success (its mesh is still loading).
    entt::entity PlaceAsset(creation::assets::AssetKind kind, const juce::String& id, const juce::String& versionId,
                            const juce::String& displayName, ce::engine::Vec3 position, juce::String& message);
    bool SaveActiveScene(juce::String& error);
    // User and auto saves: the world is captured here (short), the encode, the scene write and the manifest commit run on a
    // worker against a copy of the project session, and the result is adopted back when it finishes. Anything that needs
    // the save done (a synchronous save, opening another scene, closing) calls WaitForSaveIdle first.
    void SaveActiveSceneInBackground(bool userInitiated);
    void WaitForSaveIdle();
    void FinishBackgroundSave();
    struct BackgroundSave {
        std::thread worker;
        std::mutex mutex;
        bool running = false, finished = false, ok = false, again = false, userInitiated = false, againUser = false;
        juce::String error, gameName, sceneName;
        creation::assets::ProjectManifest before;
        creation::assets::ProjectSession session;
    } backgroundSave_;
    // Deletes a scene of a game, as the Content Browser's Delete does; an open scene closes to the game's entry scene.
    bool DeleteScene(const juce::String& gameId, const juce::String& sceneId, juce::String& error);
    bool CreateAndOpenScene(const juce::String& name, const juce::String& templateSceneId, ce::project::SceneDocumentInfo& scene,
                            juce::String& error);
    ce::developer::Value ExecuteSceneCommand(ce::developer::SceneAction action, const ce::developer::Value& arguments);
    // Input Combo Events plan -- re-derives frustHost_'s "input-combos"
    // node library from inputActionSystem_.Bindings().combos. Called
    // whenever the active Game's combo list changes: both game-load call
    // sites (right after inputActionSystem_.LoadForGame) and from
    // InputBindingsPanel after a combo is added/renamed/removed and saved.
    void RefreshComboEventNodes();

    creation::suite::SuiteSettings suiteSettings_;
    creation::suite::SuiteSettingsStore suiteSettingsStore_;
    creation::assets::ProjectSession projectSession_;

    // The VFS service is launched on demand. At cold startup it can register
    // just after this component's first project-open attempt, so retry a
    // bounded number of times instead of leaving the editor in a dead shell.
    bool startupProjectRetryPending_ = false;
    int startupProjectRetryAttempts_ = 0;
    double nextStartupProjectRetrySeconds_ = 0.0;
    bool startupReadyReported_ = false;
    StartupProgressCallback startupProgressCallback_;

    // Makes this process discoverable to CreationSuiteVfsService's idle
    // check (suiteHasAnyOtherLiveApp() in the service's Main.cpp) --
    // without this, the service can never see a live suite app and
    // self-terminates 20s after every on-demand launch, regardless of
    // whether this app is actively using it (root cause of intermittent
    // "Could not write the entry into the project" import failures).
    // Constructed/registered in MainComponent's constructor, held for the
    // app's whole lifetime per this class's own contract.
    creation::services::SuiteProcessRegistration suiteProcessRegistration_;
    ce::project::GameDocumentInfo activeGame_;
    // The active game's databases: authored data in the project, edited through the Developer API and the Database panel.
    void RefreshGameData();
    std::shared_ptr<ce::gamedata::GameDataHost> GameDataHost() const;
    std::shared_ptr<ce::developer::ProjectFiles> ProjectFiles() const;
    std::shared_ptr<ce::gamedata::GameDataHost> gameData_;
    std::shared_ptr<ce::developer::ProjectFiles> projectFiles_;   // guarded by gameDataMutex_
    mutable std::mutex gameDataMutex_;
    // Steam integration of the open game (panel and steam.* Developer API commands). The snapshot is what API threads see.
    std::shared_ptr<ce::steam::EditorSteamService> SteamService();
    std::shared_ptr<ce::steam::EditorSteamService> steamService_;
    ce::steam::EditorSteamService::Game steamGame_;
    ce::project::SceneDocumentInfo activeScene_;
    juce::Array<ce::project::GameDocumentInfo> games_;
    bool projectDirty_ = false;
    juce::ApplicationCommandManager commandManager_;

    ce::engine::World world_;
    // Lives alongside world_ for the app's whole session -- never owned by
    // a dockable panel (Core Architectural Invariant 4, Jolt vendoring
    // plan). AttachToWorld() is called once, in the constructor body.
    ce::physics::PhysicsWorld physicsWorld_;
    ce::interaction::EditorInteraction interactions_ { world_ };
    // The scene's undo history (Interaction/SceneHistory, docs/EDITOR_UNDO.md): every edit path ends in a checkpoint.
    ce::interaction::SceneHistory sceneHistory_ { world_ };
    // Records the scene's changes since the last checkpoint as one undo step (only while the scene is authored, not played).
    void CheckpointScene(const juce::String& label);
    // A checkpoint `delayMs` from now, taken once no mouse button is held (a drag is one step).
    void ScheduleSceneCheckpoint(int delayMs);
    bool UndoSceneEdit();
    bool RedoSceneEdit();
    // The node-graph panel holding the keyboard focus, if any (Edit > Undo goes to it then).
    ce::interaction::GraphUndoTarget* FocusedGraphPanel() const;
    ce::interaction::GraphUndoTarget* GraphPanel(const juce::String& panel, const juce::String& pod);
    double sceneCheckpointDueMs_ = 0.0;
    double lastTypingCheckpointMs_ = 0.0;
    // Watches mouse releases and focus changes anywhere in the editor: the moments an edit has been made.
    class EditInputWatcher;
    std::unique_ptr<EditInputWatcher> editInputWatcher_;
    ce::frust::EngineFrustHost frustHost_ { world_ };
    ce::input::InputActionSystem inputActionSystem_{ ce::input::MakePlatformControllerBackend() };   // gamepads: docs/GAMEPAD.md
    ce::runtime::PossessionService possessionService_ { world_, physicsWorld_, inputActionSystem_ };
    ce::runtime::CameraDirector cameraDirector_;
    ce::frust::EngineFrustHost runtimeFrustHost_ { world_ };
    ce::runtime::RuntimeWorldRunner runtimeWorldRunner_ { world_, physicsWorld_, runtimeFrustHost_ };
    // Named registry of Pods (docs/BEHAVIOR_COMPONENT_MODEL.md, and the
    // Pod Management System plan generalizing it) -- owned here since
    // both PodEditorPanel (editing) and behaviorAttachmentPanel_
    // (attaching a compiled Behavior Pod to a selected entity) need the
    // same catalog.
    ce::frust::PodCatalog podCatalog_;
    // Named registry of reusable "mesh + materials + Pods" object recipes
    // (docs/OBJECT_MODEL.md) -- owned here for the same reason podCatalog_
    // is: both ContentBrowserPanel (browse/create) and
    // ObjectDefinitionEditorPanel (edit) need the same catalog.
    ce::scene::ObjectDefinitionCatalog objectDefinitions_;
    bool isPlaying_ = false;
    bool fixtureRuntime_ = false;
    bool showPlayErrors_ = true;
    juce::String playbackStatus_ = "Editing";
    juce::String developerDiscoveryId_;
    ce::developer::RuntimeCommands runtimeCommands_{RuntimeOperations()};
    std::unique_ptr<ce::developer::DeveloperApi> developerApi_;
    std::unique_ptr<ce::runtime::GameClientWindow> developerFixtureClient_;
    std::unique_ptr<ce::developer::DeveloperApi> developerFixtureClientApi_;
    // Captured once at the first Play press. Pause intentionally retains it
    // so Play resumes; Stop restores it and discards runtime-only changes.
    juce::ValueTree playModeSceneSnapshot_;

    CreationSuiteHeaderBar headerBar_;
    creation::ui::SuiteShellController suiteShellController_;
    std::unique_ptr<juce::MenuBarComponent> menuBar_;

    // --- Scene mode content ---
    // Always-alive host for the 3D viewport's juce::OpenGLContext, living
    // outside the dock tree entirely (a plain child of MainComponent, sent
    // toBack() and *never* setVisible(false)'d) so the context is never
    // torn down by switching away from the Scene Viewport dock tab -- a
    // real, reproduced crash otherwise (stale GPU handles from a recreated
    // context; see apps/CreationEngine/AGENTS.md's Do It Right Rule for why
    // this is the real fix rather than a per-panel workaround).
    //
    // Its bounds are kept in sync with viewport_'s own on-screen position
    // while Scene Viewport is the active tab, and moved off-canvas
    // (syncViewportRenderHost()) the rest of the time -- position, not
    // visibility, is what hides it, because JUCE's GL compositing for an
    // attached context turned out (confirmed by testing, not assumed) to
    // ignore normal 2D paint occlusion: a sibling/parent painting an opaque
    // background over this component's screen region does not hide its
    // rendered output. Must be declared (and constructed) before viewport_,
    // whose constructor takes a reference to it.
    juce::Component viewportRenderHost_;

    ce::ViewportComponent viewport_;

    // Editor UI/Workflow Overhaul plan, Phase 2: the one always-open,
    // selection-driven panel -- replaces the four separate standing panels
    // (Transform, Material Inspector, Behaviors, Lighting) that used to sit
    // here, each independently reading whatever entity was selected.
    ce::PropertiesPanel propertiesPanel_ { world_, interactions_, frustHost_, podCatalog_ };
    ce::views::SceneBuiltinsPanel sceneBuiltinsPanel_;
    ce::views::SceneGraphPanel sceneGraphPanel_ { world_ };

    // Input Binding System plan -- authors the active Game's one
    // InputBindings document. Always-docked, session-lifetime editor, not
    // per-selected-entity (edits inputActionSystem_'s whole loaded set,
    // unrelated to selection) -- so it isn't part of propertiesPanel_ above.
    ce::views::InputBindingsPanel inputBindingsPanel_ { inputActionSystem_, projectSession_ };

    // Global scene lighting (sun + point lights) -- NOT per-entity, so it
    // doesn't belong in propertiesPanel_ above. No longer a standing dock
    // tab (Editor UI/Workflow Overhaul plan); opened lazily from the View
    // menu instead, same treatment as inputBindingsPanel_'s own lazy-open.
    ce::LightPanel lightPanel_;

    // AI1: Import Hub -- real panel, not a placeholder. Declared after
    // viewport_ since its constructor also needs a fully-constructed
    // ViewportComponent&.
    ce::ImportPanel importPanel_;

    // Djehuti Bridge engine-side handoff -- watches the current project's
    // VFS "Imports/" folder (via services/VfsService's existing
    // entryChanged broadcast) and runs a dropped file through the same
    // ImporterRegistry path importPanel_ uses. Declared after viewport_/
    // objectDefinitions_ for the same reason importPanel_ is -- its
    // constructor needs both already built.
    ce::DjehutiImportWatcher djehutiImportWatcher_;

    // The real "Materials" dock panel -- a node graph editor over
    // ce::material's compiler (see MaterialGraphPanel.h). Declared after
    // viewport_ for the same reason as importPanel_ above: its
    // constructor needs a fully-constructed ViewportComponent& to reach
    // the asset catalog it applies compiled materials to.
    ce::views::MaterialGraphPanel materialsPanel_;

    // The terrain tool: one authored terrain shown in the viewport, its debug views, and the dock panel that drives it. The
    // editor owns the terrain; the panel only operates it. Declared after viewport_ and physicsWorld_, which it uses.
    ce::terrain::TerrainEditor terrainEditor_ { world_, physicsWorld_, viewport_ };
    ce::views::TerrainPanel terrainPanel_;
    std::unique_ptr<ce::terrain::TerrainVerification> terrainVerification_;
    std::unique_ptr<ce::terrain::TerrainDemo> terrainDemo_;

    // Tool-local content browser (models/textures/audio this project has
    // imported) -- see docs/architecture/Suite-Asset-Pipeline-Model.md.
    // Declared after importPanel_ for the same reason materialsPanel_ is
    // declared after viewport_: its constructor needs a fully-constructed
    // ImportPanel& to reach the AudioCatalog it evicts from on delete.
    ce::views::ContentBrowserPanel contentBrowserPanel_;
    ce::views::EditorAvatarPanel editorAvatarPanel_;
    juce::String editorAvatarAssetId_ { "EditorMainMale" };

    // The Log window -- a live, filterable view over ce::diagnostics::
    // EngineLog (timestamp/level/category/message). See LogPanel.h.
    ce::views::LogPanel logPanel_;
    // Periodically persists new EngineLog entries to the active project's
    // VFS (Logs/engine.log) -- see its own header. Given &projectSession_
    // once, in the constructor, and never again: ProjectSession::open/
    // createNew always write INTO the same long-lived instance rather
    // than replacing it, so the address never changes even as which
    // project it holds does.
    ce::diagnostics::EngineLogVfsWriter engineLogVfsWriter_;

    // --- Other modes: stand-ins until their milestones land ---
    // Editor UI/Workflow Overhaul plan, Phase 5: one PodEditorPanel +
    // PodInfoPanel pair per currently-open Pod, keyed by Pod name --
    // replaces the old single podEditorPanel_/podInfoPanel_ pair so
    // multiple Pods can be open, each its own dock tab, at once. PodInfoPanel
    // needs a reference to its own PodEditorPanel's live Graph& (Pod Editor
    // UX & Architecture Fixes plan Phase 6), which is why these come as a
    // struct pair rather than two parallel maps.
    struct OpenPodEditorEntry {
        std::unique_ptr<ce::views::PodEditorPanel> editor;
        std::unique_ptr<ce::views::PodInfoPanel> info;
    };
    std::map<juce::String, OpenPodEditorEntry> openPodEditors_;
    // Small mesh-picker + attached-Pods editor for one Object Definition --
    // lazily opened/closed the same way podEditorPanel_/podInfoPanel_ are
    // (EnsureObjectDefinitionPanelOpen/CloseObjectDefinitionPanel), never a
    // standing tab. No node graph -- far simpler than the Pod editor.
    std::unique_ptr<ce::views::ObjectDefinitionEditorPanel> objectDefinitionEditorPanel_;
    ce::PlaceholderPanel serverPanel_ { "Server", "Dedicated server operational view - coming soon" };
    ce::PlaceholderPanel settingsPanel_ { "Settings", "Application settings - coming soon" };

    std::unique_ptr<CreationDock::DockManager> dockManager_;
    std::vector<std::unique_ptr<ce::runtime::GameClientWindow>> gameClients_;
    std::unique_ptr<juce::DocumentWindow> uiDesigner_;
    juce::String uiDesignerGame_;
    int nextClientNumber_ = 1;
    // Compressed forms of the project's textures (docs/ASSET_PIPELINE.md), built in the background as textures arrive or change.
    std::unique_ptr<ce::assets::GpuTextureBuilder> textureBuilder_;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MainComponent)
};
