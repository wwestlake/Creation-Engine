#include "Scene/GameplayReferenceGrid.h"
#include "Diagnostics/StartupCost.h"
#include "Runtime/ProjectWorldSave.h"
#include "Character/HumanMorph.h"
#include "GameClientWindow.h"
#include "Runtime/ScriptPrecompile.h"
#include "Diagnostics/StartupStatus.h"
#include "Scene/ParticleControl.h"
#include <creation/suite/SuiteStoragePaths.h>

#if !CE_STANDALONE_RUNTIME
#include <creation/ui/CreationSuiteLogos.h>
#endif
#include <juce_cryptography/juce_cryptography.h>
#include <juce_audio_formats/juce_audio_formats.h>

#include "Character/CharacterMotion.h"
#include "Character/CharacterSpawn.h"
#include "Character/OtherBodies.h"
#include "Scene/EngineSceneSerializer.h"
#include "Steam/SteamBridgeImpl.h"
#include "Steam/SteamRuntime.h"
#include "Scene/Components.h"
#include "Render/Scene/Mesh.h"
#include "Character/BodySockets.h"

#include <algorithm>
#include <cmath>
#include <mutex>
#include <set>
#include <unordered_map>

namespace ce::runtime
{

bool PrepareGameClientScripts(const juce::String& projectId, const juce::String& gameId, juce::String& error)
{
    if (RunScriptCompiler({"--project", projectId, "--game", gameId})) return true;
    const auto settings = creation::suite::SuiteSettingsStore{}.load(error);
    creation::assets::ProjectSession session;
    if (!creation::assets::ProjectSession::open(settings, projectId, session, error)) return false;
    juce::Array<project::GameDocumentInfo> games;
    if (!project::EngineGameDocumentStore::loadGames(session, games, error)) return false;
    const auto game = std::find_if(games.begin(), games.end(), [&](const auto& candidate) { return candidate.id == gameId; });
    if (game == games.end()) { error = "Could not find the game to prepare its scripts."; return false; }

    const auto resources = assets::ProjectResources(session);
    return CompileGameScripts(FromProject(std::move(session), *game), resources, *game, error);
}

bool PreparePackageScripts(const deployment::Package& package, juce::String& error)
{
    if (RunScriptCompiler({"--package", package.directory.getFullPathName()})) return true;
    return CompileGameScripts(FromResources(package.resources, package.game), package.resources, package.game, error);
}


GameClientContent::GameClientContent(int clientNumber, juce::ValueTree sceneState,
                                     project::GameDocumentInfo game, project::SceneDocumentInfo scene,
                                     creation::assets::ProjectSession projectSession,
                                     creation::suite::SuiteSettings suiteSettings, bool autoStart, bool requestVr,deployment::ClientLaunch launch)
    : clientNumber_(clientNumber), projectSession_(std::move(projectSession)), suiteSettings_(std::move(suiteSettings)),
      game_(std::move(game)), scene_(std::move(scene)), initialState_(std::move(sceneState)),
      viewport_(world_, interactions_, viewport_), requestVr_(requestVr), deployment_(std::move(launch))
{
    physicsWorld_.AttachToWorld(world_);
    frustHost_.setInputActionSystem(&inputActionSystem_);
    if (deployment_) {
        if (deployment_.gameData) sharedGameData_=deployment_.gameData;
        frustHost_.setSessionParameters(deployment_.sessionParameters); // validated by whoever started the session
        game_.vr=deployment::Presentation(deployment_.package->profile,game_.vr);
        const auto& package=*deployment_.package;
        viewport_.UsePackageAssets(package.resources,deployment_.data.getChildFile("cache").getChildFile(package.contentId.substring(0,16)));
        presentation_.SetCacheDirectory(deployment_.data.getChildFile("world-cache"));
        inputActionSystem_.LoadForGame(package.resources,game_,inputMappingError_,"gameplay");
    } else if (projectSession_.isValid()) {
        const auto envCache = juce::SystemStats::getEnvironmentVariable("DJEHUTI_CLIENT_CACHE_DIR", {});
        if (envCache.isNotEmpty()) presentation_.SetCacheDirectory(juce::File(envCache));
        else presentation_.SetCacheDirectory(juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory().getChildFile("world-cache"));
        inputActionSystem_.LoadForGame(projectSession_, game_, inputMappingError_, "gameplay");
    }

    addAndMakeVisible(viewport_);
    hud_.setColour(juce::Label::textColourId, juce::Colours::white);
    hud_.setColour(juce::Label::backgroundColourId, juce::Colour(0xaa10141a));
    hud_.setJustificationType(juce::Justification::centredLeft);
    addChildComponent(hud_);
    hud_.setVisible(!deployment_);
    gameUi_.attach(viewport_,world_);
    addAndMakeVisible(gameUi_.surface());
    // The Engine's inventory view (docs/EQUIPMENT.md): its buttons become item requests, validated by the server.
    gameUi_.setSystemHandler(character::InventoryView::handlerPrefix,[this](const juce::String& handler,const gameui::Event&) {
        if (!authority_) return;
        if (const auto request=inventory_.handle(gameUi_.runtime(),handler,authority_->Items(),
                                                 items::ItemWorld::EntityContainer(authority_->LocalEntity())))
            authority_->SubmitLocalItemRequest(*request);
    });
    viewport_.onToolPointer=[this,held=false](auto origin,auto direction,bool down) mutable {
        const bool pressed=down && !held;
        held=down;
        if (!pressed || !authority_ || fixture_ || phase_!=developer::Phase::running || gameplayVr_.isDisplayed())
            return false;
        const auto hit=physicsWorld_.CastRay(origin.x,origin.y,origin.z,direction.x,direction.y,direction.z,
                                             game_.vr.reach,&world_,authority_->LocalHandle());
        if (!hit.hit || hit.hitEntity<0) return false;
        juce::String target;
        {
            const std::lock_guard lock(world_.RegistryMutex());
            const auto entity=static_cast<entt::entity>(hit.hitEntity);
            const auto& registry=world_.Registry();
            const auto* collider=registry.try_get<physics::ColliderComponent>(entity);
            if (collider && collider->vrOccluder) return false;
            if (const auto* id=registry.try_get<scene::InstanceId>(entity)) target=id->value;
        }
        if (target.isNotEmpty()) {
            const auto point=origin+direction*hit.distance;
            authority_->SubmitLocalRequest("pointer.activate",target,
                {gameplay::Argument::Number(point.x),gameplay::Argument::Number(point.y),gameplay::Argument::Number(point.z)});
        }
        return false;
    };
    {
        // The game's own loading screen (its <LoadingScreen/> settings, docs/LOADING_SCREEN.md); a game with none gets the
        // Engine's plain one. Images come from the game's assets, from the exported package or from the project.
        std::shared_ptr<gameui::ProjectUi> art;
        if (deployment_) art=std::make_shared<gameui::ProjectUi>(deployment_.package->resources,game_);
        else if (projectSession_.isValid()) art=std::make_shared<gameui::ProjectUi>(projectSession_,game_);
        loading_.configure(game_.loadingScreen,[art](const juce::String& reference,juce::MemoryBlock& data){
            return art && art->resolve(reference,data);
        });
        loading_.setProgress(0.02f);
        viewport_.SetHeadsetTimeoutSeconds(game_.loadingScreen.headsetTimeoutSeconds);
        loading_.setVisible(autoStart && game_.loadingScreen.enabled);
        juce::Logger::writeToLog("Game client: loading screen "+juce::String(loading_.hasBackground() ? "with" : "without")+" artwork, "
            +juce::String(loading_.hasLogo() ? "with" : "without")+" logo image.");
    }
    addChildComponent(loading_);
    gameUi_.runtime().setRequest([this](const auto& action,const auto& target,const juce::var& arguments){
        if (!authority_ || fixture_) return false;
        gameplay::Arguments decoded;
        if (!arguments.isVoid()) {
            auto parsed=gameplay::DecodeArguments(arguments,{});
            if (!parsed) return false;
            decoded=std::move(*parsed);
        }
        return authority_->SubmitLocalRequest(action,target,std::move(decoded));
    });

    // Starting waits for the GL context (see timerCallback) so the asset catalog is populated when the scene loads and
    // characters are spawned; before that, asset resolution is only deferred.
    startPending_ = autoStart;
    ShowSceneStatus();
    startTimerHz(30);
}

GameClientContent::~GameClientContent()
{
    Close();
}

void GameClientContent::Close()
{
    stopTimer();
    if (scriptCompiler_ && scriptCompiler_->isRunning()) scriptCompiler_->kill();
    Stop();
}

developer::RuntimeOperations GameClientContent::RuntimeOperations()
{
    using namespace developer;
    return {
        [this] { return phase_; },
        [this] { return world_.CurrentTick(); },
        [this](Source source) { return Start(source); },
        [this] { phase_ = Phase::paused; },
        [this] { phase_ = Phase::running; return true; },
        [this] { return Stop(); },
        [this] { Tick(); },
        [this] {
            auto diagnostics = RuntimeDiagnostics(runtimeWorldRunner_, world_, fixture_);
            if (authority_) developer::Put(diagnostics, "gameplay", authority_->Diagnostics());
            Put(diagnostics,"gameUi",gameUi_.inspect());
            Put(diagnostics,"vr",gameplayVr_.inspect());
            return diagnostics;
        },
        [this] { return gameUi_.inspect(); },
        [this](const auto& command) { return gameUi_.inject(command); },
        [this] { return gameplayVr_.inspect(); },
        [this](const auto& command) { return gameplayVr_.inject(command); },
        {}, {}, {}, {}, {}, {},
        [this] { return Patch(); }
    };
}

bool GameClientContent::Launch()
{
    // Characters are spawned from the asset catalog as the scene loads, so wait for the GL context; the start then
    // happens on the timer and a failure is reported through onLaunchFailed.
    if (!viewport_.IsGlReady()) {
        startPending_ = true;
        return true;
    }
    try {
        runtimeCommands_.Execute(developer::RuntimeAction::start);
        return true;
    } catch (const developer::Failure& failure) {
        if (LastError().isEmpty()) launchError_=juce::String(failure.message);
        return false;
    }
}
juce::String GameClientContent::LastError() const
{
    if (launchError_.isNotEmpty()) return launchError_;
    if (authority_ && authority_->Error().isNotEmpty()) return authority_->Error();
    return runtimeWorldRunner_.LastError();
}

void GameClientContent::reportLoading(float progress)
{
    ce::diagnostics::StartupStatus::instance().setActivity("Loading the game client (" + std::to_string(static_cast<int>(progress * 100.0f)) + "%)");
    loading_.setProgress(progress);
    loading_.present();
}

bool GameClientContent::prepareScripts()
{
    const auto cache = juce::SystemStats::getEnvironmentVariable("FRUST_JIT_CACHE", "1").toLowerCase();
    // An exported game without content layers ships exactly the scripts its package needs, already compiled
    // (ScriptCacheLocation seeds them): a helper process would only check the package a second time.
    if (deployment_ && deployment_.package->layers.isEmpty() && FindScriptCompiler() == juce::File{}
        && juce::File::getSpecialLocation(juce::File::currentExecutableFile).getSiblingFile("script-cache").isDirectory())
        return true;
    if ((!deployment_ && !projectSession_.isValid()) ||
        cache.startsWithChar('0') || cache.startsWithChar('f') ||
        juce::SystemStats::getEnvironmentVariable("FRUST_JIT_CACHE_DIR", {}).isEmpty())
        return true;
    if (!scriptCompiler_) {
        scriptCompilerReport_ = std::make_unique<juce::TemporaryFile>(".txt");
        scriptCompiler_ = std::make_unique<juce::ChildProcess>();
        const auto exe = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getFullPathName();
        const auto report = scriptCompilerReport_->getFile().getFullPathName();
        // The Player compiles its own package; the editor names the project and game. The child inherits the cache folder.
        const juce::StringArray command = deployment_
            ? juce::StringArray{exe, "--prepare-game-scripts", report, "--data-dir", deployment_.data.getFullPathName()}
            : juce::StringArray{exe, "--prepare-game-scripts", projectSession_.getProjectId(), game_.id, report};
        if (!scriptCompiler_->start(command, 0)) {
            launchError_ = "Could not start the game script compiler.";
            return true;
        }
        loading_.setProgress(-1.0f);   // compiling scripts takes as long as it takes: an animated bar, no percentage
        ce::diagnostics::StartupStatus::instance().setActivity("Compiling the game's scripts (separate process)");
        juce::Logger::writeToLog("[startup] Compiling the game's scripts in a separate process.");
        loading_.present();
        startVrPresentation();
        if (gameplayVr_.wantsSystemMenu()) {
            gameui::Definition splash;
            juce::String error;
            const auto json = R"json({
              "version":1,
              "styles":{"loading":{"fontSize":36,"foreground":"eaf0f5","background":"172029","align":"centre"}},
              "interfaces":[{
                "id":"engine-loading","mode":"world","extent":[640,100],"vrAttachment":"player","vrInteractive":false,
                "origin":[-0.60,1.65,-1.40],"across":[1.20,0,0],"down":[0,-0.19,0],
                "nodes":[{"id":"status","kind":"label","style":"loading","properties":{
                  "x":0,"y":0,"width":640,"height":100,"text":"Loading..."
                }}]
              }]
            })json";
            if (!gameui::decode(json, splash, error) || !gameUi_.open(std::move(splash), {}, false, error))
                juce::Logger::writeToLog(error);
        }
        return false;
    }
    if (scriptCompiler_->isRunning()) return false;
    if (scriptCompiler_->getExitCode() != 0) {
        launchError_ = scriptCompilerReport_->getFile().loadFileAsString();
        if (launchError_.isEmpty()) launchError_ = "The game script compiler exited before finishing.";
    }
    scriptCompiler_.reset();
    scriptCompilerReport_.reset();
    return true;
}

