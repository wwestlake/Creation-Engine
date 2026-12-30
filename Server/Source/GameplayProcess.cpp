#include "GameplayProcess.h"

#include "Gameplay/GameplayClient.h"
#include "Gameplay/LobbyClient.h"
#include "Gameplay/MultiplayerClient.h"
#include "Frust/PodCatalog.h"
#include "Plugins/ClientPresentation.h"
#include "Scene/EngineSceneSerializer.h"
#include "Scene/ObjectDefinitions.h"
#include "Content/ContentLayers.h"
#include "Project/EngineGameDocument.h"

#include <creation/assets/ProjectWorkspaceService.h>
#include <creation/suite/SuiteSettings.h>

#include <csignal>
#include <iostream>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#endif

using namespace ce;

namespace
{
volatile std::sig_atomic_t stopping = 0;

void StopSignal(int) { stopping = 1; }

#ifdef _WIN32
BOOL WINAPI StopConsole(DWORD type)
{
    if (type != CTRL_C_EVENT && type != CTRL_BREAK_EVENT) return FALSE;
    StopSignal(0);
    return TRUE;
}
#endif

juce::File ExplicitFile(const juce::ArgumentList& args, const char* option)
{
    const auto path = GameplayOption(args, option);
    return path.isEmpty() ? juce::File{} : juce::File::getCurrentWorkingDirectory().getChildFile(path);
}

gameplay::Message ReadCommands(const juce::File& file)
{
    if (!file.existsAsFile() || file.getSize() > 48 * 1024) return {};
    const auto payload = gameplay::Decode(file.loadFileAsString().toStdString(), 48 * 1024);
    return payload ? *payload : gameplay::Message{};
}

gameplay::Input ReadInput(const gameplay::Message& message)
{
    using namespace gameplay;
    const auto x = Integer(Get(message, "x"), -1000, 1000), z = Integer(Get(message, "z"), -1000, 1000);
    return {x ? static_cast<int>(*x) : 0, z ? static_cast<int>(*z) : 0};
}

int CheckWire(const gameplay::ClientSettings& settings, const juce::String& mode)
{
    using namespace gameplay;
    if (settings.address != "127.0.0.1") return 2;
    if (mode != "version" && mode != "malformed" && mode != "budget") return 2;
    Transport transport;
    juce::String error;
    if (!transport.Connect(settings.address, settings.port, error)) return 2;
    const auto expected = mode == "version" ? "incompatible_version" : mode == "budget" ? "message_budget" : "malformed";
    bool done = false, passed = false;
    const auto deadline = juce::Time::getMillisecondCounterHiRes() + 8000.0;
    while (!done && juce::Time::getMillisecondCounterHiRes() < deadline) {
        transport.Pump([&](const auto& event) {
            if (event.kind == Transport::Event::Kind::disconnected) { done = true; return; }
            if (event.kind != Transport::Event::Kind::message) return;
            const auto message = Decode(event.bytes);
            if (!message) return;
            const auto type = Get(*message, "type").toString();
            if (type == "challenge") {
                if (mode == "version")
                    transport.Send(event.connection, Lane::control,
                        Encode(Object({{"type", "hello"}, {"version", protocolVersion + 1},
                                       {"player", settings.player}, {"proof", "unused"}})));
                else if (mode == "budget")
                    transport.Send(event.connection, Lane::control, std::string(2049, ' '));
                else
                    transport.Send(event.connection, Lane::control, "{broken");
            }
            if (type == "rejected") {
                passed = Get(*message, "reason").toString() == expected;
                done = true;
                std::cout << "[protocol] " << Get(*message, "reason").toString() << std::endl;
            }
        });
        transport.Flush();
        juce::Thread::sleep(10);
    }
    return passed ? 0 : 3;
}

void WriteFile(const juce::File& path, const gameplay::Message& record)
{
    if (path != juce::File{}) path.replaceWithText(gameplay::Encode(record));
}
}

juce::String GameplayOption(const juce::ArgumentList& arguments, const juce::String& name)
{
    const auto position = arguments.indexOfOption(name);
    return position >= 0 && position + 1 < arguments.size() ? arguments[position + 1].text : juce::String{};
}

