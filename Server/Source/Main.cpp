#include <JuceHeader.h>

#include <algorithm>
#include <cmath>
#include <iostream>

#include "engine/world.h"
#include "Project/EngineGameDocument.h"
#include "Frust/EngineFrustHost.h"
#include "Physics/PhysicsWorld.h"
#include "Runtime/RuntimeDeveloperInspection.h"
#include "DeveloperApi/DeveloperApi.h"
#include "Gameplay/WorldSession.h"
#include "GameplayProcess.h"
#include "Deployment/ClientLaunch.h"
#include "Runtime/GameDataRuntime.h"
#include "Hosting/LocalServerHost.h"
#include "engine/application_store.h"
#include "engine/in_memory_persistence.h"
#include "engine/rocksdb_persistence.h"
#include "engine/sqlite_persistence.h"

#include <cstdio>
#include <filesystem>

#include <creation/assets/ProjectWorkspaceService.h>
#include <creation/suite/SuiteSettings.h>

namespace {

struct ServerConfig {
    double tickRateHz = 30.0;
    // -1 runs the server loop forever. A non-negative value is a useful
    // deterministic smoke-test mode for the host simulation clock.
    int ticks = -1;
    float dt = -1.0f; // <0: derive from tickRateHz.
    juce::String projectId;
    juce::String gameId;
    juce::String sceneId;
};

// Minimal launch-parameter parsing, standing in for the fuller config-file
// story required by capabilities spec section 2.5 ("configure via config
// file or launch parameters, without rebuilding the binary").
ServerConfig ParseArgs(const juce::ArgumentList& args) {
    ServerConfig config;
    if (auto index = args.indexOfOption("--tick-rate"); index >= 0 && index + 1 < args.size()) {
        config.tickRateHz = args[index + 1].text.getDoubleValue();
    }
    if (auto index = args.indexOfOption("--ticks"); index >= 0 && index + 1 < args.size()) {
        config.ticks = args[index + 1].text.getIntValue();
    }
    if (auto index = args.indexOfOption("--dt"); index >= 0 && index + 1 < args.size()) {
        config.dt = static_cast<float>(args[index + 1].text.getDoubleValue());
    }
    if (auto index = args.indexOfOption("--project"); index >= 0 && index + 1 < args.size()) config.projectId = args[index + 1].text;
    if (auto index = args.indexOfOption("--game"); index >= 0 && index + 1 < args.size()) config.gameId = args[index + 1].text;
    if (auto index = args.indexOfOption("--scene"); index >= 0 && index + 1 < args.size()) config.sceneId = args[index + 1].text;
    if (!std::isfinite(config.tickRateHz) || config.tickRateHz < 1.0 || config.tickRateHz > 1000.0)
        config.tickRateHz = 30.0;
    return config;
}

template <typename Document>
const Document* FindDocument(const juce::Array<Document>& documents, const juce::String& idOrName)
{
    for (const auto& document : documents)
        if (document.id == idOrName || document.name.equalsIgnoreCase(idOrName)) return &document;
    return nullptr;
}

bool OpenAuthoredGame(const ServerConfig& config, ce::runtime::RuntimeGameSource& source,
                      ce::project::SceneDocumentInfo& entry, juce::String& error)
{
    if (config.projectId.isEmpty()) return true;
    creation::suite::SuiteSettingsStore settingsStore;
    const auto settings = settingsStore.load(error);
    creation::assets::ProjectSession session;
    if (!creation::assets::ProjectWorkspaceService::openProject(settings, config.projectId, session, error)) return false;
    juce::Array<ce::project::GameDocumentInfo> games;
    if (!ce::project::EngineGameDocumentStore::loadGames(session, games, error)) return false;
    const auto* game = config.gameId.isEmpty() ? (games.isEmpty() ? nullptr : &games.getReference(0)) : FindDocument(games, config.gameId);
    if (game == nullptr) { error = "The requested Engine game was not found."; return false; }
    const auto* scene = config.sceneId.isEmpty()
        ? FindDocument(game->scenes, game->entrySceneId) : FindDocument(game->scenes, config.sceneId);
    if (scene == nullptr) { error = "The requested Engine scene was not found."; return false; }
    entry = *scene;
    source = ce::runtime::FromProject(std::move(session), *game);
    return true;
}

// The game's resources and game document, read-only, for game data. Opens the project a second time (cheap, read-only).
bool OpenProjectResources(const ServerConfig& config, ce::assets::GameResources& resources,
                          ce::project::GameDocumentInfo& game, juce::String& storeRoot, juce::String& error)
{
    creation::suite::SuiteSettingsStore settingsStore;
    const auto settings = settingsStore.load(error);
    creation::assets::ProjectSession session;
    if (!creation::assets::ProjectWorkspaceService::openProject(settings, config.projectId, session, error)) return false;
    juce::Array<ce::project::GameDocumentInfo> games;
    if (!ce::project::EngineGameDocumentStore::loadGames(session, games, error)) return false;
    const auto* found = config.gameId.isEmpty() ? (games.isEmpty() ? nullptr : &games.getReference(0)) : FindDocument(games, config.gameId);
    if (found == nullptr) { error = "The requested Engine game was not found."; return false; }
    game = *found;
    resources = ce::assets::ProjectResources(std::move(session));
    storeRoot = creation::suite::getCacheDirectory(settings).getChildFile("EngineData")
                    .getChildFile(config.projectId).getChildFile(game.id).getFullPathName();
    return true;
}

// --status-file (Source/Hosting/LocalServerHost.h): a host that launched this server reads its state, port and heartbeat from
// here. Any exit that did not publish a final state is reported as failed, with the details in the log.
struct HostedStatus {
    ce::hosting::ServerStatusWriter writer;
    juce::String world;
    int port = 0;
    bool finished = false;
    void Publish(ce::hosting::ServerState state, std::int64_t tick, const juce::String& error = {})
    {
        writer.Publish(state, port, world, tick, error);
        finished = state == ce::hosting::ServerState::stopped || state == ce::hosting::ServerState::failed;
    }
    ~HostedStatus()
    {
        if (!finished) writer.Publish(ce::hosting::ServerState::failed, port, world, 0, "The server exited with an error. See its log.");
    }
};

} // namespace

