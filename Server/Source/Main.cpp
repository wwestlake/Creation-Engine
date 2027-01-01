#include <JuceHeader.h>
#include "Steam/SteamBridgeImpl.h"
#include "Steam/SteamConfig.h"

#include <algorithm>
#include <cmath>
#include <iostream>

#include "engine/world.h"
#include "Project/EngineGameDocument.h"
#include "Frust/EngineFrustHost.h"
#include "Runtime/ScriptCacheLocation.h"
#include "Runtime/ScriptPrecompile.h"
#include "Physics/PhysicsWorld.h"
#include "Runtime/RuntimeDeveloperInspection.h"
#include "DeveloperApi/DeveloperApi.h"
#include "Gameplay/WorldSession.h"
#include "Character/ServerCharacters.h"
#include "Gameplay/LanDiscovery.h"
#include "Gameplay/ServerCoordinator.h"
#include "GameplayProcess.h"
#include "Deployment/ClientLaunch.h"
#include "Runtime/GameDataRuntime.h"
#include "Hosting/LocalServerHost.h"
#include "Content/ContentLayers.h"
#include "Diagnostics/Unattended.h"
#include "Diagnostics/StartupCost.h"

#include <cstdio>
#include <filesystem>

#include <creation/assets/ProjectWorkspaceService.h>
#include <creation/suite/SuiteSettings.h>

namespace {

// Diagnostics (connection, authentication and session events) go to the server's standard output, line by line.
class ConsoleLogger final : public juce::Logger {
    void logMessage(const juce::String& message) override { std::cout << message << std::endl; }
};

struct ServerConfig {
    double tickRateHz = 30.0;
    // -1 runs the server loop forever. A non-negative value is a useful
    // deterministic smoke-test mode for the host simulation clock.
    int ticks = -1;
    float dt = -1.0f; // <0: derive from tickRateHz.
    juce::String projectId;
    juce::String gameId;
    juce::String sceneId;
    juce::String layers;   // --layers a,b|none: the content layer load order for this run (else the project's saved one)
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
    if (auto index = args.indexOfOption("--layers"); index >= 0 && index + 1 < args.size()) config.layers = args[index + 1].text;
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
    source = ce::runtime::FromProject(std::move(session), *game, config.layers);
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
        if (state != ce::hosting::ServerState::starting) writer.stage = {};
        writer.Publish(state, port, world, tick, error);
        finished = state == ce::hosting::ServerState::stopped || state == ce::hosting::ServerState::failed;
    }
    // One step of startup, for the status file (a waiting player sees it) and the log with seconds since the process began.
    double began = juce::Time::getMillisecondCounterHiRes();
    void Stage(const juce::String& text)
    {
        writer.stage = text;
        writer.Publish(ce::hosting::ServerState::starting, port, world, 0);
        std::cout << "[startup] " << juce::String((juce::Time::getMillisecondCounterHiRes() - began) / 1000.0, 1) << " s: " << text << std::endl;
    }
    ~HostedStatus()
    {
        if (!finished) writer.Publish(ce::hosting::ServerState::failed, port, world, 0, "The server exited with an error. See its log.");
    }
};