bool ReadClientOptions(const juce::ArgumentList& arguments, gameplay::ClientSettings& settings, juce::String& error)
{
    settings.address = GameplayOption(arguments, "--join");
    settings.port = GameplayOption(arguments, "--gameplay-port").getIntValue();
    settings.world = GameplayOption(arguments, "--world");
    settings.player = GameplayOption(arguments, "--player");
    settings.secret = juce::SystemStats::getEnvironmentVariable("DJEHUTI_GAMEPLAY_SECRET", {});
    // Without an account, the shared join password (or an open server's empty one) stands in (Gameplay/ServerAccess.h).
    if (settings.secret.isEmpty())
        settings.secret = gameplay::JoinSecret(juce::SystemStats::getEnvironmentVariable("DJEHUTI_JOIN_PASSWORD", {}));
    settings.simulatedLatencyMs = std::clamp(GameplayOption(arguments, "--simulate-latency").getIntValue(), 0, 1000);
    // A server installed from a game package admits only clients that name the same application, version and content build
    // (the Player reads them from its own package; the console client is told them).
    settings.game = {GameplayOption(arguments, "--game-application"), GameplayOption(arguments, "--game-version"), GameplayOption(arguments, "--game-content")};
    if (const auto layers = GameplayOption(arguments, "--game-layers"); layers.isNotEmpty() && layers != "none")
        settings.game.layers = juce::StringArray::fromTokens(layers, ",", "");
    // An authored game's server (--project) admits clients that run the same project content layers. The console client composes
    // them the same way: the project's saved load order, or --layers a,b|none.
    if (const auto project = GameplayOption(arguments, "--project"); project.isNotEmpty()) {
        creation::suite::SuiteSettingsStore store;
        const auto suite = store.load(error);
        creation::assets::ProjectSession session;
        juce::Array<project::GameDocumentInfo> games;
        if (!creation::assets::ProjectWorkspaceService::openProject(suite, project, session, error)
            || !project::EngineGameDocumentStore::loadGames(session, games, error)) return false;
        const auto selected = GameplayOption(arguments, "--game");
        const auto* game = games.isEmpty() ? nullptr : &games.getReference(0);
        for (const auto& candidate : games) if (candidate.id == selected || candidate.name.equalsIgnoreCase(selected)) game = &candidate;
        if (game == nullptr) { error = "The authored game was not found."; return false; }
        const auto stack = content::ProjectStack(assets::ProjectResources(std::move(session)), *game, GameplayOption(arguments, "--layers"));
        std::cout << stack.Summary() << std::endl;
        if (!stack.ok()) { error = stack.Error(); return false; }
        settings.game = gameplay::AuthoredCompatibility(project, game->id, stack.content, stack.identities);
    }
    if (settings.address.isEmpty() || settings.port < 1 || settings.port > 65535
        || !gameplay::Identifier(settings.world) || !gameplay::Identifier(settings.player)) {
        error = "Specify --join HOST --gameplay-port PORT --world WORLD --player PLAYER.";
        return false;
    }
    return true;
}

