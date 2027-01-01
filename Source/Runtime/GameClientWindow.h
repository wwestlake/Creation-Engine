#pragma once

#include <array>
#include <optional>
#include <JuceHeader.h>

#include "Gameplay/WorldSession.h"
#include "GameUi/GameUiSession.h"
#include "VR/GameplayVr.h"
#include "Character/EquipmentClient.h"
#include "Character/InventoryView.h"
#include "Deployment/ClientLaunch.h"
#include "Interaction/EditorInteraction.h"
#include "Frust/EngineFrustHost.h"
#include "Audio/RuntimeAudioOutput.h"
#include "Plugins/ClientPresentation.h"
#include "Input/InputActionSystem.h"
#include "Input/XInputControllerBackend.h"
#include "Physics/PhysicsWorld.h"
#include "Render/ViewportComponent.h"
#include "Runtime/RuntimeDeveloperInspection.h"
#include "Runtime/CameraDirector.h"
#include "Runtime/LoadingScreen.h"
#include "Runtime/GameDataRuntime.h"
#include "engine/world.h"

#include <creation/assets/ProjectSession.h>
#include <creation/suite/SuiteSettings.h>

#include "Project/EngineGameDocument.h"

namespace ce::runtime
{

class GameClientContent final : public juce::Component, private juce::Timer
{
public:
    GameClientContent(int clientNumber, juce::ValueTree sceneState, project::GameDocumentInfo game,
                      project::SceneDocumentInfo scene, creation::assets::ProjectSession projectSession,
                      creation::suite::SuiteSettings suiteSettings, bool autoStart, bool requestVr,deployment::ClientLaunch launch={});
    ~GameClientContent() override;
    void Close();
    developer::RuntimeCommands& Commands() { return runtimeCommands_; }
    void SetApplicationBridge(gameui::Session::ApplicationBridge bridge) { gameUi_.setApplicationBridge(std::move(bridge)); }
    // Play in the editor shares the editor's game-data host, so the running world and the editor's database tools see
    // the same authored databases. Without one (a shipped game) the client opens the game's data itself.
    void SetGameDataHost(std::shared_ptr<gamedata::GameDataHost> host) { sharedGameData_ = std::move(host); }
    juce::String LastError() const;
    juce::var Inspect() const;
    bool Launch();
    // Called (on the message thread) if a start deferred until the GL context existed fails.
    std::function<void(const juce::String&)> onLaunchFailed;
    // True once the session has actually started (a start deferred until the GL context exists is not running yet).
    bool IsRunning() const { return phase_==developer::Phase::running; }
    bool CommitAndStop() { return phase_==developer::Phase::stopped || Stop(); }
    // Developer automation of a running client (Developer API game.client.*), so the game can be driven and observed
    // without the operator's mouse and keyboard. InjectDesktop: {actions:{name:perMille}} held until replaced, plus
    // lookX/lookY mouse counts. InspectClient: Inspect() plus the camera and the local player. Capture: the next drawn
    // frame is written as a PNG under logs/captures beside the executable; the path is returned at once.
    bool InjectDesktop(const juce::var& command);
    juce::var InspectClient(const developer::Value& arguments = developer::Object()) const;
    juce::var InspectUiRaw() const { return gameUi_.inspect(); }
    juce::var InspectVrRaw() const { return gameplayVr_.inspect(false); }
    juce::var Capture();
    // Records the next `seconds` of this client's sound mix to logs/captures/client-N-audio-*.wav (written once complete).
    juce::var CaptureAudio(double seconds);
    // Live patching (docs/LIVE_PATCHING.md): the world's behaviors and server/shared plugins, then this client's client/shared
    // plugins, re-read from the project and swapped in where they changed. Between ticks, on the message thread.
    juce::var Patch();
    void resized() override;
    void paint(juce::Graphics& g) override;

private:
    void timerCallback() override;
    bool prepareScripts();
    bool assetsPreloaded();
    bool preloadRequested_ = false;
    void startVrPresentation();
    developer::RuntimeOperations RuntimeOperations();
    bool Start(developer::Source source);
    bool Stop();
    void Tick();
    void PrepareScene();
    void SpawnPlayerCharacters();
    void ShowSceneStatus();
    void updatePlayerCamera();

