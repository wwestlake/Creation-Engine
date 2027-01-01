#include "Diagnostics/StartupCost.h"
#include "Character/HumanMorph.h"
#include "RemoteGameWindow.h"
#include "Character/CharacterSpawn.h"
#include "Character/OtherBodies.h"
#include "Character/EquipmentClient.h"
#include "Character/InventoryView.h"
#include "Gameplay/VrProtocol.h"
#include "Scene/ParticleControl.h"

#include "Input/InputActionSystem.h"
#include "GameUi/GameUiSession.h"
#include "VR/GameplayVr.h"
#include "DeveloperApi/DeveloperApi.h"
#include "Interaction/EditorInteraction.h"
#include "Render/ViewportComponent.h"
#include "Scene/EngineSceneSerializer.h"
#include "Audio/RuntimeAudioOutput.h"
#include "Plugins/ClientPresentation.h"
#include "Runtime/RuntimeWorldRunner.h"
#include "Assets/GameResources.h"
#include <creation/assets/ProjectWorkspaceService.h>
#include <creation/suite/SuiteSettings.h>
#if !CE_STANDALONE_RUNTIME
#include <creation/ui/CreationSuiteLogos.h>
#endif
#include <algorithm>

namespace ce::gameplay
{
namespace
{
juce::String Option(const juce::ArgumentList& arguments, const char* name)
{
    const auto index = arguments.indexOfOption(name);
    return index >= 0 && index + 1 < arguments.size() ? arguments[index + 1].text : juce::String{};
}

class Content final : public juce::Component, private juce::Timer {
public:
    Content(ClientSettings client, creation::assets::ProjectSession project, creation::suite::SuiteSettings suite,
            const project::GameDocumentInfo& game, juce::File diagnosticFile, bool demo,bool requestVr,bool simulated,
            deployment::ClientLaunch deploy={},gameui::Session::ApplicationBridge bridge={})
        : client_(std::move(client)), project_(std::move(project)), suite_(std::move(suite)), vrSettings_(game.vr), diagnosticFile_(std::move(diagnosticFile)), uiProject_(deploy ? gameui::ProjectUi(deploy.package->resources,game) : gameui::ProjectUi(project_,game)),
          deployment_(std::move(deploy)),demo_(demo)
    {
        if (deployment_) {
            const auto& p=*deployment_.package;
            input_.LoadForGame(p.resources,game,error_,"gameplay");
            viewport_.UsePackageAssets(p.resources,deployment_.data.getChildFile("cache").getChildFile(p.contentId.substring(0,16)));
            presentation_.SetCacheDirectory(deployment_.data.getChildFile("world-cache"));
        } else if (project_.isValid()) {
            input_.LoadForGame(project_,game,error_,"gameplay");
            const auto envCache = juce::SystemStats::getEnvironmentVariable("DJEHUTI_CLIENT_CACHE_DIR", {});
            if (envCache.isNotEmpty()) presentation_.SetCacheDirectory(juce::File(envCache));
            else presentation_.SetCacheDirectory(juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory().getChildFile("world-cache"));
        }
        addAndMakeVisible(viewport_);
        addAndMakeVisible(status_);
        gameUi_.attach(viewport_,world_);
        gameUi_.setApplicationBridge(std::move(bridge));
        addAndMakeVisible(gameUi_.surface());
        gameUi_.setSystemHandler(character::InventoryView::handlerPrefix,[this](const juce::String& handler,const gameui::Event&) {
            if (const auto request=inventory_.handle(gameUi_.runtime(),handler,client_.Items(),items::ItemWorld::EntityContainer(client_.Entity())))
                client_.RequestItem(*request);
        });
        gameUi_.runtime().setRequest([this](const auto& action,const auto& target,const juce::var& arguments){
            gameplay::Arguments decoded;
            if (!arguments.isVoid()) {
                auto parsed=gameplay::DecodeArguments(arguments,{});
                if (!parsed) return false;
                decoded=std::move(*parsed);
            }
            return client_.Request(action,target,decoded);
        });
        try {
            auto config=(!deployment_ || (deployment::developmentRuntime && deployment_.package->profile.diagnostics))
                ? developer::ReadSettings() : developer::Settings{};
            if (config.enabled) {
                config.allowAuthored=false;
                config.allowFixture=false;
                developerApi_=std::make_unique<developer::DeveloperApi>(std::move(config),"client",
                    JUCE_APPLICATION_VERSION_STRING,developerCommands_);
                developerApi_->Start();
            }
        } catch (const developer::Failure& failure) {
            error_=juce::String(failure.message);
            developerApi_.reset();
        }
        status_.setColour(juce::Label::textColourId, juce::Colours::white);
        status_.setColour(juce::Label::backgroundColourId, juce::Colour(0xc010141a));
        viewport_.SetPlaying(true);
        auto settings=deployment_ ? deployment::Presentation(deployment_.package->profile,game.vr) : game.vr;
        if (!deployment_ && (simulated || !project_.isValid()) && requestVr) settings.presentation=engine::vr::Presentation::both;
        gameplayVr_.start(settings,requestVr || settings.presentation==engine::vr::Presentation::immersive,simulated);
        viewport_.EnterPossessedMode();
        // A packaged game decodes its content pack (tens of megabytes) on this thread. The gameplay transport is serviced on
        // this thread too, and the server drops a peer that stays silent for a few seconds, so the content is prepared
        // before connecting rather than while the session is live.
        // The game's client plugins (presentation scripting) come from the same content the world is read from.
        {
            juce::String pluginError;
            // An authored game presents its project's content layers in the saved load order, as its server runs them.
            const auto resources = deployment_ ? deployment_.package->resources
                : content::ProjectStack(assets::ProjectResources(project_), game).resources;
            if (resources && !presentation_.Start(runtime::FromResources(resources, game), pluginError)) {
                error_ = pluginError;
                juce::Logger::writeToLog(pluginError);
            }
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
        // A playing cinematic sequence takes the camera for as long as it has one active.
        presentation_.SetLeaveSink([] { juce::JUCEApplication::getInstance()->systemRequestedQuit(); });
        presentation_.SetCameraSink([this](engine::Vec3 position, engine::Vec3 forward, bool active) {
            if (!active) return;
            const juce::Vector3D<float> eye(position.x, position.y, position.z);
            viewport_.SetDirectedCameraPose(eye, eye + juce::Vector3D<float>(forward.x, forward.y, forward.z));
        });
        connectPending_ = true;
        status_.setText("Loading game content...", juce::dontSendNotification);
        startTimerHz(30);
    }

    void resized() override
    {
        viewport_.setBounds(getLocalBounds());
        status_.setBounds(getLocalBounds().withHeight(30).reduced(8, 0));
        gameUi_.surface().setBounds(getLocalBounds());
    }

private:
    developer::RuntimeOperations developerOperations()
    {
        using developer::Phase;
        return {[this]{return client_.ConnectionState()==GameplayClient::State::active ? Phase::running : Phase::stopped;},
            [this]{return static_cast<std::uint64_t>(client_.Tick());},
            [](developer::Source){return false;},[]{},[]{return false;},[]{return false;},[]{},
            [this]{return client_.Inspect();},[this]{return gameUi_.inspect();},
            [this](const auto& command){return gameUi_.inject(command);},
            [this]{return gameplayVr_.inspect();},
            [this](const auto& command){return gameplayVr_.inject(command);},
            // Client commands for a joined (remote) game, so a development run can act as a second player against a
            // dedicated server: inspect the connection and submit gameplay requests the way a panel button does.
            [](const auto&){return developer::Object({{"opened",false}});},
            []{return false;},
            [this](const auto& arguments){
                developer::Value result=client_.Inspect();
                developer::Put(result,"connected",client_.ConnectionState()==GameplayClient::State::active);
                developer::Put(result,"tick",static_cast<juce::int64>(client_.Tick()));
                developer::Put(result,"gameUi",gameUi_.inspectSummary());
                (void) arguments;
                return result;
            },
            [this](const auto& command){return injectRequest(command);},
            []{return developer::Object();}};
    }

    // Development automation (the Developer API only exists in a development run): {"request": {"action", "target",
    // "arguments": JSON array as text}} is submitted as this player, on the path a game panel's button takes.
    bool injectRequest(const developer::Value& command)
    {
        if (client_.ConnectionState()!=GameplayClient::State::active) return false;
        if (command.hasProperty("actions")) {
            // Held input actions (name -> 0..1000), as the editor's game client takes them: {"actions": {"EquipSlot3": 1000}} holds
            // the action until a later command replaces the set (an empty object releases it).
            std::unordered_map<juce::String,int> held;
            if (const auto* actions=command.getProperty("actions",{}).getDynamicObject())
                for (const auto& [name,value]: actions->getProperties())
                    held[name.toString()]=juce::jlimit(0,1000,static_cast<int>(value));
            input_.SetInjectedActions(std::move(held));
        }
        if (!command.hasProperty("request")) return true;
        const auto request=command.getProperty("request",{});
        const auto action=request.getProperty("action",{}).toString();
        const auto target=request.getProperty("target",{}).toString();
        if (action.isEmpty()) return false;
        gameplay::Arguments decoded;
        const auto arguments=juce::JSON::parse(request.getProperty("arguments",{}).toString());
        if (!arguments.isVoid()) {
            auto parsed=gameplay::DecodeArguments(arguments,{});
            if (!parsed) return false;
            decoded=std::move(*parsed);
        }
        return client_.Request(action,target,decoded);
    }
    void timerCallback() override
    {
        if (connectPending_) {
            if (deployment_) {
                if (!viewport_.IsGlReady()) return; // content resolution needs the OpenGL context
                // Engine packs and materials load on the worker; connect once they are in, so the window keeps answering.
                if (!std::exchange(assetsRequested_, true)) viewport_.ResolveProjectAssetsAsync(project_, suite_);
                if (viewport_.AssetResolveBusy()) return;
            }
            connectPending_ = false;
            if (!client_.Connect(error_)) status_.setText(error_, juce::dontSendNotification);
            return;
        }
        client_.Pump();
        if (developerApi_) developerApi_->PumpOwner();
        if (diagnosticFile_ != juce::File{} && (++diagnosticFrame_ % 6 == 0)) {
            auto snapshot = client_.Inspect();
            Put(snapshot, "generatedMeshes", viewport_.GeneratedMeshCount());
            Put(snapshot, "installedMaterials", viewport_.MaterialDiagnostics());
            const auto draw = viewport_.LastDrawStats();
            {
                const std::lock_guard lock(world_.RegistryMutex());
                const auto& registry = world_.Registry();
                juce::Array<juce::var> characters;
                for (const auto root : registry.view<const scene::CharacterInstanceRef, const scene::RuntimeSpawnedCharacter>()) {
                    const auto& state = registry.get<const scene::CharacterInstanceRef>(root).state;
                    const auto morphs = state.getWithDefault("humanMorphs", "").toString();
                    if (morphs.isEmpty()) continue;
                    int parts = 0;
                    int adapted = 0;
                    for (const auto part : registry.view<const character::HumanMorph, const scene::Parent>()) {
                        if (registry.get<const scene::Parent>(part).value != root) continue;
                        ++parts;
                        if (const auto* skeleton = registry.try_get<const scene::Skeleton>(part))
                            if (std::any_of(skeleton->joints.begin(), skeleton->joints.end(),
                                            [](const auto& joint) { return joint.animatedTranslationOffset.length() > 1.0e-4f; }))
                                ++adapted;
                    }
                    juce::var entry(new juce::DynamicObject());
                    Put(entry, "player", registry.get<const scene::RuntimeSpawnedCharacter>(root).playerSlotId);
                    Put(entry, "humanMorphs", morphs);
                    Put(entry, "morphedParts", parts);
                    Put(entry, "adaptedSkeletonParts", adapted);
                    Put(entry, "headHeightMeters", static_cast<double>(state.getWithDefault("headHeightMeters", 0.0)));
                    characters.add(entry);
                }
                Put(snapshot, "characterMorphs", characters);
            }
            Put(snapshot, "drawCalls", draw.drawCalls);
            Put(snapshot, "instancedDraws", draw.instancedDraws);
            Put(snapshot, "blendedDraws", draw.blendedDraws);
            Put(snapshot, "lights", draw.lights);
            Put(snapshot, "sceneLights", draw.sceneLights);
            Put(snapshot, "sunShadows", draw.sunShadows);
            Put(snapshot, "spotShadows", draw.spotShadows);
            Put(snapshot, "shadowMs", draw.shadowMicros / 1000.0);
            Put(snapshot, "post", draw.postMicros >= 0);
            Put(snapshot, "postMs", draw.postMicros >= 0 ? draw.postMicros / 1000.0 : 0.0);
            Put(snapshot, "particles", draw.particles);
            Put(snapshot, "particleEmitters", draw.particleEmitters);
            Put(snapshot, "particleColliders", draw.particleColliders);
            Put(snapshot, "decals", draw.decals);
            Put(snapshot, "vegetationNear", draw.vegetationNear);
            Put(snapshot, "vegetationFar", draw.vegetationFar);
            Put(snapshot, "vegetationCulled", draw.vegetationCulled);
            Put(snapshot, "vegetationProblems", draw.vegetationProblems);
            Put(snapshot, "waterSurfaces", draw.waterSurfaces);
            Put(snapshot, "underwater", draw.underwater);
            Put(snapshot, "volumes", viewport_.DescribeVolumes());
            Put(snapshot, "animation", viewport_.DescribeAnimation());
            Put(snapshot, "impactMarks", viewport_.ImpactMarkCount());
            Put(snapshot, "runtimeTextures", viewport_.DescribeRuntimeTextures());
            Put(snapshot, "textureStreaming", viewport_.DescribeTextureStreaming());
            Put(snapshot, "assetMemory", viewport_.DescribeAssetMemory());
            Put(snapshot, "drawnObjects", draw.objects);
            Put(snapshot, "meshPassMicros", draw.meshPassMicros);
            Put(snapshot, "gameUi", gameUi_.inspect());
            Put(snapshot, "vr", gameplayVr_.inspect());
            Put(snapshot, "presentation", presentation_.Inspect());
            diagnosticFile_.replaceWithText(Encode(snapshot));
        }
        using State = GameplayClient::State;
        if (client_.ConnectionState() != State::active) {
            if (uiReady_) { gameUi_.clear(); uiReady_=false; }
            status_.setVisible(true);
            const auto reason = client_.Reason();
            status_.setText(error_.isNotEmpty() ? error_ : reason.isNotEmpty() ? reason : "Connecting to the world...",
                            juce::dontSendNotification);
            return;
        }

        if (!uiReady_) {
            gameui::Definition ui;
            if (demo_) ui=gameui::demonstration(gameplayVr_.isSimulated());
            juce::String uiError;
            gameUi_.useStrings(uiProject_);
            const bool loaded=demo_ || uiProject_.load(ui,uiError);
            if (!loaded) ui=gameui::Definition{};
            const auto packageError=loaded ? juce::String{} : "ui/interfaces.json: "+uiError;
            character::InventoryView::AddTo(ui);   // every game gets the Engine's inventory view
            gameUi_.open(std::move(ui),[this](const auto& ref,auto& data){return uiProject_.resolve(ref,data);},demo_,uiError);
            if (packageError.isNotEmpty()) gameUi_.setPackageError(packageError);
            if (uiError.isNotEmpty()) juce::Logger::writeToLog(uiError);
            uiReady_=true;
            juce::Logger::writeToLog("[startup] costs: " + juce::String(diagnostics::StartupCost::Summary()));
        }

        if (client_.Baseline() != installed_) {
            const bool sceneChanged = client_.Scene() != installedScene_;
            const auto preservedTerrain = sceneChanged ? std::vector<ClientPresentation::PreservedLocalChunk>{}
                                                       : presentation_.PreserveLocalTerrainBeforeRestore();
            const auto& document = client_.Document();
            if (!scene::EngineSceneSerializer::restoreScene(world_, document)) {
                error_ = "Could not prepare the synchronized scene.";
                client_.Disconnect();
                return;
            }
            {
                // The document carries absolute (double) positions. This client works in its server-given frame, so every
                // root entity is placed relative to the frame's origin before it is narrowed to single precision.
                std::lock_guard lock(world_.RegistryMutex());
                auto& registry = world_.Registry();
                const auto origin = client_.Origin();
                for (const auto entity : registry.view<engine::WorldPosition, engine::Transform>()) {
                    const auto offset = registry.get<engine::WorldPosition>(entity).position - origin;
                    registry.get<engine::Transform>(entity).position = {static_cast<float>(offset.x), static_cast<float>(offset.y), static_cast<float>(offset.z)};
                }
                registry.clear<engine::WorldPosition>();
            }
            presentation_.RestoreLocalTerrainAfterRestore(preservedTerrain, client_.Origin());
            if (deployment_ || project_.isValid()) viewport_.ResolveProjectAssets(project_, suite_);
            character::SpawnPlayerCharacters(world_, viewport_.Catalog(), [](const juce::String& problem) { juce::Logger::writeToLog(problem); });
            character::RefreshCharacterBodies(world_, viewport_.Catalog(), [](const juce::String& problem) { juce::Logger::writeToLog(problem); });
            interactions_.select(entt::null);
            installed_ = client_.Baseline();
            // Keyframes of the same scene arrive every few seconds: they rebuild the world but must not cut the sound or flicker client terrain.
            installedScene_ = client_.Scene();
            presentation_.Baseline(static_cast<std::int64_t>(client_.Tick()), sceneChanged);
        }

        const auto poses = client_.PredictedPoses();
        {
            std::lock_guard lock(world_.RegistryMutex());
            const auto view = world_.Registry().view<const scene::InstanceId, engine::Transform>();
            for (const auto entity : view) {
                const auto& id = view.get<const scene::InstanceId>(entity).value;
                const auto pose = poses.find(id);
                if (pose == poses.end()) continue;
                auto& transform = view.get<engine::Transform>(entity);
                transform.position = pose->second.position;
                transform.eulerRotationRadians = pose->second.rotation;
            }
        }
        character::RefreshCharacterBodies(world_, viewport_.Catalog(), [](const juce::String& problem) { juce::Logger::writeToLog(problem); });
        const auto own = poses.find(client_.Entity());
        entt::entity ownEntity = entt::null;
        character::EyePoint ownEye{ 1.55f + vrSettings_.eyeUp, vrSettings_.eyeAhead };
        float ownEyeUp = vrSettings_.eyeUp;
        if (own != poses.end()) {
            std::lock_guard lock(world_.RegistryMutex());
            const auto& registry = world_.Registry();
            for (const auto entity : registry.view<const scene::InstanceId>())
                if (registry.get<const scene::InstanceId>(entity).value == client_.Entity()) { ownEntity = entity; break; }
            if (ownEntity != entt::null && character::CharacterEye(registry, ownEntity, vrSettings_.eyeUp, vrSettings_.eyeAhead, ownEye)) {
                if (const auto* inst = registry.try_get<scene::CharacterInstanceRef>(ownEntity))
                    ownEyeUp = vrSettings_.eyeUp * juce::jlimit(ce::character::kMinimumBodyHeightScale, 1.25f, static_cast<float>(inst->state.getWithDefault("bodyHeightScale", 1.0)));
            }
        }
        gameplayVr_.setEyeAhead(ownEye.ahead);
        std::optional<Input> immersive;
        if (own!=poses.end() && gameplayVr_.wantsSystemMenu()) {
            if (!vrQueryPhysics_) {
                vrQueryPhysics_=std::make_unique<physics::PhysicsWorld>();
                vrQueryPhysics_->AttachToWorld(world_);
            }
            vrQueryPhysics_->SyncRaycastBodies(world_);
        }
        if (own!=poses.end())
            immersive=gameplayVr_.update(own->second.position,own->second.rotation.y,{
                [this](const auto& tracking){client_.SubmitTracking(tracking);},
                [this](auto command,int hand,const auto& pose){return client_.RequestVr(command,hand,pose);},
                [this]{return client_.VrResult();},
                [this](const juce::String& name,int hand,const auto& pose){return client_.RequestVr(engine::vr::Command::action,hand,pose,name);},
                [this,ownEntity](engine::Vec3 origin,engine::Vec3 direction,float reach) -> std::optional<vr::GameplayVr::SurfaceHit> {
                    if (!vrQueryPhysics_) return {};
                    const auto owner=ownEntity==entt::null ? -1 : static_cast<std::int64_t>(entt::to_integral(ownEntity));
                    const auto hit=vrQueryPhysics_->CastRay(origin.x,origin.y,origin.z,direction.x,direction.y,direction.z,
                                                           reach,&world_,owner);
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
        if (own != poses.end()) {
            const auto feet = scene::ToJuceVector3D(own->second.position);
            const auto forward = viewport_.CameraForward();
            const bool vrRunning = gameplayVr_.isDisplayed() && viewport_.GameplayVRFrame().state == engine::vr::SessionState::running;
            const bool eyes = vrSettings_.desktopFirstPerson || vrRunning;
            viewport_.SetSelfEntity((eyes && !vrSettings_.firstPersonBody && ownEntity != entt::null)
                ? static_cast<std::int64_t>(entt::to_integral(ownEntity)) : -1);
            viewport_.SetPossessedFeetPosition(feet);
            if (eyes) {
                const auto levelRaw = juce::Vector3D<float>{ forward.x, 0.0f, forward.z };
                const auto level = levelRaw.length() > 1.0e-4f ? levelRaw.normalised() : juce::Vector3D<float>{ 0.0f, 0.0f, -1.0f };
                const auto eyePos = juce::Vector3D<float>{ feet.x, feet.y + ownEye.height, feet.z } + level * ownEye.ahead;
                viewport_.SetDirectedCameraPose(eyePos, eyePos + forward, false);
            } else {
                const auto target = feet + juce::Vector3D<float>(0.0f, 1.3f, 0.0f);
                viewport_.SetDirectedCameraPose(target - forward * 5.0f + juce::Vector3D<float>(0.0f, 1.0f, 0.0f), target);
            }
            if (ownEntity != entt::null) {
                std::lock_guard lock(world_.RegistryMutex());
                auto& registry = world_.Registry();
                if (registry.valid(ownEntity)) {
                    auto& body = registry.get_or_emplace<scene::BodyPose>(ownEntity);
                    for (auto& hand : body.hands) hand.active = false;
                    if (!eyes || !vrSettings_.firstPersonBody) {
                        body.active = false;
                        body.hideHead = false;
                    } else if (vrRunning && gameplayVr_.bodyTracking().headValid) {
                        const auto calibration = gameplayVr_.bodyCalibration(feet.y, ownEye.height);
                        character::PoseBodyFromTracking(body, gameplayVr_.bodyTracking(), {}, ownEye.ahead, ownEyeUp, true,
                                                        gameplayVr_.handCurls(), &calibration);
                    } else {
                        const auto levelRaw = juce::Vector3D<float>{ forward.x, 0.0f, forward.z };
                        const auto level = levelRaw.length() > 1.0e-4f ? levelRaw.normalised() : juce::Vector3D<float>{ 0.0f, 0.0f, -1.0f };
                        body.active = true;
                        body.hideHead = true;
                        body.head = { feet.x, feet.y + (ownEye.height - ownEyeUp), feet.z };
                        body.look = { forward.x, forward.y, forward.z };
                        body.facing = { level.x, 0.0f, level.z };
                    }
                    if (!body.active) body.armsSolved = 0;
                    // The stand-in gloves show only while the body's own arms do not reach (docs/PLAYER_BODY.md §5).
                    viewport_.SetBodyHands(body.active && body.armsSolved > 0);
                }
            }
        }
        {
            // Other players' bodies follow their replicated headset and controllers.
            std::vector<character::PlayerTracking> others;
            if (const auto rows = client_.ObservedVrPlayers(); rows.isArray())
                for (const auto& row : *rows.getArray()) {
                    engine::vr::Tracking tracking;
                    if (DecodeTracking(row.getProperty("tracking", {}), tracking))
                        others.emplace_back(row.getProperty("entity", {}).toString(), tracking);
                }
            std::lock_guard lock(world_.RegistryMutex());
            character::PoseOtherBodies(world_.Registry(), ownEntity, others, vrSettings_.eyeUp, vrSettings_.eyeAhead);
        }
        // Equipment (docs/EQUIPMENT.md): the game's sockets for drawing, and the player's hands reaching for body slots.
        if (const auto revision = client_.Items().SocketsRevision(); revision != equipmentSocketsRevision_) {
            equipmentSocketsRevision_ = revision;
            viewport_.SetEquipmentSockets(client_.Items().GameSockets());
        }
        // Vegetation the server has felled or harvested is not drawn (docs/VEGETATION.md).
        if (const auto token = client_.Vegetation().ChangeToken(); token != vegetationToken_) {
            vegetationToken_ = token;
            viewport_.SetVegetationStates(client_.Vegetation().Snapshot());
        }
        if (own != poses.end() && gameplayVr_.isDisplayed() && viewport_.GameplayVRFrame().state == engine::vr::SessionState::running) {
            std::vector<items::ItemRequest> requests;
            {
                std::lock_guard lock(world_.RegistryMutex());
                requests = equipment_.UpdateVr(world_.Registry(), ownEntity, client_.Entity(), client_.Items(), gameplayVr_.tracking(),
                                               gameplayVr_.handCurls());
            }
            for (const auto& request : requests) client_.RequestItem(request);
            for (int hand = 0; hand < 2; ++hand) {
                gameplayVr_.setHandClaimed(hand, equipment_.Claims(hand));
                if (equipment_.TakePulse(hand)) viewport_.QueueGameplayHaptic(hand, .25f, .02f);
            }
        }
        gameUi_.runtime().setPublished(client_.PublishedApplication());
        // The sound device is claimed only once a plugin has something to play.
        if (presentation_.Mixer().VoiceCount() > 0) audioOutput_.Open();
        if (own != poses.end()) {
            const auto head = scene::ToJuceVector3D(own->second.position) + juce::Vector3D<float>(0.0f, ownEye.height, 0.0f);
            const auto look = viewport_.CameraForward();
            presentation_.Listener({head.x, head.y, head.z}, {look.x, look.y, look.z});
        }
        presentation_.Events(client_.TakeEvents());
        if (own != poses.end()) presentation_.Frame(static_cast<std::int64_t>(client_.Tick()), client_.PublishedApplication(), own->second.position);
        else presentation_.Frame(static_cast<std::int64_t>(client_.Tick()), client_.PublishedApplication(), {});
        gameUi_.update();
        const bool focused = !gameUi_.surface().blocksGameplay()
            && juce::TopLevelWindow::getActiveTopLevelWindow() == getTopLevelComponent();
        input_.PollOncePerFrame(focused);
        for (const auto& request : equipment_.UpdateDesktop(client_.Entity(), client_.Items(),
                 [this](const juce::String& action) { return input_.WasActionPressed(action); }))
            client_.RequestItem(request);
        {
            const auto container = items::ItemWorld::EntityContainer(client_.Entity());
            if (input_.WasActionPressed("PickUp")) {
                items::ItemId candidate = 0;
                {
                    std::lock_guard lock(world_.RegistryMutex());
                    const auto eye = viewport_.CameraPosition(), look = viewport_.CameraForward();
                    candidate = character::EquipmentClient::PickCandidate(world_.Registry(), client_.Items(), { eye.x, eye.y, eye.z }, { look.x, look.y, look.z });
                }
                if (const auto request = character::EquipmentClient::DesktopPickUp(client_.Entity(), client_.Items(), candidate))
                    client_.RequestItem(*request);
            }
            const bool iDown = juce::KeyPress::isKeyCurrentlyDown('I') && juce::TopLevelWindow::getActiveTopLevelWindow() == getTopLevelComponent();
            const bool closeKey = inventory_.isOpen(gameUi_.runtime()) && iDown && !inventoryKeyDown_ && !gameUi_.surface().hasKeyboardFocus(true);
            inventoryKeyDown_ = iDown;
            if (input_.WasActionPressed("Inventory") || closeKey) inventory_.toggle(gameUi_.runtime(), client_.Items(), container);
            inventory_.refresh(gameUi_.runtime(), client_.Items(), container);
        }
        const auto level = [&](const char* action, int key) {
            return input_.Bindings().actions.isEmpty()
                ? (focused && juce::Process::isForegroundProcess() && juce::KeyPress::isKeyCurrentlyDown(key) ? 1000 : 0)
                : input_.GetActionValuePerMille(action);
        };
        const int x = level("MoveRight", 'D') - level("MoveLeft", 'A');
        const int z = level("MoveBackward", 'S') - level("MoveForward", 'W');
        Input desktop{x, z, input_.IsActionActive("Jump")};
        // Developer drive (--commands): movement read from a file each frame instead of the keyboard, so a test can walk the
        // player without anyone's hands on this machine.
        if (commandsFile_ != juce::File{} && commandsFile_.existsAsFile() && commandsFile_.getSize() < 4096)
            if (const auto command = Decode(commandsFile_.loadFileAsString().toStdString(), 4096)) {
                const auto cx = Integer(Get(*command, "x"), -1000, 1000), cz = Integer(Get(*command, "z"), -1000, 1000);
                desktop = {cx ? static_cast<int>(*cx) : 0, cz ? static_cast<int>(*cz) : 0, static_cast<bool>(Get(*command, "jump"))};
            }
        client_.Submit(immersive.value_or(desktop));
        if (!immersive && input_.WasActionPressed("Interact")) {
            juce::String target;
            {
                std::lock_guard lock(world_.RegistryMutex());
                const auto selected = interactions_.selected();
                const auto& registry = world_.Registry();
                if (registry.valid(selected))
                    if (const auto* id = registry.try_get<scene::InstanceId>(selected)) target = id->value;
            }
            if (target.isNotEmpty()) client_.Request("interact", target);
        }
        if (deployment_) status_.setVisible(false);
        else status_.setText(client_.Scene()+"   |   Tick "+juce::String(static_cast<juce::int64>(client_.Tick())),juce::dontSendNotification);
        viewport_.PublishFrameSnapshot();
        viewport_.repaint();
    }

    GameplayClient client_;
    creation::assets::ProjectSession project_;
    creation::suite::SuiteSettings suite_;
    engine::vr::GameplaySettings vrSettings_;
    juce::String error_;
    juce::File diagnosticFile_;
    juce::File commandsFile_;
public:
    void SetDeveloperDrive(juce::File commands, bool predict) { commandsFile_ = std::move(commands); client_.SetPrediction(predict); }
private:
    unsigned diagnosticFrame_ = 0;
    engine::World world_;
    std::unique_ptr<physics::PhysicsWorld> vrQueryPhysics_;
    interaction::EditorInteraction interactions_{world_};
    input::InputActionSystem input_;
    ViewportComponent viewport_{world_, interactions_, viewport_};
    juce::Label status_;
    gameui::ProjectUi uiProject_;
    gameui::Session gameUi_;
    ClientPresentation presentation_{world_};
    audio::RuntimeAudioOutput audioOutput_{presentation_.Mixer()};
    vr::GameplayVr gameplayVr_{viewport_,gameUi_};
    character::EquipmentClient equipment_;
    character::InventoryView inventory_;
    bool inventoryKeyDown_ = false;
    std::uint64_t equipmentSocketsRevision_ = 0;
    std::uint64_t vegetationToken_ = ~std::uint64_t{0};
    deployment::ClientLaunch deployment_;
    bool demo_ = false, uiReady_ = false;
    bool connectPending_ = false;
    bool assetsRequested_ = false;
    developer::RuntimeCommands developerCommands_{developerOperations()};
    std::unique_ptr<developer::DeveloperApi> developerApi_;
    std::int64_t installed_ = 0;
    juce::String installedScene_;   // the scene of the installed baseline (a new one stops every sound)
};

class Window final : public juce::DocumentWindow {
public:
    explicit Window(std::unique_ptr<Content> content)
        : DocumentWindow("Djehuti Game Client", juce::Colours::black, DocumentWindow::allButtons)
    {
        setUsingNativeTitleBar(true);
        setResizable(true, true);
#if !CE_STANDALONE_RUNTIME
        setIcon(creation::ui::getSuiteLogoImage(creation::ui::SuiteLogoId::engine));
#endif
        setContentOwned(content.release(), true);
        centreWithSize(1280, 720);
        setVisible(true);
    }

    void closeButtonPressed() override { juce::JUCEApplication::getInstance()->systemRequestedQuit(); }
};
} // namespace

std::unique_ptr<juce::Component> MakePackagedRemote(ClientSettings client,deployment::ClientLaunch deploy,juce::File output,
                                                     bool requestVr,gameui::Session::ApplicationBridge bridge)
{
    const auto game=deploy.package->game;
    client.game={deploy.package->profile.applicationId,deploy.package->profile.version,deploy.package->content,deploy.package->layers};
    const auto simulated=deploy.simulated;
    return std::make_unique<Content>(std::move(client),creation::assets::ProjectSession{},creation::suite::SuiteSettings{},
        game,std::move(output),false,requestVr || simulated,simulated,std::move(deploy),std::move(bridge));
}

std::unique_ptr<juce::DocumentWindow> OpenRemoteGame(const juce::ArgumentList& arguments, juce::String& error)
{
    ClientSettings client{Option(arguments, "--join"), Option(arguments, "--gameplay-port").getIntValue(),
        Option(arguments, "--world"), Option(arguments, "--player"),
        juce::SystemStats::getEnvironmentVariable("DJEHUTI_GAMEPLAY_SECRET", {})};
    if (client.secret.isEmpty()) client.secret = JoinSecret(juce::SystemStats::getEnvironmentVariable("DJEHUTI_JOIN_PASSWORD", {}));
    if (client.address.isEmpty() || !Identifier(client.world) || !Identifier(client.player)
        || client.port < 1 || client.port > 65535 || client.secret.getNumBytesAsUTF8() < 24) {
        error = "Specify --join HOST --gameplay-port PORT --world WORLD --player PLAYER and a gameplay credential.";
        return {};
    }
    creation::assets::ProjectSession projectSession;
    creation::suite::SuiteSettings suite;
    project::GameDocumentInfo game;
    if (const auto id = Option(arguments, "--project"); id.isNotEmpty()) {
        creation::suite::SuiteSettingsStore store;
        suite = store.load(error);
        if (!creation::assets::ProjectWorkspaceService::openProject(suite, id, projectSession, error)) return {};
        juce::Array<project::GameDocumentInfo> games;
        if (!project::EngineGameDocumentStore::loadGames(projectSession, games, error)) return {};
        const auto selected = Option(arguments, "--game");
        const auto found = std::find_if(games.begin(), games.end(), [&](const auto& entry) {
            return selected.isEmpty() || entry.id == selected || entry.name.equalsIgnoreCase(selected);
        });
        if (found == games.end()) { error = "The authored game was not found."; return {}; }
        game = *found;
        // A --project server admits only clients with the same content layers (Content/ContentLayers.h).
        const auto stack = content::ProjectStack(assets::ProjectResources(projectSession), game);
        if (!stack.ok()) { error = stack.Error(); return {}; }
        client.game = AuthoredCompatibility(id, game.id, stack.content, stack.identities);
    }
    const auto diagnostic = Option(arguments, "--client-output");
    const auto output = diagnostic.isEmpty() ? juce::File{} : juce::File::getCurrentWorkingDirectory().getChildFile(diagnostic);
    const bool simulated=arguments.containsOption("--vr-sim") && vr::SimulationEnabled();
    // Developer testing: --simulate-latency MS delays what the server sends, --no-prediction shows the server's poses only,
    // --commands FILE drives movement from a file ({"x": -1000..1000, "z": ..., "jump": bool}).
    client.simulatedLatencyMs = std::clamp(Option(arguments, "--simulate-latency").getIntValue(), 0, 1000);
    client.connectTimeoutMs = std::clamp(Option(arguments, "--connect-timeout").getIntValue(), 0, 600000);
    auto content = std::make_unique<Content>(std::move(client),std::move(projectSession),std::move(suite),game,output,
            arguments.containsOption("--ui-fixture")
                && juce::SystemStats::getEnvironmentVariable("DJEHUTI_DEV_GAME_UI_FIXTURE",{})=="1",
            simulated || arguments.containsOption("--vr"),simulated);
    const auto commands = Option(arguments, "--commands");
    content->SetDeveloperDrive(commands.isEmpty() ? juce::File{} : juce::File::getCurrentWorkingDirectory().getChildFile(commands),
                               !arguments.containsOption("--no-prediction"));
    return std::make_unique<Window>(std::move(content));
}
} // namespace ce::gameplay