runtime::RuntimeGameSource AuthoredGameplayFixture(const juce::File& root)
{
    runtime::RuntimeGameSource source;
    source.game.id = "gameplay-fixture";
    source.game.name = "Authoritative gameplay fixture";
    source.game.entrySceneId = "entry";
    source.game.scenes.add(project::SceneDocumentInfo{"entry", "Entry", {}});
    source.readScene = [root](const auto& scene, auto& state, auto& error) {
        const auto file = root.getChildFile(scene.id + ".xml");
        state = juce::ValueTree::fromXml(file.loadFileAsString());
        if (state.hasType("CreationEngineScene")) return true;
        error = "Could not read the authored gameplay fixture.";
        return false;
    };
    source.readPods = [root](auto& pods, auto& error) {
        const auto file = root.getChildFile("gameplay-probe.frust");
        if (!file.existsAsFile()) { error = "The authored gameplay fixture Pod is missing."; return false; }
        pods.GetOrCreateSource("gameplay-probe", ce::frust::PodKind::Behavior) = file.loadFileAsString();
        return true;
    };
    // Authored object definitions the world can spawn, when the fixture has any.
    source.readObjectDefinitions = [root](auto& definitions, auto& error) {
        const auto file = root.getChildFile("objects.xml");
        if (!file.existsAsFile()) return true;
        return definitions.restore(juce::ValueTree::fromXml(file.loadFileAsString()), error);
    };
    // Plugins live in a plugins/ folder beside the fixture, as they do under a game's code root.
    source.readPlugins = [root](plugins::Catalog& catalog, juce::String& error) {
        const auto folder = root.getChildFile("plugins");
        if (!folder.isDirectory()) return true;
        std::vector<std::string> entries;
        for (const auto& file : folder.findChildFiles(juce::File::findFiles, false)) entries.push_back("plugins/" + file.getFileName().toStdString());
        std::string message;
        const auto read = [&root](const std::string& path, std::string& text) {
            const auto file = root.getChildFile(juce::String(path));
            if (!file.existsAsFile()) return false;
            text = file.loadFileAsString().toStdString();
            return true;
        };
        if (catalog.Discover(entries, "", read, message)) return true;
        error = "Plugins: " + juce::String(message);
        return false;
    };
    // Sounds live in an audio/ folder beside the fixture, as they do under a game's code root.
    source.readAudio = [root](const std::string& name, std::vector<std::uint8_t>& raw) {
        if (name.empty() || name.find("..") != std::string::npos) return false;
        const auto file = root.getChildFile("audio").getChildFile(juce::String(name));
        juce::MemoryBlock data;
        if (!file.existsAsFile() || !file.loadFileAsData(data)) return false;
        raw.assign(static_cast<const std::uint8_t*>(data.getData()), static_cast<const std::uint8_t*>(data.getData()) + data.getSize());
        return true;
    };
    // Cinematic sequences live in a cinematics/ folder beside the fixture.
    source.readSequence = [root](const std::string& name, std::string& text) {
        if (name.empty() || name.find("..") != std::string::npos) return false;
        const auto file = root.getChildFile("cinematics").getChildFile(juce::String(name) + ".sequence.json");
        if (!file.existsAsFile()) return false;
        text = file.loadFileAsString().toStdString();
        return true;
    };
    return source;
}

void InstallGameplaySignalHandlers()
{
    std::signal(SIGINT, StopSignal);
    std::signal(SIGTERM, StopSignal);
#ifdef _WIN32
    SetConsoleCtrlHandler(StopConsole, TRUE);
#endif
}

bool GameplayStopping() { return stopping != 0; }