    int clientNumber_;
    engine::World world_;
    // See MainComponent.h's own physicsWorld_ comment -- same lifetime
    // rule (lives alongside world_, never owned by a dockable panel).
    ce::physics::PhysicsWorld physicsWorld_;
    interaction::EditorInteraction interactions_{ world_ };
    ce::frust::EngineFrustHost frustHost_{ world_ };
    ce::input::InputActionSystem inputActionSystem_{ ce::input::MakePlatformControllerBackend() };   // gamepads: docs/GAMEPAD.md
    RuntimeWorldRunner runtimeWorldRunner_{ world_, physicsWorld_, frustHost_ };
    CameraDirector cameraDirector_;
    std::int64_t cameraTarget_ = -1;
    float crouchBlend_ = 0.0f;
    float leanBlend_ = 0.0f;
    std::optional<std::array<float, 6>> automationCamera_;   // Developer API game.client.input camera
    creation::assets::ProjectSession projectSession_;
    creation::suite::SuiteSettings suiteSettings_;
    project::GameDocumentInfo game_;
    project::SceneDocumentInfo scene_;
    juce::ValueTree initialState_;
    developer::Phase phase_ = developer::Phase::stopped;
    bool fixture_ = false;
    bool startPending_ = false;
    bool vrStarted_ = false;
    std::unique_ptr<juce::ChildProcess> scriptCompiler_;
    std::unique_ptr<juce::TemporaryFile> scriptCompilerReport_;
    developer::RuntimeCommands runtimeCommands_{RuntimeOperations()};
    std::shared_ptr<gamedata::GameDataHost> sharedGameData_;   // the editor's host, when playing in the editor
    GameDataRuntime gameData_;
    std::unique_ptr<gameplay::GameplayStore> gameplayStore_;
    std::unique_ptr<gameplay::WorldSession> authority_;
    juce::String worldSaveRoot_;        // the project entries of a "project"-saved local world; empty otherwise
    juce::File worldSaveDirectory_;     // its SQLite working copy
    bool worldUnsaved_ = false;
    // The game's client and shared plugins: the same host a remote client runs (Plugins/ClientPresentation), here against the
    // local authority's world.
    gameplay::ClientPresentation presentation_{world_};
    RuntimeGameSource presentationSource_;   // what presentation_ was started from, for a live patch
    audio::RuntimeAudioOutput audioOutput_{presentation_.Mixer()};
    juce::String inputMappingError_;
    ViewportComponent viewport_;
    juce::Label hud_;
    ce::runtime::LoadingScreen loading_;
    void reportLoading(float progress);   // moves the loading screen to this fraction and paints it now
    gameui::Session gameUi_;
    vr::GameplayVr gameplayVr_{viewport_,gameUi_};
    character::EquipmentClient equipment_;
    character::InventoryView inventory_;
    bool inventoryKeyDown_ = false;
    std::uint64_t equipmentSocketsRevision_ = 0;
    std::uint64_t vegetationToken_ = ~std::uint64_t{0};
    bool requestVr_{};
    bool headsetFallbackShown_{};
    deployment::ClientLaunch deployment_;
    juce::String launchError_;
    juce::var contentLayers_;   // the content layer report of the last start (docs/CONTENT_LAYERS.md)
    std::atomic<double> tickMsAverage_{0.0};
    juce::uint32 lastPerfLog_{};
    bool startupCostLogged_ = false;
    bool frameOverran_ = false;   // the last timer frame took longer than the timer interval

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(GameClientContent)
};

bool PrepareGameClientScripts(const juce::String& projectId, const juce::String& gameId, juce::String& error);
// The same for an exported game: the Player's own package.
bool PreparePackageScripts(const deployment::Package& package, juce::String& error);

class GameClientWindow final : public juce::DocumentWindow
{
public:
    GameClientWindow(int clientNumber, juce::ValueTree sceneState, project::GameDocumentInfo game,
                     project::SceneDocumentInfo scene, creation::assets::ProjectSession projectSession,
                     creation::suite::SuiteSettings suiteSettings, bool autoStart = true, bool requestVr = false);
    void closeButtonPressed() override;
    developer::RuntimeCommands& Commands();
    void SetGameDataHost(std::shared_ptr<gamedata::GameDataHost> host);
    GameClientContent& Content();

private:
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(GameClientWindow)
};

} // namespace ce::runtime