int main(int argc, char* argv[]) {
    juce::ScopedJuceInitialiser_GUI juceInit; // pulls in message loop/timer plumbing engine_core relies on.

    const juce::ArgumentList args(argc, argv);
    // --log-file: a detached, hosted server has no console. Send standard output and error to the host's log.
    if (const auto logPath = GameplayOption(args, "--log-file"); logPath.isNotEmpty()) {
        const auto log = juce::File::getCurrentWorkingDirectory().getChildFile(logPath);
        log.getParentDirectory().createDirectory();
        if (std::freopen(log.getFullPathName().toRawUTF8(), "a", stdout) == nullptr
            || std::freopen(log.getFullPathName().toRawUTF8(), "a", stderr) == nullptr)
            return 2;
        std::setvbuf(stdout, nullptr, _IOLBF, 4096);
    }
    const auto statusPath = GameplayOption(args, "--status-file");
    HostedStatus hosted{ce::hosting::ServerStatusWriter(statusPath.isEmpty() ? juce::File{}
        : juce::File::getCurrentWorkingDirectory().getChildFile(statusPath))};
    hosted.world = GameplayOption(args, "--world");
    hosted.Publish(ce::hosting::ServerState::starting, 0);
    namespace deploy=ce::deployment;
    const auto explicitPackage=GameplayOption(args,"--package");
    const auto beside=juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory();
    const auto packageRoot=explicitPackage.isEmpty() ? beside : juce::File::getCurrentWorkingDirectory().getChildFile(explicitPackage);
    std::shared_ptr<const deploy::Package> package;
    juce::File dataDirectory;
    juce::String packageError;
    if (explicitPackage.isNotEmpty() || packageRoot.getChildFile(deploy::manifestName).existsAsFile()) {
        package=deploy::Package::Open(packageRoot,packageError);
        if (!package || package->role!="server") {
            std::cerr << "[server] " << (packageError.isEmpty() ? juce::String("Expected a server distribution.") : packageError) << std::endl;
            return 2;
        }
        if (args.containsOption("--project") || args.containsOption("--gameplay-fixture") || args.containsOption("--join")) {
            std::cerr << "[server] Use the installed game's authored data and a server launch command." << std::endl;
            return 2;
        }
        dataDirectory=deploy::ResolveDataDirectory(*package,GameplayOption(args,"--data-dir"),packageError);
        if (dataDirectory==juce::File{}) { std::cerr << "[server] " << packageError << std::endl; return 2; }
    } else if (args.containsOption("--join")) return RunGameplayClientProbe(args);
    InstallGameplaySignalHandlers();
    ServerConfig config = ParseArgs(args);
    auto worldId=GameplayOption(args,"--world");
    if (package && worldId.isEmpty()) worldId=package->profile.world;
    const bool local=args.containsOption("--local");
    const bool remote=args.containsOption("--gameplay-port") || (package && config.ticks<0 && !local);
    const auto fixturePath = GameplayOption(args, "--gameplay-fixture");
    const auto shutdownPath = GameplayOption(args, "--stop-file");
    const auto shutdownFile = shutdownPath.isEmpty() ? juce::File{}
        : juce::File::getCurrentWorkingDirectory().getChildFile(shutdownPath);
    const auto stopping = [&] { return GameplayStopping() || (shutdownFile != juce::File{} && shutdownFile.existsAsFile()); };
    if ((local && (remote || config.ticks < 0)) || ((local || remote || fixturePath.isNotEmpty()) && worldId.isEmpty())
        || (worldId.isNotEmpty() && config.projectId.isEmpty() && fixturePath.isEmpty() && !package)) {
        std::cerr << "[server] Gameplay requires --world and an authored --project. Local console runs also require --ticks." << std::endl;
        return 2;
    }
    using namespace ce::developer;
    Settings developerSettings;
    try {
        if (!package || (deploy::developmentRuntime && package->profile.diagnostics)) developerSettings=ReadSettings();
        if (package) { developerSettings.allowAuthored=false; developerSettings.allowFixture=false; }
    } catch (const Failure& failure) {
        std::cerr << "[server] " << failure.message << std::endl;
        return 2;
    }

    ce::engine::World world;
    ce::physics::PhysicsWorld physics;
    physics.AttachToWorld(world);
    ce::frust::EngineFrustHost frustHost(world, true);
    // --session-params <file>: game-defined starting parameters (a JSON object), read by FRust through engine_session_*.
    if (const auto parametersPath = GameplayOption(args, "--session-params"); parametersPath.isNotEmpty()) {
        const auto file = juce::File::getCurrentWorkingDirectory().getChildFile(parametersPath);
        if (!file.existsAsFile() || file.getSize() > 64 * 1024 || !frustHost.setSessionParameters(file.loadFileAsString().toStdString())) {
            std::cerr << "[server] --session-params must name a JSON object file of at most 64 KiB." << std::endl;
            return 2;
        }
    }
    // Application-level persistence for this server, independent of the worlds it runs (engine_app_*): under the package's
    // data directory, or --app-store <dir> for a development server. Same provider as the world store.
    std::unique_ptr<ce::persistence::ApplicationStore> applicationStore;
    {
        auto appStorePath = GameplayOption(args, "--app-store");
        if (appStorePath.isEmpty() && package) appStorePath = dataDirectory.getChildFile("application").getFullPathName();
        if (appStorePath.isNotEmpty()) {
            using namespace ce::persistence;
            auto provider = GameplayOption(args, "--provider");
            if (provider.isEmpty()) provider = package ? package->profile.provider : juce::String("sqlite");
            const auto directory = std::filesystem::u8path(juce::File::getCurrentWorkingDirectory().getChildFile(appStorePath).getFullPathName().toStdString());
            std::shared_ptr<StorageProvider> storage;
            std::string storageError = "Unknown persistence provider.";
            if (provider == "memory") storage = CreateInMemoryProvider();
            else if (provider == "rocksdb") { auto made = CreateRocksDBProvider({directory}); if (made) storage = std::move(made).Value(); else storageError = made.Error().message; }
            else if (provider == "sqlite") { auto made = CreateSQLiteProvider({directory}); if (made) storage = std::move(made).Value(); else storageError = made.Error().message; }
            const auto applicationId = package ? package->profile.applicationId : (config.gameId.isNotEmpty() ? config.gameId : juce::String("development"));
            if (storage) {
                auto opened = ApplicationStore::Open(std::move(storage), {applicationId.toStdString(), {}, provider != "memory"});
                if (opened) applicationStore = std::move(opened).Value();
                else storageError = opened.Error().message;
            }
            if (!applicationStore) {
                std::cerr << "[server] Application data could not be opened: " << storageError << std::endl;
                return 2;
            }
            frustHost.setApplicationStore(applicationStore.get());
        }
    }
    const float stepDt = config.dt >= 0.0f ? config.dt : static_cast<float>(1.0 / config.tickRateHz);
    ce::runtime::RuntimeWorldRunner worldRuntime(world, physics, frustHost, stepDt);

    juce::String loadError;
    ce::runtime::GameDataRuntime gameData;
    std::unique_ptr<ce::gameplay::GameplayStore> store;
    std::unique_ptr<ce::gameplay::WorldSession> authority;
    if (worldId.isNotEmpty()) {
        auto provider=GameplayOption(args,"--provider");
        if (provider.isEmpty()) provider=package ? package->profile.provider : juce::String("memory");
        const auto interval=GameplayOption(args,"--checkpoint-ticks");
        auto storePath=GameplayOption(args,"--store");
        if (package && provider!="memory") {
            const auto directory=storePath.isEmpty() ? dataDirectory.getChildFile("worlds").getChildFile("server")
                : juce::File::getCurrentWorkingDirectory().getChildFile(storePath);
            if (!deploy::CheckWorldVersion(*package,directory,worldId,loadError)) {
                std::cerr << "[server] " << loadError << std::endl;
                return 2;
            }
            storePath=directory.getFullPathName();
        }
        ce::gameplay::StoreSettings storage{worldId,provider,storePath,interval.isEmpty() ? 30 : interval.getIntValue()};
        {
            // Game-defined databases: authored ones from the project or package, runtime ones in this world's checkpoint.
            ce::assets::GameResources resources;
            ce::project::GameDocumentInfo game;
            juce::String projectId, gameStore;
            if (package) {
                resources=package->resources;
                game=package->game;
                projectId=package->profile.applicationId;
                gameStore=dataDirectory.getChildFile("gamedata").getFullPathName();
            } else if (fixturePath.isNotEmpty() && storePath.isNotEmpty() && juce::File::getCurrentWorkingDirectory().getChildFile(fixturePath).getChildFile("data").isDirectory()) {
                // A development fixture's game data: <fixture>/data/<database>/{schema,data}.json stand for the game's project files.
                const auto root=juce::File::getCurrentWorkingDirectory().getChildFile(fixturePath);
                game.id="gameplay-fixture";
                projectId="gameplay-fixture";
                const auto prefix=game.assetRoot();
                const auto local=[root,prefix](const juce::String& path) {
                    return path.startsWith(prefix) ? root.getChildFile(path.substring(prefix.length())) : juce::File{};
                };
                resources.read=[local](const juce::String& path,juce::MemoryBlock& data) {
                    const auto file=local(path);
                    return file!=juce::File{} && file.existsAsFile() && file.loadFileAsData(data);
                };
                resources.entries=[root,prefix] {
                    juce::StringArray names;
                    for (const auto& file : root.getChildFile("data").findChildFiles(juce::File::findFiles,true))
                        names.add(prefix+file.getRelativePathFrom(root).replaceCharacter('\\','/'));
                    return names;
                };
                gameStore=juce::File::getCurrentWorkingDirectory().getChildFile(storePath).getChildFile("gamedata").getFullPathName();
            } else if (config.projectId.isNotEmpty()) {
                projectId=config.projectId;
                if (!OpenProjectResources(config,resources,game,gameStore,loadError)) { std::cerr << "[server] " << loadError << std::endl; return 2; }
            }
            if (resources) {
                gameData=ce::runtime::OpenGameData(std::make_shared<ce::runtime::ResourcesGameDataVfs>(resources),projectId,game,
                                                   gameStore,provider,false,loadError);
                if (!gameData) { std::cerr << "[server] " << loadError << std::endl; return 2; }
                storage.gameData=gameData.runtime;
                frustHost.setDataBridge(gameData.bridge);
            }
        }
        store = std::make_unique<ce::gameplay::GameplayStore>(std::move(storage));
        if (!store->Open(loadError)) { std::cerr << "[server] " << loadError << std::endl; return 2; }
        ce::gameplay::SessionPolicy policy;
        const auto capacity = GameplayOption(args, "--max-players");
        if (capacity.isNotEmpty()) {
            policy.capacity = capacity.getIntValue();
            if (policy.capacity < 1 || policy.capacity > ce::gameplay::maximumConnections) {
                std::cerr << "[server] Invalid gameplay player capacity." << std::endl;
                return 2;
            }
        }
        const auto setting=[&](const char* key,const juce::String& fallback) {
            const auto value=GameplayOption(args,key);
            return value.isEmpty() ? fallback : value;
        };
        const auto regionSize=setting("--region-size",package ? package->profile.regionSize : juce::String{});
        const auto streamRadius=setting("--stream-radius",package ? package->profile.streamRadius : juce::String{});
        const auto shape=setting("--stream-shape",package ? package->profile.neighborhood : juce::String{});
        if (package) policy.game={package->profile.applicationId,package->profile.version,package->contentId};
        if (regionSize.isNotEmpty()) {
            if (!ce::gameplay::ConfigureSpatialSettings(policy.spatial,regionSize,streamRadius,shape)) {
                std::cerr << "[server] Invalid spatial streaming settings." << std::endl;
                return 2;
            }
        }
        if (remote) {
            const auto configFile = juce::File::getCurrentWorkingDirectory().getChildFile(GameplayOption(args, "--credentials"));
            if (package && (configFile==package->directory || configFile.isAChildOf(package->directory))) {
                std::cerr << "[server] Keep operator credentials outside the distribution." << std::endl;
                return 2;
            }
            policy.authenticate=ce::gameplay::DevelopmentIdentities(configFile,loadError);
            if (!policy.authenticate) { std::cerr << "[server] " << loadError << std::endl; return 2; }
        }
        authority = std::make_unique<ce::gameplay::WorldSession>(world, physics, frustHost, worldRuntime, *store, std::move(policy));
        if (remote) {
            const auto listen=GameplayOption(args,"--bind");
            if (package && listen.isNotEmpty() && listen!="127.0.0.1" && !args.containsOption("--trusted-network")) {
                std::cerr << "[server] A non-loopback bind requires --trusted-network. Use a trusted LAN or encrypted tunnel." << std::endl;
                return 2;
            }
            const auto value=setting("--gameplay-port",package ? package->profile.port : juce::String{});
            const bool valid = value.isNotEmpty() && value.containsOnly("0123456789") && value.getLargeIntValue() <= 65535;
            if (!valid || !authority->Listen(listen.isEmpty() ? juce::String("127.0.0.1") : listen, value.getIntValue(), loadError)) {
                std::cerr << "[server] Could not start the gameplay listener. " << loadError << std::endl;
                return 2;
            }
        }
    }
    const auto start = [&](Source requested) {
        ce::runtime::RuntimeGameSource source;
        ce::project::SceneDocumentInfo scene;
        loadError.clear();
        if (package) {
            scene=*package->entry();
            auto game=package->game;
            game.vr=deploy::Presentation(package->profile,game.vr);
            source=ce::runtime::FromResources(package->resources,std::move(game));
        } else if (requested == Source::authored && fixturePath.isNotEmpty()) {
            source = AuthoredGameplayFixture(juce::File::getCurrentWorkingDirectory().getChildFile(fixturePath));
            scene = source.game.scenes.getFirst();
            if (args.containsOption("--vr-fixture")) {
                source.game.vr.presentation=ce::engine::vr::Presentation::both;
                source.game.vr.replicateTracking=true;
            }
        } else if (requested == Source::fixture) {
            source = ce::runtime::DeveloperFixture();
            if (!source.game.scenes.isEmpty())
                scene = source.game.scenes.getFirst();
        } else if (!OpenAuthoredGame(config, source, scene, loadError)) {
            return false;
        }
        const bool started = authority ? authority->Start(std::move(source), std::move(scene))
                                       : worldRuntime.Start(std::move(source), std::move(scene));
        if (started) return true;
        loadError = authority ? authority->Error() : worldRuntime.LastError();
        return false;
    };
    const auto tickIntervalMs = std::max(1, static_cast<int>(1000.0 / config.tickRateHz));
    const auto tick = [&] { if (authority) authority->Tick(); else worldRuntime.Tick(); };
    const auto stop = [&] { if (authority) return authority->Stop(); worldRuntime.Stop(); return true; };

    if (authority || !developerSettings.enabled || config.ticks >= 0) {
        if (!start(Source::authored)) {
            std::cerr << "[server] failed to start the runtime: " << loadError << std::endl;
            return 2;
        }
    }

    if (local) { hosted.finished = true; return RunLocalGameplayProbe(*authority, args, config.ticks); }
    if (remote) std::cout << "Gameplay UDP port " << authority->Port() << std::endl;
    hosted.world = worldId;
    if (remote) hosted.port = authority->Port();
    hosted.Publish(ce::hosting::ServerState::running, world.CurrentTick());
    // The final state a host sees: stopping while the world checkpoints, then stopped or failed.
    const auto finish = [&](bool stopped) {
        hosted.Publish(stopped ? ce::hosting::ServerState::stopped : ce::hosting::ServerState::failed, world.CurrentTick(),
                       stopped ? juce::String{} : (loadError.isNotEmpty() ? loadError : juce::String("The world could not be stopped cleanly.")));
        return stopped ? 0 : 2;
    };
    const auto stopHosted = [&] {
        hosted.Publish(ce::hosting::ServerState::stopping, world.CurrentTick());
        return finish(stop());
    };
    if (config.ticks >= 0) {
        for (int i = 0; i < config.ticks; ++i) { if (authority) authority->Pump(); tick(); }
        std::cout << "[server] completed " << world.CurrentTick() << " ticks" << std::endl;
        return stopHosted();
    }

    if (developerSettings.enabled) {
        developerSettings.allowAuthored = config.projectId.isNotEmpty() || fixturePath.isNotEmpty();
        if (authority) developerSettings.allowFixture = false;
        const bool fixtureAllowed = developerSettings.allowFixture;
        auto phase = worldRuntime.IsPlaying() ? Phase::running : Phase::stopped;
        RuntimeCommands runtime({
            [&] { return phase; },
            [&] { return world.CurrentTick(); },
            [&](Source source) {
                if (source == Source::authored && config.projectId.isEmpty() && fixturePath.isEmpty()) return false;
                if (!start(source)) return false;
                phase = Phase::running;
                return true;
            },
            [&] { phase = Phase::paused; },
            [&] { phase = Phase::running; return true; },
            [&] { if (!stop()) return false; phase = Phase::stopped; return true; },
            tick,
            [&] {
                auto diagnostics = ce::runtime::RuntimeDiagnostics(worldRuntime, world, fixtureAllowed);
                auto* properties = diagnostics.getDynamicObject();
                properties->setProperty("tickRateHz", config.tickRateHz);
                properties->setProperty("authoredConfigured", config.projectId.isNotEmpty() || fixturePath.isNotEmpty());
                if (authority) properties->setProperty("gameplay", authority->Diagnostics());
                if (loadError.isNotEmpty()) properties->setProperty("runtimeError", loadError);
                return diagnostics;
            }
        });
        try {
            auto mount = store ? store->InspectableMount() : MakeTestMount(developerSettings);
            DeveloperApi api(std::move(developerSettings), "server", JUCE_APPLICATION_VERSION_STRING, runtime, std::move(mount));
            if (gameData) api.SetGameData([host = gameData.host] { return host; });
            const auto port = api.Start();
            std::cout << "Developer API http://127.0.0.1:" << port << std::endl;
            while (!stopping()) {
                api.PumpOwner();
                if (authority) authority->Pump();
                if (phase == Phase::running) tick();
                hosted.writer.Heartbeat(hosted.port, hosted.world, world.CurrentTick());
                juce::Thread::sleep(tickIntervalMs);
            }
            return stopHosted();
        } catch (const Failure& failure) {
            std::cerr << "[server] " << failure.message << std::endl;
            return 2;
        } catch (...) {
            std::cerr << "[server] Developer API host failed." << std::endl;
            return 2;
        }
    }

    std::cout << "Creation Engine dedicated server starting at " << config.tickRateHz << " Hz." << std::endl;
    const auto startTime = juce::Time::getMillisecondCounterHiRes();
    while (!stopping()) {
        if (authority) authority->Pump();
        tick();
        if (world.CurrentTick() % static_cast<ce::engine::Tick>(config.tickRateHz * 10) == 0) {
            const auto uptimeSeconds = (juce::Time::getMillisecondCounterHiRes() - startTime) / 1000.0;
            std::cout << "[server] tick=" << world.CurrentTick() << " uptime=" << uptimeSeconds << "s" << std::endl;
        }
        hosted.writer.Heartbeat(hosted.port, hosted.world, world.CurrentTick());
        juce::Thread::sleep(tickIntervalMs);
    }
    return stopHosted();
}