// --coordinator <server directory>: the lobby and the manager of this server's world processes (Gameplay/ServerCoordinator.h).
int RunCoordinator(const juce::ArgumentList& args)
{
    ce::gameplay::CoordinatorConfig config;
    const auto here = juce::File::getCurrentWorkingDirectory();
    config.directory = here.getChildFile(GameplayOption(args, "--coordinator"));
    config.executable = juce::File::getSpecialLocation(juce::File::currentExecutableFile);
    if (const auto package = GameplayOption(args, "--package"); package.isNotEmpty()) config.package = here.getChildFile(package);
    for (const auto* option : {"--project", "--game", "--scene", "--layers", "--tick-rate"})
        if (const auto value = GameplayOption(args, option); value.isNotEmpty()) config.worldArguments.addArray({option, value});
    if (const auto bind = GameplayOption(args, "--bind"); bind.isNotEmpty()) config.bind = bind;
    config.trustedNetwork = args.containsOption("--trusted-network");
    config.port = GameplayOption(args, "--gameplay-port").getIntValue();
    config.lobbyScene = GameplayOption(args, "--lobby-scene");
    if (config.port < 1 || config.port > 65535) { std::cerr << "[server] A coordinator needs --gameplay-port." << std::endl; return 2; }
    if (config.bind != "127.0.0.1" && !config.trustedNetwork) {
        std::cerr << "[server] A non-loopback bind requires --trusted-network. Use a trusted LAN or encrypted tunnel." << std::endl;
        return 2;
    }
    const auto stopPath = GameplayOption(args, "--stop-file");
    const auto stopFile = stopPath.isEmpty() ? juce::File{} : here.getChildFile(stopPath);
    InstallGameplaySignalHandlers();
    ce::gameplay::ServerCoordinator coordinator(std::move(config));
    juce::String error;
    if (!coordinator.Start(error)) { std::cerr << "[FATAL-UNATTENDED] [coordinator] " << error << std::endl; return 2; }
    std::cout << "Server lobby UDP port " << coordinator.Port() << std::endl;
    const auto statusPath = GameplayOption(args, "--status-file"); // a game hosting this server watches it
    ce::hosting::ServerStatusWriter status(statusPath.isEmpty() ? juce::File{} : here.getChildFile(statusPath));
    status.Publish(ce::hosting::ServerState::running, coordinator.Port(), "coordinator", 0);
    std::unique_ptr<ce::gameplay::lan::Responder> announcer;
    bool announceFailed = false;
    while (!GameplayStopping() && !(stopFile != juce::File{} && stopFile.existsAsFile())) {
        coordinator.Pump();
        int capacity = 0, worlds = 0;
        coordinator.Totals(status.players, capacity, worlds);
        status.Heartbeat(coordinator.Port(), "coordinator", 0);
        // The announcement can be switched on and off from the lobby while the server runs.
        const bool announce = coordinator.Access().Get().announce;
        if (announce && !announcer && !announceFailed) {
            announcer = std::make_unique<ce::gameplay::lan::Responder>();
            juce::String problem;
            if (!announcer->Start(problem)) {
                std::cerr << "[coordinator] Not announced on the local network. " << problem << std::endl;
                announcer.reset();
                announceFailed = true;
            }
        } else if (!announce) {
            announcer.reset();
            announceFailed = false;
        }
        if (announcer) announcer->Pump([&] {
            const auto settings = coordinator.Access().Get();
            ce::gameplay::lan::ServerInfo info;
            info.name = settings.name;
            info.world = ce::gameplay::lobbyWorldName;
            info.version = JUCE_APPLICATION_VERSION_STRING;
            info.port = coordinator.Port();
            coordinator.Totals(info.players, info.capacity, info.worlds);
            info.password = settings.join == ce::gameplay::ServerAccess::Join::password;
            info.open = settings.join == ce::gameplay::ServerAccess::Join::open;
            return info;
        });
        juce::Thread::sleep(20);
    }
    std::cout << "[coordinator] stopping its worlds" << std::endl;
    coordinator.Stop(60000);
    status.Publish(ce::hosting::ServerState::stopped, 0, "coordinator", 0);
    return 0;
}

} // namespace