juce::var GameClientContent::Inspect() const
{
    auto result=RuntimeDiagnostics(runtimeWorldRunner_,const_cast<engine::World&>(world_),fixture_);
    developer::Put(result,"lastError",LastError());
    developer::Put(result,"gameUi",gameUi_.inspect());
    developer::Put(result,"vr",gameplayVr_.inspect());
    developer::Put(result,"tick",static_cast<juce::int64>(world_.CurrentTick()));
    developer::Put(result,"presentation",presentation_.Inspect());
    developer::Put(result,"generatedMeshes",viewport_.GeneratedMeshCount());
    developer::Put(result,"installedMaterials",viewport_.MaterialDiagnostics());
    {
        const auto draw=viewport_.LastDrawStats();
        developer::Put(result,"drawCalls",draw.drawCalls);
        developer::Put(result,"instancedDraws",draw.instancedDraws);
        developer::Put(result,"blendedDraws",draw.blendedDraws);
        developer::Put(result,"lights",draw.lights);
        developer::Put(result,"sceneLights",draw.sceneLights);
        developer::Put(result,"sunShadows",draw.sunShadows);
        developer::Put(result,"spotShadows",draw.spotShadows);
        developer::Put(result,"shadowCasterDraws",draw.shadowCasterDraws);
        developer::Put(result,"shadowMs",draw.shadowMicros/1000.0);
        developer::Put(result,"post",draw.postMicros>=0);
        developer::Put(result,"postMs",draw.postMicros>=0 ? draw.postMicros/1000.0 : 0.0);
        developer::Put(result,"postAmbientOcclusion",draw.postAmbientOcclusion!=0);
        developer::Put(result,"postBloomLevels",draw.postBloomLevels);
        developer::Put(result,"particles",draw.particles);
        developer::Put(result,"particleEmitters",draw.particleEmitters);
        developer::Put(result,"particleColliders",draw.particleColliders);
        developer::Put(result,"decals",draw.decals);
        developer::Put(result,"vegetationNear",draw.vegetationNear);
        developer::Put(result,"vegetationFar",draw.vegetationFar);
        developer::Put(result,"vegetationCulled",draw.vegetationCulled);
        developer::Put(result,"vegetationProblems",draw.vegetationProblems);
        developer::Put(result,"waterSurfaces",draw.waterSurfaces);
        developer::Put(result,"underwater",draw.underwater);
        developer::Put(result,"volumes",viewport_.DescribeVolumes());
        developer::Put(result,"animation",viewport_.DescribeAnimation());
        developer::Put(result,"impactMarks",viewport_.ImpactMarkCount());
        developer::Put(result,"runtimeTextures",viewport_.DescribeRuntimeTextures());
        developer::Put(result,"textureStreaming",viewport_.DescribeTextureStreaming());
        developer::Put(result,"contentLayers",contentLayers_);
        developer::Put(result,"assetMemory",viewport_.DescribeAssetMemory());
        developer::Put(result,"drawnObjects",draw.objects);
        developer::Put(result,"meshPassMicros",draw.meshPassMicros);
    }
    {
        // Performance readout for measurement (C-10, O-8-b first slice): frame times of this view and the process's memory.
        const auto frame=viewport_.FrameTimes();
        const auto memory=ReadProcessMemory();
        auto performance=developer::Object();
        developer::Put(performance,"fps",frame.fps);
        developer::Put(performance,"frameMsAverage",frame.frameMsAverage);
        developer::Put(performance,"frameMsP99",frame.frameMsP99);
        developer::Put(performance,"frameMsMax",frame.frameMsMax);
        developer::Put(performance,"renderCpuMsAverage",frame.cpuMsAverage);
        developer::Put(performance,"renderCpuMsMax",frame.cpuMsMax);
        developer::Put(performance,"samples",frame.samples);
        developer::Put(performance,"frames",static_cast<juce::int64>(frame.frames));
        developer::Put(performance,"simulationMsAverage",tickMsAverage_.load());
        developer::Put(performance,"workingSetMB",static_cast<double>(memory.workingSetBytes)/1048576.0);
        developer::Put(performance,"privateMB",static_cast<double>(memory.privateBytes)/1048576.0);
        developer::Put(performance,"peakWorkingSetMB",static_cast<double>(memory.peakWorkingSetBytes)/1048576.0);
        developer::Put(result,"performance",performance);
        // Per-system cost (docs/PROFILER.md): this window's drawn frame; the tick and trace come with RuntimeDiagnostics.
        developer::Put(result,"renderProfile",viewport_.DescribeRenderProfile());
        // The gamepad this client reads (docs/GAMEPAD.md): connected, its XInput slot, and what it reports this tick.
        {
            const auto& pad=inputActionSystem_.Controller();
            auto gamepad=developer::Object();
            developer::Put(gamepad,"connected",pad.IsConnected());
            if(const auto* xinput=dynamic_cast<const input::XInputControllerBackend*>(&pad)) developer::Put(gamepad,"slot",xinput->Slot());
            juce::Array<juce::var> buttons, axes;
            for(int i=0;i<input::XInputControllerBackend::kButtons;++i) if(pad.Button(i)) buttons.add(input::ControllerButtonName(i));
            for(int i=0;i<input::XInputControllerBackend::kAxes;++i) if(pad.AxisPerMille(i)>0) axes.add(input::ControllerAxisName(i)+" "+juce::String(pad.AxisPerMille(i)));
            developer::Put(gamepad,"buttons",buttons);
            developer::Put(gamepad,"axes",axes);
            developer::Put(result,"gamepad",gamepad);
        }
    }
    if (authority_) {
        developer::Put(result,"gameplay",authority_->Diagnostics());
        developer::Put(result,"world",authority_->InspectLocal());
    }
    return result;
}