int RunLobbyClient(const juce::ArgumentList& arguments)
{
    using namespace gameplay;
    LobbySettings settings;
    settings.address = GameplayOption(arguments, "--lobby");
    settings.port = GameplayOption(arguments, "--gameplay-port").getIntValue();
    settings.player = GameplayOption(arguments, "--player");
    settings.secret = juce::SystemStats::getEnvironmentVariable("DJEHUTI_GAMEPLAY_SECRET", {});
    if (settings.secret.isEmpty())
        settings.secret = JoinSecret(juce::SystemStats::getEnvironmentVariable("DJEHUTI_JOIN_PASSWORD", {}));
    if (settings.address.isEmpty() || settings.port < 1 || settings.port > 65535 || !gameplay::Identifier(settings.player)) {
        std::cerr << "Specify --lobby HOST --gameplay-port PORT --player PLAYER." << std::endl;
        return 2;
    }
    const bool joinWorld = arguments.containsOption("--join-world");
    auto operation = GameplayOption(arguments, "--operation");
    if (operation.isEmpty()) operation = joinWorld ? "enter" : "worlds";
    gameplay::Message request;
    if (const auto file = ExplicitFile(arguments, "--arguments-file"); file != juce::File{})
        request = juce::JSON::parse(file.loadFileAsString());
    if (const auto world = GameplayOption(arguments, "--world"); world.isNotEmpty()) {
        if (!request.isObject()) request = gameplay::Object();
        gameplay::Put(request, "world", world);
    }
    const auto limit = GameplayOption(arguments, "--connect-timeout").getIntValue();
    const auto deadline = juce::Time::getMillisecondCounter() + static_cast<juce::uint32>(limit > 0 ? limit : 600000);
    InstallGameplaySignalHandlers();
    LobbyClient lobby(settings);
    juce::String error;
    if (!lobby.Connect(error)) { std::cerr << error << std::endl; return 2; }
    int pending = 0;
    auto askAgain = juce::Time::getMillisecondCounter();
    while (!GameplayStopping() && juce::Time::getMillisecondCounter() < deadline) {
        lobby.Pump();
        const auto state = lobby.ConnectionState();
        if (state == LobbyClient::State::rejected || state == LobbyClient::State::disconnected) {
            std::cerr << "[lobby] " << lobby.Reason() << std::endl;
            return 2;
        }
        if (state == LobbyClient::State::ready && pending == 0 && juce::Time::getMillisecondCounter() >= askAgain)
            pending = lobby.Request(operation, request);
        if (const auto reply = pending != 0 ? lobby.TakeReply(pending) : gameplay::Message{}; reply.isObject()) {
            const auto data = gameplay::Get(reply, "data");
            // A world that is still loading is asked for again until it is ready.
            if (static_cast<bool>(gameplay::Get(reply, "ok")) && operation == "enter" && gameplay::Get(data, "state").toString() != "ready") {
                pending = 0;
                askAgain = juce::Time::getMillisecondCounter() + 2000;
            } else if (!static_cast<bool>(gameplay::Get(reply, "ok")) || !joinWorld) {
                std::cout << juce::JSON::toString(reply, true) << std::endl;
                return static_cast<bool>(gameplay::Get(reply, "ok")) ? 0 : 1;
            } else {
                const auto ticket = gameplay::Get(data, "ticket").toString();
                juce::StringArray next{"--join", settings.address, "--gameplay-port", gameplay::Get(data, "port").toString(),
                                       "--world", gameplay::Get(data, "world").toString(), "--player", settings.player};
                for (const auto* option : {"--project", "--game", "--layers", "--commands", "--client-output"})
                    if (const auto value = GameplayOption(arguments, option); value.isNotEmpty()) next.addArray({option, value});
                if (const auto timeout = GameplayOption(arguments, "--join-timeout"); timeout.isNotEmpty())
                    next.addArray({"--connect-timeout", timeout});
#ifdef _WIN32
                SetEnvironmentVariableA("DJEHUTI_GAMEPLAY_SECRET", ticket.toRawUTF8());
#else
                setenv("DJEHUTI_GAMEPLAY_SECRET", ticket.toRawUTF8(), 1);
#endif
                std::cout << "[lobby] entering " << gameplay::Get(data, "world").toString() << std::endl;
                lobby.Disconnect();
                return RunGameplayClientProbe(juce::ArgumentList("lobby", next));
            }
        }
        juce::Thread::sleep(20);
    }
    std::cerr << "[lobby] The server did not answer in time." << std::endl;
    return 2;
}

int RunMultiplayerCalls(const juce::ArgumentList& arguments)
{
    const auto calls = juce::JSON::parse(ExplicitFile(arguments, "--multiplayer-calls").loadFileAsString());
    const auto book = ExplicitFile(arguments, "--book");
    if (!calls.isArray() || book == juce::File{}) {
        std::cerr << "Specify --multiplayer-calls FILE (a JSON array) and --book FILE." << std::endl;
        return 2;
    }
    gameplay::MultiplayerClient client(book);
    for (const auto& call : *calls.getArray()) {
        const auto name = call["name"].toString();
        std::cout << name << " " << juce::JSON::toString(client.Call(name, call["argument"]), true) << std::endl;
        const auto until = juce::Time::getMillisecondCounter() + static_cast<juce::uint32>(static_cast<int>(call["waitMs"]));
        while (juce::Time::getMillisecondCounter() < until) { client.Pump(); juce::Thread::sleep(10); }
    }
    return 0;
}