int RunScriptPreparation(const juce::ArgumentList& args)
{
    const auto option = [&args](const char* name) {
        const auto index = args.indexOfOption(name);
        return index >= 0 && index + 1 < args.size() ? args[index + 1].text : juce::String{};
    };
    if (const auto cache = option("--cache-dir"); cache.isNotEmpty())
        _putenv_s("FRUST_JIT_CACHE_DIR", // the named folder, whatever the caller's own cache is
                  juce::File::getCurrentWorkingDirectory().getChildFile(cache).getFullPathName().toRawUTF8());
    juce::String error;
    ce::runtime::RuntimeGameSource source;
    std::shared_ptr<const ce::deployment::Package> package;
    ce::assets::GameResources resources;
    ce::project::GameDocumentInfo game;
    if (const auto folder = option("--package"); folder.isNotEmpty()) {
        package = ce::deployment::Package::Open(juce::File::getCurrentWorkingDirectory().getChildFile(folder), error);
        if (package) {
            resources = package->resources;
            game = package->game;
            source = ce::runtime::FromResources(package->resources, package->game);
        }
    } else {
        auto config = ParseArgs(args);
        ce::project::SceneDocumentInfo entry;
        if (config.projectId.isEmpty()) error = "Name a package (--package DIR) or a game (--project ID --game ID).";
        else if (OpenAuthoredGame(config, source, entry, error)) {
            game = source.game;
            creation::assets::ProjectSession session;
            const auto settings = creation::suite::SuiteSettingsStore{}.load(error);
            if (creation::assets::ProjectWorkspaceService::openProject(settings, config.projectId, session, error))
                resources = ce::assets::ProjectResources(session);
        }
    }
    if (error.isNotEmpty() || !ce::runtime::CompileGameScripts(source, resources, game, error)) {
        std::cerr << "[server] " << error << std::endl;
        return 2;
    }
    return 0;
}