bool GameClientContent::Start(developer::Source requested)
{
    launchError_.clear();
    fixture_=requested==developer::Source::fixture && !deployment_;
    auto scene=scene_;
    auto source=fixture_ ? DeveloperFixture() : deployment_ ? FromResources(deployment_.package->resources,game_) : FromProject(projectSession_,game_);
    contentLayers_=deployment_ ? deployment_.package->layerReport : source.contentLayers;
    if (fixture_ && !source.game.scenes.isEmpty())
        scene = source.game.scenes.getFirst();
    const auto prepare = [this](juce::String&) { reportLoading(0.68f); PrepareScene(); reportLoading(0.8f); return true; };
    if (fixture_) {
        if (!runtimeWorldRunner_.Start(std::move(source), std::move(scene), {}, prepare)) {
            ShowSceneStatus();
            return false;
        }
    } else {
        if (!authority_) {
            const auto environment = [](const char* key) { return juce::SystemStats::getEnvironmentVariable(key, {}); };
            const auto* profile=deployment_ ? &deployment_.package->profile : nullptr;
            auto worldId=profile ? deployment_.world : environment("DJEHUTI_LOCAL_WORLD");
            if (worldId.isEmpty()) {
                const auto key = projectSession_.getProjectId() + "/" + game_.id;
                const auto hash = juce::SHA256(key.toRawUTF8(), key.getNumBytesAsUTF8()).toHexString();
                worldId = "local-" + hash.substring(0, 32);
            }
            auto provider=profile ? profile->provider : environment("DJEHUTI_LOCAL_PROVIDER");
            if (provider.isEmpty()) provider="memory";
            auto storePath=environment("DJEHUTI_LOCAL_STORE");
            // A local world's session parameters, as a dedicated server takes them with --session-params: a JSON object file.
            if (!profile) {
                const auto parameters=environment("DJEHUTI_LOCAL_SESSION_PARAMS");
                if (parameters.isNotEmpty()) {
                    const juce::File file(parameters);
                    if (!file.existsAsFile() || file.getSize()>64*1024 || !frustHost_.setSessionParameters(file.loadFileAsString().toStdString())) {
                        launchError_="DJEHUTI_LOCAL_SESSION_PARAMS must name a JSON object file of at most 64 KiB.";
                        ShowSceneStatus();
                        return false;
                    }
                }
            }
            if (profile) {
                const auto store=deployment_.data.getChildFile("worlds").getChildFile("local");
                if (provider!="memory" && !deployment::CheckWorldVersion(*deployment_.package,store,worldId,launchError_)) return false;
                storePath=store.getFullPathName();
            }
            // "project": the world is saved in its VFS project; SQLite only holds the working copy.
            if (!profile && provider=="project") {
                const auto base=storePath.isNotEmpty() ? juce::File(storePath)
                    : creation::suite::getCacheDirectory(suiteSettings_).getChildFile("EngineWorlds");
                worldSaveRoot_="engine/saves/"+game_.id+"/"+worldId;
                worldSaveDirectory_=base.getChildFile(worldId);
                if (!RestoreProjectWorld(projectSession_,worldSaveRoot_,worldSaveDirectory_,launchError_)) {
                    worldSaveRoot_.clear();
                    ShowSceneStatus();
                    return false;
                }
                provider="sqlite";
                storePath=worldSaveDirectory_.getFullPathName();
                worldUnsaved_=true;
            }
            gameplay::StoreSettings storage{std::move(worldId),provider,std::move(storePath),30};
            if (sharedGameData_) {
                // The editor owns the host; this world only attaches its runtime databases to it.
                gameData_.host=sharedGameData_;
                const auto schemas=sharedGameData_->Schemas(gamedata::Scope::runtime);
                if (!schemas.empty()) gameData_.runtime=std::make_shared<gamedata::RuntimeGameData>(schemas);
                if (gameData_.runtime) sharedGameData_->AttachRuntime(gameData_.runtime);
                const std::weak_ptr<gamedata::GameDataHost> weak=sharedGameData_;
                gameData_.bridge=std::make_shared<gamedata::FrustDataBridge>([weak]{return weak.lock();},false);
            } else {
                const auto root=deployment_ ? deployment_.data.getChildFile("gamedata")
                    : creation::suite::getCacheDirectory(suiteSettings_).getChildFile("EngineData")
                          .getChildFile(projectSession_.getProjectId()).getChildFile(game_.id);
                auto resources=deployment_ ? deployment_.package->resources : assets::ProjectResources(projectSession_);
                juce::String dataError;
                gameData_=OpenGameData(std::make_shared<ResourcesGameDataVfs>(std::move(resources)),
                    deployment_ ? juce::String(profile->applicationId) : projectSession_.getProjectId(),game_,
                    root.getFullPathName(),provider,false,dataError);
                if (!gameData_) { launchError_=dataError; ShowSceneStatus(); return false; }
            }
            storage.gameData=gameData_.runtime;
            frustHost_.setDataBridge(gameData_.bridge);
            frustHost_.setSteamBridge(steam::MakeSteamBridge());
            gameplayStore_=std::make_unique<gameplay::GameplayStore>(std::move(storage));
            gameplay::SessionPolicy policy;
            // The client drives its characters exactly as Play in Editor does (Character/CharacterMotion.h): the same
            // speeds, the same jump, the same turn-to-heading and animation.
            policy.movementSpeed = character::kRunSpeed;
            policy.jumpSpeed = character::kJumpSpeed;
            policy.spawnCharacters = [this] { SpawnPlayerCharacters(); };
            policy.presentCharacter = [this](std::int64_t entity, float x, float z, float dt) {
                character::PresentCharacter(world_, physicsWorld_, entity, x, z, dt);
            };
            const gameplay::SpatialConfigStrings gameSpatial{ game_.spatial.regionSize, game_.spatial.streamRadius, game_.spatial.neighborhood };
            const gameplay::SpatialConfigStrings profileSpatial = profile
                ? gameplay::SpatialConfigStrings{ profile->regionSize, profile->streamRadius, profile->neighborhood }
                : gameplay::SpatialConfigStrings{};
            const gameplay::SpatialConfigStrings envSpatial{
                environment("DJEHUTI_LOCAL_REGION_SIZE"),
                environment("DJEHUTI_LOCAL_STREAM_RADIUS"),
                environment("DJEHUTI_LOCAL_STREAM_SHAPE")
            };
            const auto spatialConfig = gameplay::ResolveSpatialConfig(
                gameSpatial, profile ? &profileSpatial : nullptr, &envSpatial);
            if (spatialConfig.regionSize.isNotEmpty()) {
                if (!gameplay::ConfigureSpatialSettings(policy.spatial, spatialConfig.regionSize,
                        spatialConfig.streamRadius, spatialConfig.neighborhood)) {
                    launchError_ = "Invalid spatial streaming settings (regionSize='" + spatialConfig.regionSize
                        + "', streamRadius='" + spatialConfig.streamRadius
                        + "', neighborhood='" + spatialConfig.neighborhood + "').";
                    juce::Logger::writeToLog(launchError_);
                    ShowSceneStatus();
                    return false;
                }
            }
            authority_ = std::make_unique<gameplay::WorldSession>(world_, physicsWorld_, frustHost_,
                runtimeWorldRunner_, *gameplayStore_, std::move(policy));
        }
        const auto presentationSource = source;
        presentationSource_ = source;
        if (!authority_->Start(std::move(source), std::move(scene), initialState_, prepare) || !authority_->AdmitLocal()) {
            authority_->Stop();
            ShowSceneStatus();
            return false;
        }
        reportLoading(0.86f);
        {
            // The client and shared plugins run exactly as in a remote client; a plugin that cannot load stops the start,
            // as a server plugin does.
            juce::String pluginError;
            // A game with the steam plugin: the plugin runs Steamworks here exactly as in a remote client; the exported
            // player reports its Steam state beside its data so a development launch can read it.
            auto steamStatus = juce::SystemStats::getEnvironmentVariable("DJEHUTI_STEAM_STATUS", {});
            if (steamStatus.isEmpty() && deployment_) steamStatus = deployment_.data.getChildFile("steam-status.json").getFullPathName();
            presentation_.SetSteamStatusFile(steamStatus.toStdString());
            if (!presentation_.Start(presentationSource, pluginError)) {
                authority_->Stop();
                launchError_ = pluginError;
                juce::Logger::writeToLog(pluginError);
                ShowSceneStatus();
                return false;
            }
            presentation_.SetEnvironmentSink([this](const std::string& key, double value) { viewport_.SetPresentationValue(key, value); });
            presentation_.SetMarkSink([this](std::int64_t id, const std::string& decal, const std::array<float, 3>& point,
                                             const std::array<float, 3>& normal, float size, float lifetime) {
                viewport_.AddImpactMark(id, juce::String(decal), point, normal, size, lifetime);
            });
            presentation_.SetMarkClearSink([this] { viewport_.ClearImpactMarks(); });
            viewport_.ConnectRuntimeTextures(presentation_); viewport_.ConnectMeshBounds(presentation_); viewport_.ConnectEnvironment(presentation_);
            presentation_.SetHapticSink([this](int hand, float amplitude, float seconds) { return viewport_.QueueGameplayHaptic(hand, amplitude, seconds); });
            presentation_.SetVfxSink([this](const std::string& action, const std::string& emitter, int count, const std::array<float, 3>& position) {
                const auto parsed = scene::ParticleActionFromName(action);
                if (!parsed) return;
                std::lock_guard<std::mutex> lock(world_.RegistryMutex());
                const auto entity = scene::FindEntityByNameOrInstanceId(world_.Registry(), juce::String(emitter));
                if (entity != entt::null)   // "rate" carries its value in the position slot
                scene::ControlParticles(world_.Registry(), entity, *parsed, count, position, *parsed == scene::ParticleAction::rate ? position[0] : 0.0);
            });
            presentation_.SetCameraSink([this](engine::Vec3 position, engine::Vec3 forward, bool active) {
                if (!active) return;
                const juce::Vector3D<float> eye(position.x, position.y, position.z);
                viewport_.SetDirectedCameraPose(eye, eye + juce::Vector3D<float>(forward.x, forward.y, forward.z));
            });
            // An in-world Exit closes the window that holds this game, as its close button would (the Player then quits).
            presentation_.SetLeaveSink([safe = juce::Component::SafePointer<juce::Component>(this)] {
                if (safe == nullptr) return;
                if (auto* window = dynamic_cast<juce::DocumentWindow*>(safe->getTopLevelComponent())) window->closeButtonPressed();
            });
            presentation_.Baseline(static_cast<std::int64_t>(world_.CurrentTick()));
        }
    }
    phase_ = developer::Phase::running;
    viewport_.SetPlaying(true);
    startVrPresentation();
    gameplayVr_.recenter();
    reportLoading(1.0f);
    loading_.setVisible(false);
    gameUi_.clear();
    auto assets=deployment_ ? std::make_shared<gameui::ProjectUi>(deployment_.package->resources,game_)
        : std::make_shared<gameui::ProjectUi>(projectSession_,game_);
    gameui::Definition ui;
    juce::String uiError;
    const bool demo=fixture_ &&
        juce::SystemStats::getEnvironmentVariable("DJEHUTI_DEV_GAME_UI_FIXTURE",{})=="1";
    if (demo) {
        ui=gameui::demonstration();
        const bool anchorFixture=juce::SystemStats::getEnvironmentVariable("DJEHUTI_DEV_UI_ANCHOR_FIXTURE",{})=="1";
        if (anchorFixture) {
            for (auto& canvas : ui.interfaces)
                if (canvas.mode=="world") canvas.anchor="ui-anchor";
        }
    }
    const bool loaded=demo || assets->load(ui,uiError);
    if (!loaded) { juce::Logger::writeToLog(uiError); ui=gameui::Definition{}; }
    const auto packageError=loaded ? juce::String{} : "ui/interfaces.json: "+uiError;
    // Every VR session gets the Engine's system menu, with or without the game's own interfaces.
    if (gameplayVr_.wantsSystemMenu()) vr::SystemMenu::AddTo(ui);
    // Every game gets the Engine's inventory view, with or without interfaces of its own.
    character::InventoryView::AddTo(ui);
    gameUi_.useStrings(*assets);
    if (demo && juce::SystemStats::getEnvironmentVariable("DJEHUTI_DEV_STRINGS_FIXTURE",{})=="1") {
        gameui::localizeDemonstration(ui);
        gameUi_.localizer().SetTable(gameui::demonstrationStrings());
    }
    {
        if (!gameUi_.open(std::move(ui),[assets](const auto& ref,auto& data){return assets->resolve(ref,data);},demo,uiError))
            juce::Logger::writeToLog(uiError);
    }
    if (packageError.isNotEmpty()) gameUi_.setPackageError(packageError);
    ShowSceneStatus();
    return true;
}