int RunGameplayClientProbe(const juce::ArgumentList& arguments)
{
    gameplay::ClientSettings settings;
    juce::String error;
    if (!ReadClientOptions(arguments, settings, error)) {
        std::cerr << error << std::endl;
        return 2;
    }
    if (const auto check = GameplayOption(arguments, "--protocol-check"); check.isNotEmpty())
        return CheckWire(settings, check);
    gameplay::GameplayClient client(std::move(settings));
    client.SetPrediction(!arguments.containsOption("--no-prediction"));
    // Optional client presentation: the fixture's client and shared plugins run against what the server replicates, in a world
    // of their own (the probe has no renderer; decorative objects are counted instead of drawn).
    engine::World presentationWorld;
    gameplay::ClientPresentation presentation(presentationWorld);
    if (const auto cacheDir = juce::SystemStats::getEnvironmentVariable("DJEHUTI_CLIENT_CACHE_DIR", {}); cacheDir.isNotEmpty())
        presentation.SetCacheDirectory(juce::File(cacheDir));
    if (const auto fixture = GameplayOption(arguments, "--client-fixture"); fixture.isNotEmpty()) {
        if (!presentation.Start(AuthoredGameplayFixture(juce::File::getCurrentWorkingDirectory().getChildFile(fixture)), error)) {
            std::cerr << error << std::endl;
            return 2;
        }
    }
    std::int64_t presentedBaseline = 0;
    juce::String presentedScene;
    float peak = 0.0f;
    float cameraX = -1.0f;
    bool cameraSeen = false;
    presentation.SetCameraSink([&](engine::Vec3 position, engine::Vec3, bool active) {
        if (active) { cameraX = position.x; cameraSeen = true; }
    });
    if (!client.Connect(error)) { std::cerr << error << std::endl; return 2; }
    const auto commands = ExplicitFile(arguments, "--commands");
    const auto output = ExplicitFile(arguments, "--client-output");
    InstallGameplaySignalHandlers();
    int lastRequest = 0, lastResync = 0, lastRaw = 0;
    using State = gameplay::GameplayClient::State;
    while (!GameplayStopping()) {
        client.Pump();
        const auto command = ReadCommands(commands);
        if (static_cast<bool>(gameplay::Get(command, "exit"))) break;
        if (client.ConnectionState() == State::active) {
            client.Submit(ReadInput(command));
            const auto next = static_cast<int>(gameplay::Get(command, "request"));
            if (next > lastRequest) {
                const auto name = gameplay::Get(command, "name").toString();
                const auto target = gameplay::Get(command, "target").toString();
                // "args" is a wire argument array. "unchecked" sends it without the client's own validation, so a
                // conformance test can put malformed or oversized lists in front of the server.
                const auto args = gameplay::Get(command, "args");
                const bool sent = !args.isVoid() && static_cast<bool>(gameplay::Get(command, "unchecked"))
                    ? client.RequestUnchecked(name, target, args)
                    : args.isVoid() ? client.Request(name, target)
                    : [&] {
                          const auto decoded = gameplay::DecodeArguments(args, gameplay::ArgumentLimits{});
                          return decoded && client.Request(name, target, *decoded);
                      }();
                if (sent) {
                    if (static_cast<bool>(gameplay::Get(command, "duplicate"))) client.RetryLastRequest();
                    lastRequest = next;
                }
            }
            // "raw": a test sends `message` on `lane` ("state" or "control") `repeat` times (1..400) as a misbehaving client.
            const auto raw = static_cast<int>(gameplay::Get(command, "raw"));
            if (raw > lastRaw) {
                lastRaw = raw;
                const auto lane = gameplay::Get(command, "lane").toString() == "control" ? gameplay::Lane::control : gameplay::Lane::state;
                const auto repeat = std::clamp(static_cast<int>(gameplay::Get(command, "repeat")), 1, 400);
                for (int i = 0; i < repeat; ++i) client.SendUnchecked(lane, gameplay::Get(command, "message"));
            }
            const auto sync = static_cast<int>(gameplay::Get(command, "resync"));
            if (sync > lastResync) { client.Resynchronize(); lastResync = sync; }
        }
        // What a presenting client would show for its own player this frame (predicted and smoothly corrected).
        const auto shown = client.PredictedPoses();
        auto snapshot = client.Inspect();
        if (const auto own = shown.find(client.Entity()); own != shown.end())
            gameplay::Put(snapshot, "shown", juce::Array<juce::var>{own->second.position.x, own->second.position.y, own->second.position.z});
        if (client.ConnectionState() == State::active && presentation.Active()) {
            if (client.Baseline() != presentedBaseline) {
                const bool sceneChanged = presentedBaseline > 0 && client.Scene() != presentedScene;
                presentedBaseline = client.Baseline();
                presentedScene = client.Scene();
                std::vector<gameplay::ClientPresentation::PreservedLocalChunk> preserved;
                if (!sceneChanged) preserved = presentation.PreserveLocalTerrainBeforeRestore();
                if (client.Document().isValid()) scene::EngineSceneSerializer::restoreScene(presentationWorld, client.Document());
                if (!sceneChanged) presentation.RestoreLocalTerrainAfterRestore(preserved, client.Origin());
                else presentation.SetClientFrameOrigin(client.Origin());
                presentation.Baseline(static_cast<std::int64_t>(client.Tick()), sceneChanged);
            }
            engine::Vec3 ownPos{0, 0, 0};
            if (const auto own = shown.find(client.Entity()); own != shown.end()) ownPos = own->second.position;
            presentation.Listener({ownPos.x, ownPos.y + 1.6f, ownPos.z}, {0, 0, -1});
            const engine::Vec3 absPos{static_cast<float>(ownPos.x + client.Origin().x),
                                      static_cast<float>(ownPos.y + client.Origin().y),
                                      static_cast<float>(ownPos.z + client.Origin().z)};
            presentation.Frame(static_cast<std::int64_t>(client.Tick()), client.PublishedApplication(), absPos);
            // No device here: render what a speaker would be given, and report how loud it was.
            juce::AudioBuffer<float> block(2, 480);
            block.clear();
            presentation.Mixer().Render(block, 480, 48000.0);
            peak = (std::max)(peak, presentation.Mixer().LastPeak());
        }
        {
            auto inspected = presentation.Inspect();
            if (auto* object = inspected.getDynamicObject()) { object->setProperty("peak", peak); object->setProperty("cameraX", cameraX); object->setProperty("cameraSeen", cameraSeen); }
            gameplay::Put(snapshot, "presentation", inspected);
        }
        WriteFile(output, snapshot);
        if (client.ConnectionState() == State::rejected || client.ConnectionState() == State::disconnected)
            return client.ConnectionState() == State::rejected ? 3 : 4;
        juce::Thread::sleep(33);
    }
    client.Disconnect();
    return 0;
}

int RunLocalGameplayProbe(gameplay::WorldSession& world, const juce::ArgumentList& arguments, int ticks)
{
    if (!world.AdmitLocal()) return 3;
    const auto commands = ReadCommands(ExplicitFile(arguments, "--commands"));
    const auto target = gameplay::Get(commands, "target").toString();
    if (target.isNotEmpty()) {
        const auto args = gameplay::Get(commands, "args");
        const auto decoded = args.isVoid() ? std::optional<gameplay::Arguments>(gameplay::Arguments{})
                                           : gameplay::DecodeArguments(args, gameplay::ArgumentLimits{});
        if (decoded) world.SubmitLocalRequest(gameplay::Get(commands, "name").toString(), target, *decoded);
    }
    for (int i = 0; i < ticks; ++i) {
        world.SubmitLocal(ReadInput(commands));
        world.Tick();
    }
    const auto state = world.InspectLocal();
    if (!world.Stop()) { std::cerr << world.Error() << std::endl; return 2; }
    WriteFile(ExplicitFile(arguments, "--client-output"), state);
    std::cout << "[local] completed " << ticks << " gameplay ticks" << std::endl;
    return 0;
}