int main(int argc, char* argv[]) {
    juce::ScopedJuceInitialiser_GUI juceInit; // pulls in message loop/timer plumbing engine_core relies on.
    static auto* consoleLogger = new ConsoleLogger(); // lives to process exit so late shutdown logging stays valid
    juce::Logger::setCurrentLogger(consoleLogger);

    const juce::ArgumentList args(argc, argv);
    if (args.containsOption("--browse")) {
        juce::Array<juce::var> list;
        for (const auto& server : ce::gameplay::lan::Browse(1500)) {
            auto* item = new juce::DynamicObject();
            item->setProperty("address", server.address); item->setProperty("port", server.port); item->setProperty("name", server.name);
            item->setProperty("world", server.world); item->setProperty("players", server.players); item->setProperty("capacity", server.capacity);
            item->setProperty("password", server.password); item->setProperty("open", server.open);
            item->setProperty("worlds", server.worlds);
            list.add(juce::var(item));
        }
        std::cout << juce::JSON::toString(juce::var(list), true) << std::endl;
        return 0;
    }
    if (args.containsOption("--unattended")) ce::diagnostics::SetUnattended(true); // headless server never opens dialogs; marks fatal errors for automated runs
    // --log-file: a detached, hosted server has no console. Send standard output and error to the host's log.
    if (const auto logPath = GameplayOption(args, "--log-file"); logPath.isNotEmpty()) {
        const auto log = juce::File::getCurrentWorkingDirectory().getChildFile(logPath);
        log.getParentDirectory().createDirectory();
        if (std::freopen(log.getFullPathName().toRawUTF8(), "a", stdout) == nullptr
            || std::freopen(log.getFullPathName().toRawUTF8(), "a", stderr) == nullptr)
            return 2;
        std::setvbuf(stdout, nullptr, _IOLBF, 4096);
    }
    // Fills the script cache for a game and exits. A Debug program has the Release build of this one do its compiling
    // (Runtime/ScriptPrecompile.h); an export uses it to ship the scripts already compiled.
    if (args.containsOption("--prepare-game-scripts")) return RunScriptPreparation(args);
    if (args.containsOption("--coordinator")) return RunCoordinator(args);
    if (args.containsOption("--lobby")) return RunLobbyClient(args);
    if (args.containsOption("--multiplayer-calls")) return RunMultiplayerCalls(args);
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
        if (dataDirectory==juce::File{}) { std::cerr << "[FATAL-UNATTENDED] [server] " << packageError << std::endl; return 2; }
        // Content layers: the server distribution's layers/, the data directory's layers/ and --layer-dir (a hosting client
        // passes its players' mods folder); --layers a,b|none sets the order.
        juce::Array<juce::File> extra;
        if (const auto dir=GameplayOption(args,"--layer-dir"); dir.isNotEmpty()) extra.add(juce::File::getCurrentWorkingDirectory().getChildFile(dir));
        package=deploy::WithLayers(std::move(package),dataDirectory,GameplayOption(args,"--layers"),packageError,extra);
        if (!package) { std::cerr << "[FATAL-UNATTENDED] [server] " << packageError << std::endl; return 2; }
        std::cout << "[server] " << package->layerSummary << std::endl;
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
    // --patch-file <path>: hot-loads the game's rules into the running world (docs/LIVE_PATCHING.md). Each time the file appears
    // the server re-reads its Behavior Pods and plugins from the project or fixture, swaps the changed ones in between ticks,
    // writes the report beside it as <path>.result.json and deletes the trigger. A dev API host does the same with runtime.patch.
    const auto patchPath = GameplayOption(args, "--patch-file");
    const auto patchFile = patchPath.isEmpty() ? juce::File{} : juce::File::getCurrentWorkingDirectory().getChildFile(patchPath);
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

    // Compiled scripts are kept between runs: beside a development server, in the data directory of an installed one.
    ce::runtime::UseScriptCache((package ? dataDirectory : juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory())
                                    .getChildFile("script-cache"));
    // A Debug server has its scripts compiled by the Release build first, and then only loads them.
    if (package) ce::runtime::RunScriptCompiler({"--package", package->directory.getFullPathName()});
    else if (config.projectId.isNotEmpty()) {
        juce::StringArray game{"--project", config.projectId};
        if (config.gameId.isNotEmpty()) game.addArray({"--game", config.gameId});
        if (config.layers.isNotEmpty()) game.addArray({"--layers", config.layers});
        ce::runtime::RunScriptCompiler(game);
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
    // Application-scope game data (player profiles, cross-save rosters) is opened with the game's other databases below, under
    // the game data store root's application/ folder, independent of the worlds this server runs (GameData/GameDataHost.h).
    const float stepDt = config.dt >= 0.0f ? config.dt : static_cast<float>(1.0 / config.tickRateHz);
    ce::runtime::RuntimeWorldRunner worldRuntime(world, physics, frustHost, stepDt);

    juce::String loadError;
    ce::runtime::GameDataRuntime gameData;
    std::unique_ptr<ce::gameplay::GameplayStore> store;
    std::unique_ptr<ce::gameplay::WorldSession> authority;
    std::shared_ptr<ce::gameplay::ServerAccess> access; // who may join (--access); absent: named accounts only
    std::unique_ptr<ce::gameplay::lan::Responder> announcer;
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
        hosted.Stage("Reading the game");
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
                if (!OpenProjectResources(config,resources,game,gameStore,loadError)) { std::cerr << "[FATAL-UNATTENDED] [server] " << loadError << std::endl; return 2; }
            }
            if (resources) {
                gameData=ce::runtime::OpenGameData(std::make_shared<ce::runtime::ResourcesGameDataVfs>(resources),projectId,game,
                                                   gameStore,provider,false,loadError);
                if (!gameData) { std::cerr << "[FATAL-UNATTENDED] [server] " << loadError << std::endl; return 2; }
                storage.gameData=gameData.runtime;
                frustHost.setDataBridge(gameData.bridge);
            }
            if (resources) {
                // A game that enables the Steam plugin gets the dedicated-server Steam interface (ticket validation); the plugin starts it.
                ce::steam::Config steamConfig;
                std::string steamError;
                const auto resourcesCopy=resources;
                if (ce::steam::LoadRuntimeConfig([resourcesCopy](const std::string& path,std::string& text) {
                        juce::MemoryBlock block;
                        if (!resourcesCopy.read(juce::String::fromUTF8(path.c_str()),block)) return false;
                        text.assign(static_cast<const char*>(block.getData()),block.getSize());
                        return true;
                    },game.codeRoot().toStdString(),steamConfig,steamError)) {
                    auto settings=steamConfig.RuntimeSettings();
                    if (const auto sdk=juce::SystemStats::getEnvironmentVariable("DJEHUTI_STEAM_SDK",{}); sdk.isNotEmpty()) settings.sdkPath=sdk.toStdString();
                    ce::steam::Runtime::Instance().Configure(settings);
                    frustHost.setSteamBridge(ce::steam::MakeSteamBridge());
                }
            }
        }
        hosted.Stage("Opening the world's save");
        store = std::make_unique<ce::gameplay::GameplayStore>(std::move(storage));
        if (!store->Open(loadError)) { std::cerr << "[FATAL-UNATTENDED] [server] " << loadError << std::endl; return 2; }
        ce::gameplay::SessionPolicy policy;
        hosted.Stage("Checking content");
        const auto capacity = GameplayOption(args, "--max-players");
        if (capacity.isNotEmpty()) {
            policy.capacity = capacity.getIntValue();
            if (policy.capacity < 1 || policy.capacity > ce::gameplay::maximumConnections) {
                std::cerr << "[server] Invalid gameplay player capacity." << std::endl;
                return 2;
            }
        }
        // Implausible-behaviour hook: --integrity-limit SCORE (0 never removes a player) and --integrity-decay PER_SECOND.
        for (const auto& [option, target] : {std::pair{"--integrity-limit", &policy.integrity.limit},
                                             std::pair{"--integrity-decay", &policy.integrity.decayPerSecond}}) {
            const auto value = GameplayOption(args, option);
            if (value.isEmpty()) continue;
            if (!value.containsOnly("0123456789.") || value.getDoubleValue() > 1.0e6) {
                std::cerr << "[server] Invalid " << option << "." << std::endl;
                return 2;
            }
            *target = value.getDoubleValue();
        }
        const auto setting=[&](const char* key,const juce::String& fallback) {
            const auto value=GameplayOption(args,key);
            return value.isEmpty() ? fallback : value;
        };
        ce::gameplay::SpatialConfigStrings gameSpatial;
        if (package) {
            policy.game={package->profile.applicationId,package->profile.version,package->content,package->layers};
            gameSpatial = {package->game.spatial.regionSize, package->game.spatial.streamRadius, package->game.spatial.neighborhood};
        } else if (config.projectId.isNotEmpty() && fixturePath.isEmpty()) {
            // An authored game: the project's content layers (its saved load order, or --layers) are part of what a client must share.
            ce::assets::GameResources base;
            ce::project::GameDocumentInfo game;
            juce::String unusedStore;
            if (!OpenProjectResources(config,base,game,unusedStore,loadError)) { std::cerr << "[FATAL-UNATTENDED] [server] " << loadError << std::endl; return 2; }
            gameSpatial = {game.spatial.regionSize, game.spatial.streamRadius, game.spatial.neighborhood};
            const auto stack=ce::content::ProjectStack(base,game,config.layers);
            std::cout << "[server] " << stack.Summary() << std::endl;
            if (!stack.ok()) { std::cerr << "[FATAL-UNATTENDED] [server] " << stack.Error() << std::endl; return 2; }
            policy.game=ce::gameplay::AuthoredCompatibility(config.projectId,game.id,stack.content,stack.identities);
        }
        const ce::gameplay::SpatialConfigStrings profileSpatial = package
            ? ce::gameplay::SpatialConfigStrings{package->profile.regionSize, package->profile.streamRadius, package->profile.neighborhood}
            : ce::gameplay::SpatialConfigStrings{};
        const auto resolvedSpatial = ce::gameplay::ResolveSpatialConfig(
            gameSpatial, package ? &profileSpatial : nullptr, nullptr);
        const auto regionSize=setting("--region-size", resolvedSpatial.regionSize);
        const auto streamRadius=setting("--stream-radius", resolvedSpatial.streamRadius);
        const auto shape=setting("--stream-shape", resolvedSpatial.neighborhood);
        if (regionSize.isNotEmpty()) {
            if (!ce::gameplay::ConfigureSpatialSettings(policy.spatial,regionSize,streamRadius,shape)) {
                std::cerr << "[server] Invalid spatial streaming settings." << std::endl;
                return 2;
            }
        }
        if (remote) {
            const auto configFile = juce::File::getCurrentWorkingDirectory().getChildFile(GameplayOption(args, "--credentials"));
            if (package && GameplayOption(args, "--tickets").isEmpty() && (configFile==package->directory || configFile.isAChildOf(package->directory))) {
                std::cerr << "[server] Keep operator credentials outside the distribution." << std::endl;
                return 2;
            }
            if (const auto path = GameplayOption(args, "--access"); path.isNotEmpty()) {
                access = std::make_shared<ce::gameplay::ServerAccess>();
                if (!access->Load(juce::File::getCurrentWorkingDirectory().getChildFile(path), loadError)) {
                    std::cerr << "[FATAL-UNATTENDED] [server] " << loadError << std::endl; return 2;
                }
            }
            // A world run by a server coordinator admits the players the lobby sent, by ticket.
            if (const auto path = GameplayOption(args, "--tickets"); path.isNotEmpty()) {
                const auto key = juce::File::getCurrentWorkingDirectory().getChildFile(path).loadFileAsString().trim();
                if (key.length() < 32 || !access) { std::cerr << "[FATAL-UNATTENDED] [server] --tickets needs a key file and --access." << std::endl; return 2; }
                policy.authenticate=ce::gameplay::TicketIdentities(key,access);
            } else policy.authenticate=ce::gameplay::DevelopmentIdentities(configFile,loadError,access);
            if (access) policy.banned=[access](const juce::String& player) { return access->Banned(player); };
            if (!policy.authenticate) { std::cerr << "[FATAL-UNATTENDED] [server] " << loadError << std::endl; return 2; }
        }
        policy.spawnCharacters = [&world] {
            ce::character::SpawnServerPlayerRoots(world, [](const juce::String& m) { juce::Logger::writeToLog("[server] " + m); });
        };
        policy.provisionSlot = [&world](const juce::String& slot) {
            return ce::character::AddServerPlayerSlot(world, slot, [](const juce::String& m) { juce::Logger::writeToLog("[server] " + m); });
        };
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
            // --scene names another of the game's scenes: the coordinator's lobby world.
            for (const auto& candidate : package->game.scenes)
                if (config.sceneId.isNotEmpty() && candidate.id == config.sceneId) scene=candidate;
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
        hosted.Stage("Loading the scene and game rules");
        if (!start(Source::authored)) {
            std::cerr << "[server] failed to start the runtime: " << loadError << std::endl;
            return 2;
        }
    }

    if (local) { hosted.finished = true; return RunLocalGameplayProbe(*authority, args, config.ticks); }
    if (remote) std::cout << "Gameplay UDP port " << authority->Port() << std::endl;
    std::cout << "[startup] costs: " << ce::diagnostics::StartupCost::Summary() << std::endl;
    hosted.world = worldId;
    if (remote) hosted.port = authority->Port();
    // A coordinator's worlds are reached through its lobby, so only the lobby announces itself.
    if (remote && access && access->Get().announce && !args.containsOption("--tickets")) {
        announcer = std::make_unique<ce::gameplay::lan::Responder>();
        juce::String problem;
        if (!announcer->Start(problem)) { std::cerr << "[server] Not announced on the local network. " << problem << std::endl; announcer.reset(); }
        else std::cout << "[server] Announcing on the local network." << std::endl;
    }
    auto accessChecked = juce::Time::getMillisecondCounter();
    const auto pumpNetwork = [&] {
        if (access && juce::Time::getMillisecondCounter() - accessChecked >= 1000) {
            accessChecked = juce::Time::getMillisecondCounter();
            access->Reload();
        }
        if (authority) { authority->Pump(); hosted.writer.players = authority->ActivePlayers(); hosted.writer.playerNames = authority->ActivePlayerNames(); }
        if (announcer) announcer->Pump([&] {
            const auto settings = access->Get();
            ce::gameplay::lan::ServerInfo info;
            info.name = settings.name;
            info.world = worldId;
            info.version = JUCE_APPLICATION_VERSION_STRING;
            info.port = authority->Port();
            info.players = authority->ActivePlayers();
            info.capacity = authority->Capacity();
            info.password = settings.join == ce::gameplay::ServerAccess::Join::password;
            info.open = settings.join == ce::gameplay::ServerAccess::Join::open;
            return info;
        });
    };
    hosted.Publish(ce::hosting::ServerState::running, world.CurrentTick());
    // The final state a host sees: stopping while the world checkpoints, then stopped or failed.
    const auto finish = [&](bool stopped) {
        hosted.Publish(stopped ? ce::hosting::ServerState::stopped : ce::hosting::ServerState::failed, world.CurrentTick(),
                       stopped ? juce::String{} : (loadError.isNotEmpty() ? loadError : juce::String("The world could not be stopped cleanly.")));
        return stopped ? 0 : 2;
    };
    const auto stopHosted = [&] {
        hosted.Publish(ce::hosting::ServerState::stopping, world.CurrentTick());
        // How long the stop took and where (the final checkpoint's phases), so shutdown cost can be seen from the console.
        const auto began = juce::Time::getMillisecondCounterHiRes();
        const bool stopped = stop();
        std::cout << "[server] stop took " << juce::roundToInt(juce::Time::getMillisecondCounterHiRes() - began) << " ms";
        if (authority) {
            const auto timing = authority->Diagnostics().getProperty("checkpointMillis", {});
            std::cout << "; last checkpoint " << juce::roundToInt(static_cast<double>(timing.getProperty("total", 0.0))) << " ms (snapshot "
                      << juce::roundToInt(static_cast<double>(timing.getProperty("snapshot", 0.0))) << ", regions "
                      << juce::roundToInt(static_cast<double>(timing.getProperty("regions", 0.0))) << ", commit "
                      << juce::roundToInt(static_cast<double>(timing.getProperty("commit", 0.0))) << ")";
        }
        std::cout << std::endl;
        return finish(stopped);
    };
    if (config.ticks >= 0) {
        for (int i = 0; i < config.ticks; ++i) { pumpNetwork(); tick(); }
        std::cout << "[server] completed " << world.CurrentTick() << " ticks" << std::endl;
        return stopHosted();
    }

    const auto checkPatchFile = [&] {
        if (patchFile == juce::File{} || !patchFile.existsAsFile()) return;
        const auto report = worldRuntime.Patch();
        const auto json = juce::JSON::toString(report.Describe(), true);
        patchFile.getSiblingFile(patchFile.getFileName() + ".result.json").replaceWithText(json);
        patchFile.deleteFile();
        std::cout << "[server] live patch: " << report.patched << " patched, " << report.failed << " failed, " << report.added
                  << " added, " << report.removed << " removed (" << report.milliseconds << " ms)" << std::endl;
    };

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
            },
            {}, {}, {}, {},
            {}, {}, {}, {}, {}, {},
            [&] { return worldRuntime.Patch().Describe(); }
        });
        try {
            auto mount = store ? store->InspectableMount() : MakeTestMount(developerSettings);
            DeveloperApi api(std::move(developerSettings), "server", JUCE_APPLICATION_VERSION_STRING, runtime, std::move(mount));
            if (gameData) api.SetGameData([host = gameData.host] { return host; });
            const auto port = api.Start();
            std::cout << "Developer API http://127.0.0.1:" << port << std::endl;
            while (!stopping()) {
                api.PumpOwner();
                checkPatchFile();
                pumpNetwork();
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
        checkPatchFile();
        pumpNetwork();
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