void GameClientContent::startVrPresentation()
{
    if (vrStarted_) return;
    vrStarted_ = true;
    auto settings=game_.vr;
    // A developer run of the editor (DJEHUTI_DEV_VR_FIXTURE=1) simulates the headset for the fixture and for the authored
    // game alike, so the VR input path (rig, session, physics) can be driven and measured without a headset.
    const bool simulated=(!deployment_ && requestVr_ && vr::SimulationEnabled()) || (fixture_ && vr::SimulationEnabled())
        || (deployment_ && deployment_.simulated);
    if (simulated) settings.presentation=engine::vr::Presentation::both;
    // The player's own VR control choices (system menu > Settings): beside the installed game's writable data, or in
    // the project beside the game while running from the editor.
    if (deployment_) {
        const auto file=deployment_.data.getChildFile("player").getChildFile("vr-controls.xml");
        gameplayVr_.setPreferences({[file]{return file.existsAsFile() ? file.loadFileAsString() : juce::String{};},
            [file](const juce::String& text){
                if (text.isEmpty()) { file.deleteFile(); return; }
                if (file.getParentDirectory().createDirectory()) file.replaceWithText(text);
            }});
    } else {
        const auto entry="engine/games/"+game_.id+"/player/vr-controls.xml";
        gameplayVr_.setPreferences({[this,entry]{
                juce::MemoryBlock data;
                return projectSession_.containsEntry(entry) && projectSession_.readEntry(entry,data) ? data.toString() : juce::String{};
            },
            [this,entry](const juce::String& text) {
                if (text.isEmpty()) { projectSession_.removeEntry(entry); return; }
                projectSession_.writeEntry(entry,juce::MemoryBlock(text.toRawUTF8(),text.getNumBytesAsUTF8()));
            }});
    }
    gameplayVr_.start(settings,requestVr_ || simulated || settings.presentation==engine::vr::Presentation::immersive,simulated);
}

juce::var GameClientContent::Patch()
{
    const auto report = runtimeWorldRunner_.Patch();
    auto result = report.Describe();
    if (phase_ != developer::Phase::stopped) {
        const auto counts = presentation_.Patch(presentationSource_, static_cast<std::int64_t>(world_.CurrentTick()));
        auto* object = result.getDynamicObject();
        object->setProperty("clientPatched", counts.patched);
        object->setProperty("clientUnchanged", counts.unchanged);
        object->setProperty("clientFailed", counts.failed);
        juce::Array<juce::var> lines;
        for (const auto& line : counts.modules) lines.add(line);
        object->setProperty("clientModules", lines);
    }
    return result;
}

bool GameClientContent::Stop()
{
    presentation_.Stop();
    presentationSource_ = {};
    cameraDirector_.detach();
    cameraTarget_ = -1;
    viewport_.ClearDirectedCameraPose();
    viewport_.SetGameLook(false);
    viewport_.SetSelfEntity(-1);
    viewport_.ExitPossessedMode();
    viewport_.SetPlaying(false);
    if (authority_ && !fixture_) {
        if (!authority_->Stop()) { ShowSceneStatus(); return false; }
    } else {
        runtimeWorldRunner_.Stop();
    }
    gameplayVr_.stop();
    vrStarted_ = false;
    gameUi_.clear();
    phase_ = developer::Phase::stopped;
    // The stopped world has committed its last checkpoint, so its files are still and can be put in the project.
    if (worldUnsaved_ && worldSaveRoot_.isNotEmpty()) {
        juce::String error;
        if (SaveProjectWorld(projectSession_, worldSaveRoot_, worldSaveDirectory_, error)) worldUnsaved_ = false;
        else juce::Logger::writeToLog("The world was not saved in the project: " + error);
    }
    return true;
}

void GameClientContent::PrepareScene()
{
    const diagnostics::StartupCost::Scope startupCost("asset resolve and decode");
    if (deployment_ || projectSession_.isValid())
        viewport_.ResolveProjectAssets(projectSession_, suiteSettings_);
}

// The start waits for scripts, then for the start scene's assets to load on the viewport's worker, one timer turn at a
// time, so the window keeps answering behind the loading screen. Start then finds them in the catalog.
bool GameClientContent::assetsPreloaded()
{
    if (preloadRequested_) return !viewport_.AssetResolveBusy();
    if (!prepareScripts()) return false;
    preloadRequested_ = true;
    if (launchError_.isNotEmpty() || (!deployment_ && !projectSession_.isValid())) return true;
    reportLoading(0.4f);
    const auto source = deployment_ ? FromResources(deployment_.package->resources, game_) : FromProject(projectSession_, game_);
    auto scene = std::make_shared<engine::World>();
    auto state = initialState_;
    juce::String error;
    if (!state.isValid() && (!source.readScene || !source.readScene(scene_, state, error))) return true;   // Start reports it
    if (!project::EngineGameDocumentStore::restoreSceneState(*scene, scene_, state)) return true;
    viewport_.PreloadSceneAssets(std::move(scene), projectSession_, suiteSettings_);
    return false;
}

void GameClientContent::SpawnPlayerCharacters()
{
    // One character per player slot: restored roots get their body again, Player Starts without one spawn it
    // (Character/CharacterSpawn.h), the same way Play in Editor does.
    character::SpawnPlayerCharacters(world_, viewport_.Catalog(), [](const juce::String& problem) { juce::Logger::writeToLog(problem); });
}

void GameClientContent::ShowSceneStatus()
{
    const auto runtimeError = authority_ && authority_->Error().isNotEmpty()
        ? authority_->Error() : runtimeWorldRunner_.LastError();
    if (runtimeError.isNotEmpty()) {
        hud_.setText(runtimeError, juce::dontSendNotification);
        return;
    }
    hud_.setText(inputMappingError_.isEmpty()
                     ? "CLIENT " + juce::String(clientNumber_) + "  |  " + runtimeWorldRunner_.Game().name
                         + " / " + runtimeWorldRunner_.Scene().name
                     : "INPUT MAPPING ERROR: " + inputMappingError_,
                 juce::dontSendNotification);
}

void GameClientContent::resized()
{
    viewport_.setBounds(getLocalBounds());
    hud_.setBounds(12, 12, 250, 28);
    loading_.setBounds(getLocalBounds());
    gameUi_.surface().setBounds(getLocalBounds());
}

void GameClientContent::paint(juce::Graphics& g)
{
    g.fillAll(juce::Colour(0xff0b0e12));
}

void GameClientContent::timerCallback()
{
    // A simulation frame that outlasts the timer interval (Debug builds, heavy worlds) leaves the next timer message always
    // due, and Windows never gets to the window's input and paint messages ("Not Responding"). Give up one turn for them.
    if (frameOverran_ && viewport_.GameplayVRFrame().state != engine::vr::SessionState::running) {
        frameOverran_ = false;
        return;
    }
    const auto frameStart = std::chrono::steady_clock::now();
    const juce::ScopeGuard frameTimer{[this, frameStart] {
        frameOverran_ = std::chrono::steady_clock::now() - frameStart > std::chrono::milliseconds(getTimerInterval());
    }};
    if (startPending_ && viewport_.IsGlReady() && assetsPreloaded()) {
        startPending_ = false;
        reportLoading(0.5f);
        if (launchError_.isNotEmpty() || !Launch()) {
            gameUi_.clear();
            gameplayVr_.stop();
            vrStarted_ = false;
            loading_.setStatus("Could not start " + game_.name);
            loading_.setProgress(0.0f);
            ShowSceneStatus();
            if (onLaunchFailed) onLaunchFailed(LastError());
        }
    }
    if (startPending_ && vrStarted_) gameplayVr_.update({}, 0);
    if (phase_ == developer::Phase::running)
        Tick();
    if (phase_!=developer::Phase::stopped || (startPending_ && vrStarted_)) gameUi_.update();
    if (phase_==developer::Phase::running && game_.vr.presentation==engine::vr::Presentation::immersive) {
        const auto state=viewport_.GameplayVRFrame();
        const bool running=state.state==engine::vr::SessionState::running;
        // No headset (the lookup failed or timed out): say so and let the desktop controls play the game.
        const bool noHeadset=!running && !state.error.empty();
        gameplayVr_.setDesktopFallback(noHeadset);
        if (noHeadset != headsetFallbackShown_) {
            headsetFallbackShown_=noHeadset;
            juce::Logger::writeToLog(noHeadset ? "Game client: no headset ("+juce::String(state.error)+"); playing on the desktop."
                                               : "Game client: headset found; leaving the desktop fallback.");
        }
        hud_.setVisible(!deployment_ || noHeadset);
        hud_.setBounds(12, 12, noHeadset ? 620 : 250, 28);
        hud_.setText(running ? "VR session active"
                     : noHeadset ? "No headset found - playing on the desktop. " + juce::String(state.error)
                     : "Waiting for an OpenXR headset", juce::dontSendNotification);
    }
    viewport_.PublishFrameSnapshot();
    viewport_.repaint();
    // A running game records its frame cost every 10 s, so a shipped build can be measured from its log.
    if (const auto now = juce::Time::getMillisecondCounter(); phase_ == developer::Phase::running && now - lastPerfLog_ >= 10000) {
        lastPerfLog_ = now;
        const auto frame = viewport_.FrameTimes();
        juce::Logger::writeToLog("[perf] fps " + juce::String(frame.fps, 1) + ", frame ms avg " + juce::String(frame.frameMsAverage, 1)
            + " p99 " + juce::String(frame.frameMsP99, 1) + " max " + juce::String(frame.frameMsMax, 1)
            + ", render cpu ms " + juce::String(frame.cpuMsAverage, 1) + ", simulation ms " + juce::String(tickMsAverage_.load(), 1)
            + ", memory MB " + juce::String(static_cast<double>(ReadProcessMemory().workingSetBytes) / 1048576.0, 0));
        if (!startupCostLogged_) { startupCostLogged_ = true; juce::Logger::writeToLog("[startup] costs: " + juce::String(diagnostics::StartupCost::Summary())); }
    }
}

void GameClientContent::Tick()
{
    const auto tickStart=std::chrono::steady_clock::now();
    const juce::ScopeGuard tickTimer{[this,tickStart]{
        const auto ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-tickStart).count();
        tickMsAverage_.store(tickMsAverage_.load()*0.95+ms*0.05);   // smoothed simulation-frame cost
    }};
    if (!fixture_)
        inputActionSystem_.PollOncePerFrame(!gameUi_.surface().blocksGameplay() &&
            juce::TopLevelWindow::getActiveTopLevelWindow() == getTopLevelComponent());
    const RuntimeWorldRunner::Hooks hooks{
        [this](float) { updatePlayerCamera(); },
        [this] {
            cameraDirector_.detach();
            cameraTarget_ = -1;
            viewport_.ClearDirectedCameraPose();
            viewport_.ExitPossessedMode();
        },
        [this] {
            PrepareScene();
            ShowSceneStatus();
            gameplayVr_.recenter();   // a VR player faces the way the new scene placed them
            // The scene replaced the world's contents: the client plugins rebuild what they made, as after a baseline.
            presentation_.Baseline(static_cast<std::int64_t>(world_.CurrentTick()));
        },
        {}
    };
    if (!authority_ || fixture_) {
        gameplayVr_.update({},0);
        runtimeWorldRunner_.Tick(hooks);
        return;
    }
    const auto level = [this](const char* name) { return inputActionSystem_.GetActionValuePerMille(name); };
    // Same pacing as Play in Editor: walk by default, run while Sprint is held. The session scales a full-strength input to
    // its run speed, so a walk is that input at the walk/run speed ratio. Normalise first so diagonals are no faster.
    float sideways = static_cast<float>(level("MoveRight") - level("MoveLeft"));
    float forwards = static_cast<float>(level("MoveForward") - level("MoveBackward"));
    {
        const float strength = std::hypot(sideways, forwards);
        const float pace = inputActionSystem_.IsActionActive("Sprint") ? 1.0f : character::kWalkSpeed / character::kRunSpeed;
        const float scale = (strength > 1000.0f ? 1000.0f / strength : 1.0f) * pace;
        sideways *= scale;
        forwards *= scale;
    }
    const auto view = viewport_.CameraForward();
    const float yaw = std::atan2(view.x, -view.z);
    engine::Vec3 anchor{};
    float playerYaw{};
    float vrEyeAhead = game_.vr.eyeAhead;
    const auto handle=authority_->LocalHandle();
    {
        std::lock_guard lock(world_.RegistryMutex());
        if (handle>=0) {
            const auto entity = static_cast<entt::entity>(handle);
            if (const auto* transform=world_.Registry().try_get<engine::Transform>(entity)) {
                anchor=transform->position;
                playerYaw=transform->eulerRotationRadians.y;
            }
            character::EyePoint eye;
            if (character::CharacterEye(world_.Registry(), entity, game_.vr.eyeUp, game_.vr.eyeAhead, eye))
                vrEyeAhead = eye.ahead;
        }
    }
    gameplayVr_.setEyeAhead(vrEyeAhead);
    const auto immersive=gameplayVr_.update(anchor,playerYaw,{
        [this](const auto& tracking){authority_->SubmitLocalTracking(tracking);},
        [this](auto command,int hand,const auto&){return authority_->SubmitLocalVrRequest(command,hand);},
        [this]{return authority_->LocalVrResult();},
        [this](const juce::String& name,int hand,const auto&){return authority_->SubmitLocalVrRequest(engine::vr::Command::action,hand,name);},
        [this,handle](engine::Vec3 origin,engine::Vec3 direction,float reach) -> std::optional<vr::GameplayVr::SurfaceHit> {
            const auto hit=physicsWorld_.CastRay(origin.x,origin.y,origin.z,direction.x,direction.y,direction.z,
                                                 reach,&world_,handle);
            if (!hit.hit) return {};
            const std::lock_guard lock(world_.RegistryMutex());
            const auto entity=static_cast<entt::entity>(hit.hitEntity);
            const auto& registry=world_.Registry();
            const auto* body=registry.try_get<physics::RigidBodyComponent>(entity);
            const auto* collider=registry.try_get<physics::ColliderComponent>(entity);
            const bool action=body && (!collider || !collider->vrOccluder);
            return vr::GameplayVr::SurfaceHit{hit.distance,action,action && body->motionType==physics::MotionType::Dynamic,
                hit.normalY,body && body->motionType==physics::MotionType::Dynamic};
        }
    });
    const gameplay::Input desktop{juce::jlimit(-1000, 1000, juce::roundToInt(sideways * std::cos(yaw) + forwards * std::sin(yaw))),
                             juce::jlimit(-1000, 1000, juce::roundToInt(sideways * std::sin(yaw) - forwards * std::cos(yaw))),
                             inputActionSystem_.IsActionActive("Jump")};
    authority_->SubmitLocal(immersive.value_or(desktop));
    {
        // Desktop equipment actions (docs/EQUIPMENT.md): EquipSlot1-9, Holster, Drop.
        const auto pressed = [this, immersive = immersive.has_value()](const juce::String& action) {
            return !immersive && inputActionSystem_.WasActionPressed(action);
        };
        for (const auto& request : equipment_.UpdateDesktop(authority_->LocalEntity(), authority_->Items(), pressed))
            authority_->SubmitLocalItemRequest(request);
        // PickUp (F): the item lying in the world that the view is on. Inventory (I): the inventory view. While the view
        // is open it holds the keyboard, so I closes it here too.
        if (pressed("PickUp")) {
            items::ItemId candidate = 0;
            {
                std::lock_guard lock(world_.RegistryMutex());
                const auto eye = viewport_.CameraPosition(), look = viewport_.CameraForward();
                candidate = character::EquipmentClient::PickCandidate(world_.Registry(), authority_->Items(), { eye.x, eye.y, eye.z }, { look.x, look.y, look.z });
            }
            if (const auto request = character::EquipmentClient::DesktopPickUp(authority_->LocalEntity(), authority_->Items(), candidate))
                authority_->SubmitLocalItemRequest(*request);
        }
        const bool iDown = juce::KeyPress::isKeyCurrentlyDown('I') && juce::TopLevelWindow::getActiveTopLevelWindow() == getTopLevelComponent();
        const bool closeKey = inventory_.isOpen(gameUi_.runtime()) && iDown && !inventoryKeyDown_ && !gameUi_.surface().hasKeyboardFocus(true);
        inventoryKeyDown_ = iDown;
        if (pressed("Inventory") || closeKey)
            inventory_.toggle(gameUi_.runtime(), authority_->Items(), items::ItemWorld::EntityContainer(authority_->LocalEntity()));
        inventory_.refresh(gameUi_.runtime(), authority_->Items(), items::ItemWorld::EntityContainer(authority_->LocalEntity()));
    }
    if (!immersive && inputActionSystem_.WasActionPressed("Interact")) {
        gameplay::Arguments args;
        juce::String target;
        entt::entity picked=entt::null;
        juce::Vector3D<float> rayStart,rayDirection;
        std::int64_t hitEntity=-1;
        if (viewport_.PickAt(viewport_.getMouseXYRelative().toFloat(),picked,rayStart,rayDirection)) {
            const auto hit=physicsWorld_.CastRay(rayStart.x,rayStart.y,rayStart.z,rayDirection.x,rayDirection.y,
                                                 rayDirection.z,game_.vr.reach,&world_,handle);
            if (hit.hit) {
                hitEntity=hit.hitEntity;
                const auto point=rayStart+rayDirection*hit.distance;
                args={gameplay::Argument::Number(point.x),gameplay::Argument::Number(point.y),gameplay::Argument::Number(point.z)};
            }
        }
        {
            std::lock_guard lock(world_.RegistryMutex());
            const auto entity = hitEntity>=0 ? static_cast<entt::entity>(hitEntity) : interactions_.selected();
            const auto& registry = world_.Registry();
            if (registry.valid(entity))
                if (const auto* id = registry.try_get<scene::InstanceId>(entity)) target = id->value;
        }
        if (target.isNotEmpty()) authority_->SubmitLocalRequest("interact", target,std::move(args));
    }
    authority_->Tick(hooks);
    character::RefreshCharacterBodies(world_, viewport_.Catalog(), [](const juce::String& problem) { juce::Logger::writeToLog(problem); });
    gameUi_.runtime().setPublished(authority_->PublishedApplication());
    // Drained every frame. Engine events (effects, impact marks, sounds, haptics) are handled with or without client
    // plugins; the plugins' own hooks run only when there are some.
    presentation_.Events(authority_->TakeLocalEvents());
    if (presentation_.Mixer().VoiceCount() > 0) audioOutput_.Open();   // the sound device is claimed only once something plays
    const auto look = viewport_.CameraForward();
    // The listener is where the view is (the camera's eye), so what is heard matches what is seen: zones, walls, volumes.
    const auto ear = viewport_.CameraPosition();
    presentation_.Listener({ear.x, ear.y, ear.z}, {look.x, look.y, look.z});
    if (presentation_.Active())
        presentation_.Frame(static_cast<std::int64_t>(world_.CurrentTick()), authority_->PublishedApplication(), anchor);
}

void GameClientContent::updatePlayerCamera()
{
    if (!authority_) return;
    if (automationCamera_) {
        const auto& v = *automationCamera_;
        viewport_.SetDirectedCameraPose({ v[0], v[1], v[2] }, { v[3], v[4], v[5] });
        return;
    }
    const auto subject = authority_->LocalHandle();
    if (subject < 0) return;
    if (subject != cameraTarget_) {
        cameraTarget_ = subject;
        crouchBlend_ = 0.0f;
        leanBlend_ = 0.0f;
        // Desktop play: first person with mouse look by default (the game's desktopCamera setting chooses follow).
        cameraDirector_.setMode(game_.vr.desktopFirstPerson ? CameraMode::firstPerson : CameraMode::follow);
        cameraDirector_.attach(subject);
        viewport_.EnterPossessedMode();
        viewport_.SetGameLook(true, game_.vr.lookSensitivity);
    }
    if (inputActionSystem_.WasActionPressed("CameraMode")) cameraDirector_.cycleMode();

    const bool vrRunning = gameplayVr_.isDisplayed() && viewport_.GameplayVRFrame().state == engine::vr::SessionState::running;
    const bool eyes = cameraDirector_.mode() == CameraMode::firstPerson || vrRunning;
    // First-person body visibility (docs/PLAYER_BODY.md): when firstPersonBody is true, the local player sees their own
    // animated body with only the head collapsed by BodyPose::hideHead; when false, the whole body is hidden locally.
    viewport_.SetSelfEntity((eyes && !game_.vr.firstPersonBody) ? subject : -1);

    const auto approach = [](float current, float target, float step) {
        return current < target ? std::min(target, current + step) : std::max(target, current - step);
    };
    const float crouchTarget = (!vrRunning && inputActionSystem_.IsActionActive("Crouch")) ? 1.0f : 0.0f;
    const float leanTarget = vrRunning ? 0.0f
        : (inputActionSystem_.IsActionActive("LeanRight") ? 1.0f : 0.0f) - (inputActionSystem_.IsActionActive("LeanLeft") ? 1.0f : 0.0f);
    crouchBlend_ = approach(crouchBlend_, crouchTarget, 0.25f);
    leanBlend_ = approach(leanBlend_, leanTarget, 0.25f);
    const float crouchMeters = crouchBlend_ * game_.vr.crouchDepth;
    const float leanMeters = leanBlend_ * game_.vr.leanDistance;

    character::EyePoint eye{ 1.55f + game_.vr.eyeUp, game_.vr.eyeAhead };
    float eyeUpScaled = game_.vr.eyeUp;
    {
        std::lock_guard lock(world_.RegistryMutex());
        const auto entity = static_cast<entt::entity>(subject);
        auto& registry = world_.Registry();
        if (registry.valid(entity)) {
            if (character::CharacterEye(registry, entity, game_.vr.eyeUp, game_.vr.eyeAhead, eye)) {
                if (const auto* inst = registry.try_get<scene::CharacterInstanceRef>(entity)) {
                    const float hs = juce::jlimit(ce::character::kMinimumBodyHeightScale, 1.25f, static_cast<float>(inst->state.getWithDefault("bodyHeightScale", 1.0)));
                    eyeUpScaled = game_.vr.eyeUp * hs;
                }
            }
            if (const auto* transform = registry.try_get<engine::Transform>(entity)) {
                const auto feet = transform->position;
                viewport_.SetPossessedFeetPosition(scene::ToJuceVector3D(feet));
                auto& body = registry.get_or_emplace<scene::BodyPose>(entity);
                for (auto& hand : body.hands) hand.active = false;
                if (!eyes || !game_.vr.firstPersonBody) {
                    body.active = false;
                    body.hideHead = false;
                } else if (vrRunning && gameplayVr_.bodyTracking().headValid) {
                    const auto calibration = gameplayVr_.bodyCalibration(feet.y, eye.height);
                    character::PoseBodyFromTracking(body, gameplayVr_.bodyTracking(), {}, eye.ahead, eyeUpScaled, true,
                                                    gameplayVr_.handCurls(), &calibration);
                } else {
                    const auto camFwd = viewport_.CameraForward();
                    const auto levelRaw = juce::Vector3D<float>{ camFwd.x, 0.0f, camFwd.z };
                    const auto level = levelRaw.length() > 1.0e-4f ? levelRaw.normalised() : juce::Vector3D<float>{ 0.0f, 0.0f, -1.0f };
                    const auto right = juce::Vector3D<float>{ -level.z, 0.0f, level.x };
                    body.active = true;
                    body.hideHead = true;
                    body.maxCrouch = std::max(0.6f, game_.vr.crouchDepth + 0.15f);
                    body.maxLean = std::max(0.35f, game_.vr.leanDistance + 0.05f);
                    body.head = { feet.x + right.x * leanMeters, feet.y + (eye.height - eyeUpScaled) - crouchMeters, feet.z + right.z * leanMeters };
                    body.look = { camFwd.x, camFwd.y, camFwd.z };
                    body.facing = { level.x, 0.0f, level.z };
                }
                if (!body.active) body.armsSolved = 0;
                // The stand-in gloves show only while the body's own arms do not reach (docs/PLAYER_BODY.md §5).
                viewport_.SetBodyHands(body.active && body.armsSolved > 0);
            }
        }
        if (authority_) character::PoseOtherBodies(registry, entity, authority_->RemoteTracking(), game_.vr.eyeUp, game_.vr.eyeAhead);
        // Equipment (docs/EQUIPMENT.md): the game's sockets for drawing, and the player's hands reaching for body slots.
        if (authority_) {
            if (const auto revision = authority_->Items().SocketsRevision(); revision != equipmentSocketsRevision_) {
                equipmentSocketsRevision_ = revision;
                viewport_.SetEquipmentSockets(authority_->Items().GameSockets());
            }
            // Vegetation the server has felled or harvested is not drawn (docs/VEGETATION.md).
            if (const auto token = authority_->Vegetation().ChangeToken(); token != vegetationToken_) {
                vegetationToken_ = token;
                viewport_.SetVegetationStates(authority_->Vegetation().Snapshot());
            }
            if (vrRunning) {
                for (const auto& request : equipment_.UpdateVr(registry, entity, authority_->LocalEntity(), authority_->Items(),
                                                               gameplayVr_.tracking(), gameplayVr_.handCurls()))
                    authority_->SubmitLocalItemRequest(request);
                for (int hand = 0; hand < 2; ++hand) {
                    gameplayVr_.setHandClaimed(hand, equipment_.Claims(hand));
                    if (equipment_.TakePulse(hand)) viewport_.QueueGameplayHaptic(hand, .25f, .02f);
                }
            }
        }
    }
    cameraDirector_.setFirstPersonEye(eye.height - crouchMeters, eye.ahead, leanMeters);
    juce::Vector3D<float> position, target;
    if (cameraDirector_.update(world_, physicsWorld_, viewport_.CameraForward(), position, target))
        viewport_.SetDirectedCameraPose(position, target, cameraDirector_.mode() != CameraMode::firstPerson);
}

GameClientWindow::GameClientWindow(int clientNumber, juce::ValueTree sceneState,
                                   project::GameDocumentInfo game, project::SceneDocumentInfo scene,
                                   creation::assets::ProjectSession projectSession,
                                   creation::suite::SuiteSettings suiteSettings, bool autoStart, bool requestVr)
    : DocumentWindow(game.name + " - " + scene.name + " - Client " + juce::String(clientNumber),
                     juce::Colours::black, DocumentWindow::allButtons)
{
    setUsingNativeTitleBar(true);
    setResizable(true, true);
#if !CE_STANDALONE_RUNTIME
    setIcon(creation::ui::getSuiteLogoImage(creation::ui::SuiteLogoId::engine));
#endif
    setContentOwned(new GameClientContent(clientNumber, std::move(sceneState), std::move(game), std::move(scene),
                                          std::move(projectSession), std::move(suiteSettings), autoStart, requestVr), true);
    centreWithSize(1280, 720);
    setVisible(true);
}

developer::RuntimeCommands& GameClientWindow::Commands()
{
    return static_cast<GameClientContent&>(*getContentComponent()).Commands();
}

void GameClientWindow::closeButtonPressed()
{
    static_cast<GameClientContent&>(*getContentComponent()).Close();
    setVisible(false);
}

} // namespace ce::runtime

namespace ce::runtime
{
void GameClientWindow::SetGameDataHost(std::shared_ptr<gamedata::GameDataHost> host)
{
    static_cast<GameClientContent&>(*getContentComponent()).SetGameDataHost(std::move(host));
}
GameClientContent& GameClientWindow::Content()
{
    return static_cast<GameClientContent&>(*getContentComponent());
}

bool GameClientContent::InjectDesktop(const juce::var& command)
{
    std::unordered_map<juce::String, int> held;
    if (const auto* actions = command.getProperty("actions", {}).getDynamicObject())
        for (const auto& [name, value] : actions->getProperties())
            held[name.toString()] = juce::jlimit(0, 1000, static_cast<int>(value));
    if (command.hasProperty("actions")) inputActionSystem_.SetInjectedActions(std::move(held));
    const float lookX = static_cast<float>(static_cast<double>(command.getProperty("lookX", 0.0)));
    const float lookY = static_cast<float>(static_cast<double>(command.getProperty("lookY", 0.0)));
    if (lookX != 0.0f || lookY != 0.0f) viewport_.InjectLook(lookX, lookY);
    // Automation camera: [x, y, z, targetX, targetY, targetZ] holds the view there (over any possessed camera) until an
    // empty array releases it, so a check can move the eye through the world without a character.
    if (command.hasProperty("camera")) {
        const auto* values = command.getProperty("camera", {}).getArray();
        if (values != nullptr && values->size() == 6) {
            float v[6];
            for (int i = 0; i < 6; ++i) v[i] = static_cast<float>(static_cast<double>((*values)[i]));
            automationCamera_ = std::array<float, 6>{ v[0], v[1], v[2], v[3], v[4], v[5] };
            viewport_.SetDirectedCameraPose({ v[0], v[1], v[2] }, { v[3], v[4], v[5] });
        } else if (automationCamera_) {
            automationCamera_.reset();
            viewport_.ClearDirectedCameraPose();
        }
    }
    // Development automation: submit a gameplay request as the local player, the same path a game panel's button takes
    // ({"request": {"action": name, "target": entity id, "arguments": [...]}}). Refused when the game's Steam mode is production,
    // so a shipped configuration never accepts scripted requests.
    if (command.hasProperty("request")) {
        if (steam::Runtime::Instance().Configured().mode == "production") return false;
        const auto request = command.getProperty("request", {});
        const auto action = request.getProperty("action", {}).toString();
        const auto target = request.getProperty("target", {}).toString();
        if (action.isEmpty() || !authority_ || fixture_ || phase_ != developer::Phase::running) return false;
        gameplay::Arguments decoded;
        // `arguments` is a JSON array as text, e.g. "[\"Test World\", 2]".
        const auto arguments = juce::JSON::parse(request.getProperty("arguments", {}).toString());
        if (!arguments.isVoid()) {
            auto parsed = gameplay::DecodeArguments(arguments, {});
            if (!parsed) return false;
            decoded = std::move(*parsed);
        }
        return authority_->SubmitLocalRequest(action, target, std::move(decoded));
    }
    return phase_ == developer::Phase::running;
}

juce::var GameClientContent::InspectClient(const developer::Value& arguments) const
{
    const bool full = developer::Get(arguments, "detail").toString() == "full";
    std::set<std::string> include;
    if (const auto* list = developer::Get(arguments, "include").getArray())
        for (const auto& item : *list) include.insert(item.toString().toStdString());
    const auto wants = [&](const char* name) { return full || include.contains(name); };

    const auto vector = [](auto v) { return juce::var(juce::Array<juce::var>{ v.x, v.y, v.z }); };
    auto result = full ? Inspect() : developer::Object();
    developer::Put(result, "loading", startPending_);

    if (!full) {
        developer::Put(result, "gameId", runtimeWorldRunner_.Game().id);
        developer::Put(result, "sceneId", runtimeWorldRunner_.Scene().id);
        developer::Put(result, "tick", static_cast<juce::int64>(world_.CurrentTick()));
        if (const auto err = LastError(); err.isNotEmpty())
            developer::Put(result, "lastError", err);

        // Concise VR and UI summaries by default (eliminates ~160 KB of duplicated UI trees on every poll).
        developer::Put(result, "vr", wants("vr") ? gameplayVr_.inspect(false) : gameplayVr_.inspectSummary());
        if (wants("ui") || wants("gameUi"))
            developer::Put(result, "gameUi", gameUi_.inspect());
        else
            developer::Put(result, "ui", gameUi_.inspectSummary());

        const auto draw = viewport_.LastDrawStats();
        auto counts = developer::Object();
        developer::Put(counts, "generatedMeshes", viewport_.GeneratedMeshCount());
        developer::Put(counts, "drawCalls", draw.drawCalls);
        developer::Put(counts, "lights", draw.lights);
        developer::Put(result, "counts", counts);

        const auto frame = viewport_.FrameTimes();
        const auto memory = ReadProcessMemory();
        auto performance = developer::Object();
        developer::Put(performance, "fps", frame.fps);
        developer::Put(performance, "frameMsAverage", frame.frameMsAverage);
        developer::Put(performance, "workingSetMB", static_cast<double>(memory.workingSetBytes) / 1048576.0);
        if (wants("performance")) {
            developer::Put(performance, "frameMsP99", frame.frameMsP99);
            developer::Put(performance, "frameMsMax", frame.frameMsMax);
            developer::Put(performance, "renderCpuMsAverage", frame.cpuMsAverage);
            developer::Put(performance, "renderCpuMsMax", frame.cpuMsMax);
            developer::Put(performance, "samples", frame.samples);
            developer::Put(performance, "frames", static_cast<juce::int64>(frame.frames));
            developer::Put(performance, "simulationMsAverage", tickMsAverage_.load());
            developer::Put(performance, "privateMB", static_cast<double>(memory.privateBytes) / 1048576.0);
            developer::Put(performance, "peakWorkingSetMB", static_cast<double>(memory.peakWorkingSetBytes) / 1048576.0);
        }
        developer::Put(result, "performance", performance);

        if (wants("draw")) {
            auto d = developer::Object();
            developer::Put(d, "drawCalls", draw.drawCalls);
            developer::Put(d, "instancedDraws", draw.instancedDraws);
            developer::Put(d, "blendedDraws", draw.blendedDraws);
            developer::Put(d, "lights", draw.lights);
            developer::Put(d, "sceneLights", draw.sceneLights);
            developer::Put(d, "sunShadows", draw.sunShadows);
            developer::Put(d, "spotShadows", draw.spotShadows);
            developer::Put(d, "shadowCasterDraws", draw.shadowCasterDraws);
            developer::Put(d, "shadowMs", draw.shadowMicros / 1000.0);
            developer::Put(d, "post", draw.postMicros >= 0);
            developer::Put(d, "postMs", draw.postMicros >= 0 ? draw.postMicros / 1000.0 : 0.0);
            developer::Put(d, "drawnObjects", draw.objects);
            developer::Put(d, "meshPassMicros", draw.meshPassMicros);
            developer::Put(d, "particles", draw.particles);
            developer::Put(d, "decals", draw.decals);
            developer::Put(d, "waterSurfaces", draw.waterSurfaces);
            developer::Put(d, "underwater", draw.underwater);
            developer::Put(result, "draw", d);
        }
        if (wants("materials")) developer::Put(result, "materials", viewport_.MaterialDiagnostics());
        if (wants("presentation")) {
            auto presentation = presentation_.Inspect();
            const std::lock_guard lock(const_cast<engine::World&>(world_).RegistryMutex());
            const auto grid = scene::GameplayReferenceGrid(world_.Registry());
            developer::Put(presentation, "gameplayReferenceGrid", grid.value_or(false));
            developer::Put(presentation, "gameplayReferenceGridConfigured", grid.has_value());
            developer::Put(result, "presentation", presentation);
        }
        if (wants("profile")) developer::Put(result, "profile", runtimeWorldRunner_.DescribeProfile());
        if (wants("renderProfile")) developer::Put(result, "renderProfile", viewport_.DescribeRenderProfile());
        if (wants("trace")) developer::Put(result, "trace", runtimeWorldRunner_.DescribeTrace(32));
        if (wants("navigation")) developer::Put(result, "navigation", runtimeWorldRunner_.DescribeNavigation());
        if (wants("livePatch")) {
            developer::Put(result, "livePatch", developer::Object({
                {"runs", runtimeWorldRunner_.PatchRuns()},
                {"last", runtimeWorldRunner_.LastPatch().Describe()}
            }));
        }
        if (wants("volumes")) developer::Put(result, "volumes", viewport_.DescribeVolumes());
        if (wants("animation")) developer::Put(result, "animation", viewport_.DescribeAnimation());
        if (wants("runtimeTextures")) developer::Put(result, "runtimeTextures", viewport_.DescribeRuntimeTextures());
        if (wants("textureStreaming")) developer::Put(result, "textureStreaming", viewport_.DescribeTextureStreaming());
        if (wants("assetMemory")) developer::Put(result, "assetMemory", viewport_.DescribeAssetMemory());
        if (wants("contentLayers")) developer::Put(result, "contentLayers", contentLayers_);
        if (wants("gamepad")) {
            const auto& pad = inputActionSystem_.Controller();
            auto gamepad = developer::Object();
            developer::Put(gamepad, "connected", pad.IsConnected());
            if (const auto* xinput = dynamic_cast<const input::XInputControllerBackend*>(&pad))
                developer::Put(gamepad, "slot", xinput->Slot());
            juce::Array<juce::var> buttons, axes;
            for (int i = 0; i < input::XInputControllerBackend::kButtons; ++i)
                if (pad.Button(i)) buttons.add(input::ControllerButtonName(i));
            for (int i = 0; i < input::XInputControllerBackend::kAxes; ++i)
                if (pad.AxisPerMille(i) > 0) axes.add(input::ControllerAxisName(i) + " " + juce::String(pad.AxisPerMille(i)));
            developer::Put(gamepad, "buttons", buttons);
            developer::Put(gamepad, "axes", axes);
            developer::Put(result, "gamepad", gamepad);
        }
        if (authority_) {
            if (wants("gameplay")) developer::Put(result, "gameplay", authority_->Diagnostics());
            if (wants("world")) developer::Put(result, "world", authority_->InspectLocal());
            if (wants("items")) {
                // Every item in this world: where it is (container, slot), its state, quantity and condition.
                static constexpr const char* states[] = { "none", "stored", "equipped", "held", "world" };
                const auto& itemWorld = authority_->Items();
                juce::Array<juce::var> list;
                for (const auto id : itemWorld.AllItems()) {
                    const auto* item = itemWorld.Find(id);
                    if (item == nullptr || list.size() >= 512) continue;
                    auto entry = developer::Object();
                    developer::Put(entry, "id", static_cast<juce::int64>(id));
                    developer::Put(entry, "definition", item->definition);
                    if (const auto* definition = itemWorld.FindDefinition(item->definition); definition != nullptr && definition->icon.isNotEmpty())
                        developer::Put(entry, "icon", definition->icon);
                    developer::Put(entry, "quantity", item->quantity);
                    developer::Put(entry, "condition", item->condition);
                    developer::Put(entry, "container", item->at.container);
                    developer::Put(entry, "slot", item->at.slot);
                    developer::Put(entry, "state", juce::String(states[static_cast<int>(itemWorld.StateOf(id))]));
                    if (item->at.container.startsWith("world:"))
                        if (const auto at = authority_->InstancePosition(item->at.container.fromFirstOccurrenceOf("world:", false, false)))
                            developer::Put(entry, "position", juce::Array<juce::var>{ at->x, at->y, at->z });
                    list.add(entry);
                }
                auto summary = developer::Object();
                developer::Put(summary, "player", items::ItemWorld::EntityContainer(authority_->LocalEntity()));
                developer::Put(summary, "count", static_cast<int>(itemWorld.ItemCount()));
                developer::Put(summary, "items", list);
                {
                    const std::lock_guard lock(const_cast<engine::World&>(world_).RegistryMutex());
                    const auto eye = viewport_.CameraPosition(), look = viewport_.CameraForward();
                    const auto candidate = character::EquipmentClient::PickCandidate(world_.Registry(), itemWorld, { eye.x, eye.y, eye.z }, { look.x, look.y, look.z });
                    developer::Put(summary, "pickCandidate", static_cast<juce::int64>(candidate));
                }
                developer::Put(summary, "inventory", inventory_.describe(const_cast<gameui::Session&>(gameUi_).runtime()));
                developer::Put(result, "items", summary);
            }
        }
    }

    auto camera = developer::Object();
    developer::Put(camera, "position", vector(viewport_.CameraPosition()));
    developer::Put(camera, "forward", vector(viewport_.CameraForward()));
    static constexpr const char* modes[] = { "firstPerson", "follow", "topDown", "detachedFly" };
    developer::Put(camera, "mode", modes[static_cast<int>(cameraDirector_.mode())]);
    developer::Put(camera, "target", static_cast<juce::int64>(cameraTarget_));
    developer::Put(result, "camera", camera);
    if (authority_) {
        const auto handle = authority_->LocalHandle();
        auto player = developer::Object();
        developer::Put(player, "handle", static_cast<juce::int64>(handle));
        std::lock_guard lock(const_cast<engine::World&>(world_).RegistryMutex());
        const auto& registry = const_cast<engine::World&>(world_).Registry();
        int characterCount = 0;
        for (const auto e : registry.view<const scene::CharacterInstanceRef>()) { (void)e; ++characterCount; }
        developer::Put(player, "characterCount", characterCount);
        developer::Put(player, "firstPersonBody", game_.vr.firstPersonBody);
        if (handle >= 0 && registry.valid(static_cast<entt::entity>(handle))) {
            const auto entity = static_cast<entt::entity>(handle);
            if (const auto* transform = registry.try_get<engine::Transform>(entity)) {
                developer::Put(player, "position", juce::var(juce::Array<juce::var>{ transform->position.x, transform->position.y, transform->position.z }));
                developer::Put(player, "yaw", transform->eulerRotationRadians.y);
            }
            character::EyePoint eye;
            if (character::CharacterEye(registry, entity, game_.vr.eyeUp, game_.vr.eyeAhead, eye)) {
                developer::Put(player, "eyeHeight", eye.height);
                developer::Put(player, "eyeAhead", eye.ahead);
            }
            if (const auto* body = registry.try_get<scene::BodyPose>(entity)) {
                auto pose = developer::Object();
                developer::Put(pose, "active", body->active);
                developer::Put(pose, "hideHead", body->hideHead);
                developer::Put(pose, "crouch", body->crouch);
                developer::Put(pose, "lean", body->lean);
                developer::Put(pose, "headError", body->headError);
                developer::Put(pose, "armsSolved", body->armsSolved);
                for (std::size_t side = 0; side < body->hands.size(); ++side) {
                    const auto& hand = body->hands[side];
                    auto h = developer::Object();
                    developer::Put(h, "active", hand.active);
                    developer::Put(h, "reachError", hand.reachError);
                    developer::Put(h, "trigger", hand.trigger);
                    developer::Put(h, "grip", hand.grip);
                    developer::Put(pose, side == 0 ? "leftHand" : "rightHand", h);
                }
                if (body->problem.isNotEmpty()) developer::Put(pose, "problem", body->problem);
                developer::Put(player, "bodyPose", pose);
            }
            if (const auto* inst = registry.try_get<scene::CharacterInstanceRef>(entity)) {
                auto appearance = developer::Object();
                developer::Put(appearance, "bodyAssetId", inst->state.getWithDefault("bodyAssetId", inst->definitionAssetId).toString());
                developer::Put(appearance, "heightScale", static_cast<double>(inst->state.getWithDefault("bodyHeightScale", 1.0)));
                developer::Put(appearance, "widthScale", static_cast<double>(inst->state.getWithDefault("bodyWidthScale", 1.0)));
                if (const auto ph = inst->state.getWithDefault("partHide", "").toString(); ph.isNotEmpty())
                    developer::Put(appearance, "partHide", ph);
                if (const auto pt = inst->state.getWithDefault("partTint", "").toString(); pt.isNotEmpty())
                    developer::Put(appearance, "partTint", pt);
                if (const auto morphs = inst->state.getWithDefault("humanMorphs", "").toString(); morphs.isNotEmpty()) {
                    juce::StringArray values;
                    values.addTokens(morphs, ",", "");
                    if (values.size() == 9)
                        developer::Put(appearance, "humanMorphs", developer::Object({
                            {"mass", values[0].getIntValue()}, {"muscle", values[1].getIntValue()}, {"legs", values[2].getIntValue()},
                            {"jaw", values[3].getIntValue()}, {"nose", values[4].getIntValue()}, {"chin", values[5].getIntValue()},
                            {"frame", values[6].getIntValue()}, {"head", values[7].getIntValue()}, {"hair", values[8].getIntValue()}}));
                }
                if (wants("appearance")) {
                    developer::Put(appearance, "parts", character::CharacterPartNames(registry, entity));
                    const auto parts = character::appearance_detail::BodyParts(registry, entity);
                    developer::Put(appearance, "morphedParts", static_cast<int>(std::count_if(parts.begin(), parts.end(),
                        [&](const auto part) { return registry.all_of<character::HumanMorph>(part); })));
                    // Parts whose joints were moved to the morphed body (skeletal adaptation).
                    developer::Put(appearance, "adaptedSkeletonParts", static_cast<int>(std::count_if(parts.begin(), parts.end(),
                        [&](const auto part) {
                            const auto* skeleton = registry.try_get<const scene::Skeleton>(part);
                            return skeleton != nullptr && std::any_of(skeleton->joints.begin(), skeleton->joints.end(),
                                [](const auto& joint) { return joint.animatedTranslationOffset.length() > 1.0e-4f; });
                        })));
                    developer::Put(appearance, "headHeightMeters", static_cast<double>(inst->state.getWithDefault("headHeightMeters", 0.0)));
                    // Worn garments fitted to this body (docs/EQUIPMENT.md, "Worn garments").
                    juce::Array<juce::var> garments;
                    for (const auto part : parts) {
                        const auto* garment = registry.try_get<const scene::CharacterGarmentPart>(part);
                        if (garment == nullptr) continue;
                        auto g = developer::Object();
                        developer::Put(g, "item", garment->item);
                        developer::Put(g, "part", registry.get<const scene::CharacterBodyPart>(part).node);
                        const auto* renderer = registry.try_get<const scene::MeshRenderer>(part);
                        developer::Put(g, "triangles", renderer != nullptr && renderer->mesh != nullptr
                                                           ? static_cast<int>(renderer->mesh->IndexCount() / 3) : 0);
                        developer::Put(g, "morphed", registry.all_of<character::HumanMorph>(part));
                        developer::Put(g, "animated", registry.all_of<scene::Animator>(part));
                        const auto* flags = registry.try_get<const scene::SceneFlags>(part);
                        developer::Put(g, "visible", flags == nullptr || flags->visible);
                        // How far its posed joints are from those of the part it was cut from (0 when it moves with it).
                        const auto* mine = registry.try_get<const character::EvaluatedJoints>(part);
                        const auto* theirs = registry.valid(garment->source) ? registry.try_get<const character::EvaluatedJoints>(garment->source) : nullptr;
                        if (mine != nullptr && theirs != nullptr && mine->world.size() == theirs->world.size()) {
                            float drift = 0.0f;
                            std::size_t worst = 0;
                            for (std::size_t j = 0; j < mine->world.size(); ++j) {
                                const auto& a = mine->world[j].mat;
                                const auto& b = theirs->world[j].mat;
                                if (const float d = std::hypot(a[12] - b[12], a[13] - b[13], a[14] - b[14]); d > drift) { drift = d; worst = j; }
                            }
                            developer::Put(g, "jointDriftMeters", static_cast<double>(drift));
                            if (const auto* skeleton = registry.try_get<const scene::Skeleton>(part); skeleton != nullptr && worst < skeleton->joints.size() && drift > 0.001f)
                                developer::Put(g, "driftJoint", skeleton->joints[worst].name);
                        }
                        garments.add(g);
                    }
                    developer::Put(appearance, "garments", garments);
                    developer::Put(appearance, "garmentItems", static_cast<int>(juce::JSON::parse(inst->state.getWithDefault("garments", "").toString()).size()));
                    if (const auto* applied = registry.try_get<const scene::CharacterBodyApplied>(entity); applied && applied->garmentProblem.isNotEmpty())
                        developer::Put(appearance, "garmentProblem", applied->garmentProblem);
                }
                developer::Put(player, "appearance", appearance);
            }
        }
        developer::Put(result, "player", player);
    }
    developer::Put(result, "phase", phase_ == developer::Phase::running ? "running" : phase_ == developer::Phase::paused ? "paused" : "stopped");
    return result;
}

juce::var GameClientContent::Capture()
{
    const auto folder = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getSiblingFile("logs").getChildFile("captures");
    folder.createDirectory();
    const auto file = folder.getChildFile("client-" + juce::String(clientNumber_) + "-"
        + juce::Time::getCurrentTime().formatted("%Y%m%d-%H%M%S") + "-" + juce::String(juce::Time::getMillisecondCounter() % 1000) + ".png");
    // The drawn frame holds everything the player sees, screen and HUD interfaces included.
    viewport_.CaptureFrame([file](juce::Image image) {
        const auto partial = file.withFileExtension(".partial");
        {
            juce::FileOutputStream stream(partial);
            if (stream.openedOk()) juce::PNGImageFormat().writeImageToStream(image, stream);
        }
        partial.moveFileTo(file);
    });
    return developer::Object({ { "path", file.getFullPathName() } });
}

juce::var GameClientContent::CaptureAudio(double seconds)
{
    if (!(seconds >= 0.1 && seconds <= 30.0)) developer::Reject("invalid_argument", "seconds must be 0.1 to 30.", 400);
    if (!audioOutput_.IsOpen()) developer::Reject("no_audio", "This client has no open sound device (nothing has played yet, or the machine has none).", 409);
    auto& mixer = presentation_.Mixer();
    if (mixer.Capturing()) developer::Reject("busy", "An audio capture is already running.", 409);
    const auto folder = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getSiblingFile("logs").getChildFile("captures");
    folder.createDirectory();
    const auto file = folder.getChildFile("client-" + juce::String(clientNumber_) + "-audio-"
        + juce::Time::getCurrentTime().formatted("%Y%m%d-%H%M%S") + ".wav");
    mixer.StartCapture(static_cast<float>(seconds));
    // Collected on the message thread once the device has played that long; the file appears when it is complete.
    const auto deadline = juce::Time::getMillisecondCounter() + static_cast<juce::uint32>(seconds * 1000.0) + 5000u;
    std::shared_ptr<std::function<void()>> poll = std::make_shared<std::function<void()>>();
    *poll = [safe = juce::Component::SafePointer<GameClientContent>(this), file, deadline, poll]() {
        if (safe == nullptr) return;
        juce::AudioBuffer<float> audio;
        double rate = 0.0;
        if (safe->presentation_.Mixer().TakeCapture(audio, rate)) {
            const auto partial = file.withFileExtension(".partial");
            {
                juce::WavAudioFormat wav;
                std::unique_ptr<juce::AudioFormatWriter> writer(wav.createWriterFor(new juce::FileOutputStream(partial), rate, 2, 16, {}, 0));
                if (writer != nullptr) writer->writeFromAudioSampleBuffer(audio, 0, audio.getNumSamples());
            }
            partial.moveFileTo(file);
            return;
        }
        if (juce::Time::getMillisecondCounter() < deadline) juce::Timer::callAfterDelay(100, [poll] { (*poll)(); });
    };
    juce::Timer::callAfterDelay(100, [poll] { (*poll)(); });
    return developer::Object({ { "path", file.getFullPathName() }, { "seconds", seconds } });
}
}
