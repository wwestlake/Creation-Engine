#include "RuntimeWorldRunner.h"

#include "Frust/EngineFrustHost.h"
#include "Frust/PodCatalog.h"
#include "Input/InputBindingDocumentStore.h"
#include "Physics/PhysicsWorld.h"
#include "Scene/Components.h"
#include "Scene/ObjectDefinitions.h"
#include "Terrain/TerrainAsset.h"
#include "engine/foundation_gameplay.h"
#include "engine/simulation.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace ce::runtime
{

RuntimeGameSource FromProject(creation::assets::ProjectSession session,project::GameDocumentInfo game,const juce::String& layersOption)
{
    const auto base=assets::ProjectResources(std::move(session));
    // Composed before `game` is moved into the source (argument evaluation order is unspecified).
    const auto stack=content::ProjectStack(base,game,layersOption);
    return FromStack(stack,std::move(game));
}

RuntimeGameSource FromStack(const content::Stack& stack,project::GameDocumentInfo game)
{
    auto source=FromResources(stack.resources,std::move(game));
    source.contentError=stack.Error();
    source.contentSummary=stack.Summary();
    source.contentIdentity=stack.content;
    source.contentLayerIdentities=stack.identities;
    source.contentLayers=stack.Report();
    return source;
}

RuntimeGameSource FromResources(assets::GameResources resources,project::GameDocumentInfo game)
{
    const auto contentRoot=game.codeRoot()+"content/";
    RuntimeGameSource source{
        game,
        [resources,game](const auto& scene,auto& state,auto& error) {
            juce::MemoryBlock bytes;
            if (!resources || !resources.read(game.scenePath(scene.id),bytes)) {
                error="Could not read scene "+scene.name+".";
                return false;
            }
            return project::EngineGameDocumentStore::decodeScene(bytes,scene,state,error);
        },
        [resources](auto& catalog,auto& error) { return catalog.LoadAll(resources,error); },
        [resources](auto& definitions,auto& error) { return definitions.LoadAll(resources,error); },
        [resources](const std::string& name) {
            if (!resources.catalog) return false;
            for (const auto& asset : resources.catalog->assets)
                if (asset.displayName==juce::String(name)) return true;
            return false;
        },
        [resources,codeRoot=game.codeRoot()](const std::string& name,std::string& source) {
            juce::MemoryBlock data;
            if (!resources || !resources.read(codeRoot+juce::String(name),data)) return false;
            source=data.toString().toStdString();
            return true;
        },
        resources ? input::InputBindingDocumentStore::listComboNames(resources,game) : std::vector<std::string>{},
        [resources]{ return material::LoadMaterialLibrary(resources); },
        [resources](const std::string& name,std::vector<std::uint8_t>& raw,std::string& error) { return terrain::ReadTerrainAsset(resources,name,raw,error); },
        [resources,codeRoot=game.codeRoot()](plugins::Catalog& catalog,juce::String& error) {
            if (!resources || !resources.entries) return true;
            std::vector<std::string> entries;
            for (const auto& path : resources.entries()) entries.push_back(path.toStdString());
            std::string message;
            const auto read=[&resources](const std::string& path,std::string& text) {
                juce::MemoryBlock data;
                if (!resources.read(juce::String(path),data)) return false;
                text=data.toString().toStdString();
                return true;
            };
            if (catalog.Discover(entries,codeRoot.toStdString(),read,message)) return true;
            error="Plugins: "+juce::String(message);
            return false;
        },
        [resources,codeRoot=game.codeRoot()](const std::string& name,std::vector<std::uint8_t>& raw) {
            juce::MemoryBlock data;
            if (!resources || name.empty()) return false;
            if (assets::IsAudioAssetReference(name)) {
                // A registered audio asset by stable identity (asset:<id or version id>), wherever its publisher stored it.
                if (!assets::ReadAudioAsset(resources,name,data)) return false;
            } else if (name.find("..")!=std::string::npos || !resources.read(codeRoot+"audio/"+juce::String(name),data)) return false;
            raw.assign(static_cast<const std::uint8_t*>(data.getData()),static_cast<const std::uint8_t*>(data.getData())+data.getSize());
            return true;
        },
        [resources,codeRoot=game.codeRoot()](const std::string& name,std::string& text) {
            juce::MemoryBlock data;
            if (!resources || name.empty() || name.find("..")!=std::string::npos || !resources.read(codeRoot+"cinematics/"+juce::String(name)+".sequence.json",data)) return false;
            text=data.toString().toStdString();
            return true;
        }
    };
    source.readContent=[resources,contentRoot](const std::string& name,std::string& text) {
        juce::MemoryBlock data;
        if (!resources || name.empty() || name.find("..")!=std::string::npos || !resources.read(contentRoot+juce::String(name),data)) return false;
        text=data.toString().toStdString();
        return true;
    };
    source.listContent=[resources,contentRoot](const std::string& folder) {
        std::vector<std::string> names;
        if (!resources || !resources.entries || folder.find("..")!=std::string::npos) return names;
        const auto prefix=contentRoot+juce::String(folder);
        for (const auto& path : resources.entries())
            if (path.startsWith(prefix)) names.push_back(path.substring(contentRoot.length()).toStdString());
        std::sort(names.begin(),names.end());
        names.erase(std::unique(names.begin(),names.end()),names.end());
        return names;
    };
    return source;
}

RuntimeWorldRunner::RuntimeWorldRunner(engine::World& world, physics::PhysicsWorld& physics,
                                       frust::EngineFrustHost& frust, float stepSeconds)
    : world_(world), physics_(physics), frust_(frust),
      stepSeconds_(std::isfinite(stepSeconds) && stepSeconds >= 0.0f ? stepSeconds : defaultStepSeconds)
{
    frust_.setProfiler(&profiler_);
    frust_.setPhysicsWorld(&physics_);
    // Attachments and joints name entities by instance id so they persist and stream; the physics layer knows no scene types.
    physics_.SetEntityIdentity({
        [](entt::registry& registry, entt::entity entity) {
            const auto* id = registry.try_get<scene::InstanceId>(entity);
            return id ? id->value.toStdString() : std::string{};
        },
        [](entt::registry& registry, std::unordered_map<std::string, entt::entity>& index) {
            const auto view = registry.view<const scene::InstanceId>();
            for (const auto entity : view) index.emplace(view.get<const scene::InstanceId>(entity).value.toStdString(), entity);
        }});
    frust_.setActiveGameIdProvider([this] { return source_.game.id.toStdString(); });
    frust_.setActiveSceneIdProvider([this] { return scene_.id.toStdString(); });
    frust_.setSceneTransitionRequestHandler([this](const std::string& reference) { pendingScene_ = reference; });
    frust_.setAssetExistsProvider([this](const std::string& name) {
        return source_.assetExists && source_.assetExists(name);
    });
    frust_.setContentTextProvider([this](const std::string& name, std::string& text) {
        return source_.readContent && source_.readContent(name, text);
    });
    // The game string table, read once on first use from content (localization/strings.json). A missing table or key answers false.
    frust_.setTextLookupProvider([this](const std::string& key, const std::string& language, std::string& text) {
        if (!stringTableLoaded_) {
            stringTableLoaded_ = true;
            std::string raw;
            juce::String error;
            if (source_.readContent && source_.readContent(localization::StringTable::entryPath, raw)) {
                if (!stringTable_.Parse(juce::String::fromUTF8(raw.c_str()), error)) stringTable_ = {};
            }
        }
        if (stringTable_.strings.find(juce::String(key)) == stringTable_.strings.end()) return false;
        text = stringTable_.Text(juce::String(key), language.empty() ? stringTable_.defaultLanguage : juce::String(language)).toStdString();
        return true;
    });
}

RuntimeWorldRunner::~RuntimeWorldRunner()
{
    Stop();
    frust_.setActiveGameIdProvider({});
    frust_.setActiveSceneIdProvider({});
    frust_.setSceneTransitionRequestHandler({});
    frust_.setAssetExistsProvider({});
    frust_.setContentTextProvider({});
    frust_.setTextLookupProvider({});
}

bool RuntimeWorldRunner::Start(RuntimeGameSource source, project::SceneDocumentInfo scene, juce::ValueTree state,
                               const std::function<bool(juce::String&)>& prepareHost, engine::Tick initialTick)
{
    if (playing_)
        return false;

    error_.clear();
    source_ = std::move(source);
    scene_ = std::move(scene);
    pendingScene_.clear();
    world_.RestoreTick(initialTick);

    std::string nativeError;
    if ((!frust_.isLoaded() && !frust_.loadBundled(nativeError))
        || !frust_.RefreshComboEventNodes(source_.comboNames, nativeError))
        error_ = juce::String(nativeError);
    if (error_.isEmpty() && source_.contentError.isNotEmpty())
        error_ = source_.contentError;
    if (source_.contentSummary.isNotEmpty())
        juce::Logger::writeToLog(source_.contentSummary);

    if (error_.isEmpty() && !state.isValid()) {
        if (source_.readScene) {
            if (!source_.readScene(scene_, state, error_) && error_.isEmpty())
                error_ = "Could not read scene " + scene_.name;
        } else {
            state = juce::ValueTree("CreationEngineScene");
        }
    }

    bool restored = false;
    if (error_.isEmpty()) {
        restored = project::EngineGameDocumentStore::restoreSceneState(world_, scene_, state);
        if (!restored)
            error_ = "Could not restore scene " + scene_.name;
        else
            physics_.ResetTimeline();
    }

    // Startup cost by step, so a slow world start can be traced to what costs it.
    auto mark = juce::Time::getMillisecondCounterHiRes();
    const auto lap = [&mark](const char* step) {
        const auto now = juce::Time::getMillisecondCounterHiRes();
        juce::Logger::writeToLog("[startup] " + juce::String(step) + " " + juce::String((now - mark) / 1000.0, 2) + " s");
        mark = now;
    };
    lap("scene restored");
    const auto load = [&] {
        LoadMaterials(); lap("materials loaded");
        if (!LoadBehaviors()) return false;
        lap("behaviors loaded");
        if (!LoadPlugins()) return false;
        lap("plugins loaded");
        const bool prepared = !prepareHost || prepareHost(error_);
        lap("host prepared");
        return prepared;
    };
    if (error_.isEmpty() && load()) {
        frust_.beginPlay(static_cast<std::int64_t>(initialTick));
        playing_ = true;
        return true;
    }

    if (error_.isEmpty())
        error_ = "Could not start the runtime.";
    frust_.unloadObjectBehaviors();
    if (restored) {
        {
            std::lock_guard lock(world_.RegistryMutex());
            world_.Registry().clear();
        }
        physics_.ResetTimeline();
    }
    source_ = {};
    scene_ = {};
    pendingScene_.clear();
    return false;
}

void RuntimeWorldRunner::Stop()
{
    if (playing_) {
        frust_.releaseLevel(static_cast<std::int64_t>(world_.CurrentTick()));
        frust_.unloadObjectBehaviors();
        {
            std::lock_guard lock(world_.RegistryMutex());
            world_.Registry().clear();
        }
        physics_.ResetTimeline();
        world_.ResetTick();
    }
    playing_ = false;
    pendingScene_.clear();
    scene_ = {};
    source_ = {};
}

void RuntimeWorldRunner::LoadMaterials()
{
    materials_ = source_.loadMaterials ? source_.loadMaterials() : material::MaterialLibrary{};
    for (const auto& problem : materials_.problems) juce::Logger::writeToLog("Djehuti Engine materials: " + juce::String(problem));
    for (const auto& loaded : materials_.materials)
        for (const auto& problem : loaded.problems)
            juce::Logger::writeToLog("Djehuti Engine materials: material \"" + loaded.name + "\": " + juce::String(problem));
}

bool RuntimeWorldRunner::LoadBehaviors()
{
    const auto ids = frust_.behaviorIds();
    if (ids.empty() && (!preloadAllBehaviors_ || !source_.readPods))
        return true;

    frust::PodCatalog catalog;
    if (!source_.readPods) {
        error_ = "The scene has attached behaviors but no behavior catalog.";
        return false;
    }
    if (!source_.readPods(catalog, error_))
        return false;

    for (const auto& id : ids) {
        if (frust_.isObjectBehaviorLoaded(id))
            continue;
        auto* entry = catalog.FindEntry(juce::String(id));
        if (entry == nullptr || entry->kind != frust::PodKind::Behavior) {
            error_ = "Attached Behavior Pod was not found: " + juce::String(id);
            return false;
        }
        std::string source, error;
        if (!frust::CompilePodSource(id, *entry, entry->graph, frust_.nodeLibraries(), source, error)
            || !frust_.loadObjectBehaviorSource(id, source, source_.readModule, error)) {
            error_ = "Behavior " + juce::String(id) + ": " + juce::String(error);
            return false;
        }
        NoteGraphNodes(id, *entry);
    }
    if (preloadAllBehaviors_) {
        for (const auto& name : catalog.Names(frust::PodKind::Behavior)) {
            const auto id = name.toStdString();
            if (frust_.isObjectBehaviorLoaded(id)) continue;
            auto* entry = catalog.FindEntry(name);
            std::string source, error;
            if (entry == nullptr || !frust::CompilePodSource(id, *entry, entry->graph, frust_.nodeLibraries(), source, error)
                || !frust_.loadObjectBehaviorSource(id, source, source_.readModule, error))
                juce::Logger::writeToLog("Behavior " + name + " was not preloaded: " + juce::String(error));
            else
                NoteGraphNodes(id, *entry);
        }
    }
    return true;
}

// The game's server and shared plugins, dependencies first. A plugin that fails to compile stops the world from starting: it was
// declared part of the game.
bool RuntimeWorldRunner::LoadPlugins()
{
    if (!source_.readPlugins) return true;
    plugins::Catalog catalog;
    if (!source_.readPlugins(catalog, error_)) return false;
    for (const auto* plugin : catalog.LoadOrder(true)) {
        std::string error;
        const auto readSibling = [this](const std::string& name, std::string& text) {
            return source_.readModule && source_.readModule("plugins/" + name, text);
        };
        if (!frust_.loadGamePlugin(plugin->name, plugin->source, readSibling, error)) {
            error_ = "Plugin " + juce::String(plugin->name) + ": " + juce::String(error);
            return false;
        }
    }
    return true;
}

juce::var RuntimeWorldRunner::PatchReport::Describe() const
{
    auto* object = new juce::DynamicObject();
    object->setProperty("running", running);
    object->setProperty("patched", patched);
    object->setProperty("unchanged", unchanged);
    object->setProperty("failed", failed);
    object->setProperty("added", added);
    object->setProperty("removed", removed);
    object->setProperty("milliseconds", milliseconds);
    object->setProperty("tick", static_cast<juce::int64>(tick));
    juce::Array<juce::var> list;
    for (const auto& module : modules) list.add(module);
    object->setProperty("modules", list);
    return juce::var(object);
}

RuntimeWorldRunner::PatchReport RuntimeWorldRunner::Patch()
{
    using Outcome = frust::EngineFrustHost::PatchOutcome;
    PatchReport report;
    report.running = playing_;
    report.tick = world_.CurrentTick();
    if (!playing_) return report;
    const auto started = juce::Time::getMillisecondCounterHiRes();
    const auto tick = static_cast<std::int64_t>(world_.CurrentTick());
    // At most this many module lines are kept in a report; the counts stay exact.
    constexpr int maximumLines = 64;
    const auto note = [&report](const juce::String& line) { if (report.modules.size() < maximumLines) report.modules.add(line.substring(0, 400)); };
    const auto count = [&](Outcome outcome, const juce::String& what, const std::string& error) {
        switch (outcome) {
            case Outcome::patched: ++report.patched; note(what + ": patched"); break;
            case Outcome::unchanged: ++report.unchanged; break;
            case Outcome::failed: ++report.failed; note(what + ": failed: " + juce::String(error)); break;
            case Outcome::notLoaded: break;
        }
    };

    if (source_.readPods) {
        frust::PodCatalog catalog;
        juce::String error;
        if (!source_.readPods(catalog, error)) {
            ++report.failed;
            note("behaviors: " + error);
        } else {
            for (const auto& name : catalog.Names(frust::PodKind::Behavior)) {
                const auto id = name.toStdString();
                if (!frust_.isObjectBehaviorLoaded(id)) continue;
                auto* entry = catalog.FindEntry(name);
                std::string source, message;
                if (entry == nullptr || !frust::CompilePodSource(id, *entry, entry->graph, frust_.nodeLibraries(), source, message)) {
                    count(Outcome::failed, "behavior " + name, message);
                    continue;
                }
                const auto outcome = frust_.patchObjectBehaviorSource(id, source, source_.readModule, tick, message);
                if (outcome == frust::EngineFrustHost::PatchOutcome::patched) NoteGraphNodes(id, *entry);
                count(outcome, "behavior " + name, message);
            }
        }
    }

    if (source_.readPlugins) {
        plugins::Catalog catalog;
        juce::String error;
        if (!source_.readPlugins(catalog, error)) {
            ++report.failed;
            note("plugins: " + error);
        } else {
            const auto readSibling = [this](const std::string& name, std::string& text) {
                return source_.readModule && source_.readModule("plugins/" + name, text);
            };
            std::vector<std::string> declared;
            for (const auto* plugin : catalog.LoadOrder(true)) {
                declared.push_back(plugin->name);
                std::string message;
                const auto& loaded = frust_.gamePlugins();
                if (std::find(loaded.begin(), loaded.end(), plugin->name) != loaded.end()) {
                    count(frust_.patchGamePlugin(plugin->name, plugin->source, readSibling, tick, message), "plugin " + juce::String(plugin->name), message);
                } else if (frust_.loadGamePlugin(plugin->name, plugin->source, readSibling, message)) {
                    ++report.added;
                    note("plugin " + juce::String(plugin->name) + ": added");
                } else {
                    count(Outcome::failed, "plugin " + juce::String(plugin->name), message);
                }
            }
            const auto loaded = frust_.gamePlugins();
            for (const auto& name : loaded) {
                if (std::find(declared.begin(), declared.end(), name) != declared.end()) continue;
                frust_.unloadGamePlugin(name);
                ++report.removed;
                note("plugin " + juce::String(name) + ": removed");
            }
        }
    }
    report.milliseconds = juce::Time::getMillisecondCounterHiRes() - started;
    lastPatch_ = report;
    ++patchRuns_;
    if (report.patched + report.failed + report.added + report.removed > 0)
        juce::Logger::writeToLog("Djehuti Engine live patch: " + juce::String(report.patched) + " patched, " + juce::String(report.failed)
                                 + " failed, " + juce::String(report.added) + " added, " + juce::String(report.removed) + " removed in "
                                 + juce::String(report.milliseconds, 1) + " ms");
    return report;
}

bool RuntimeWorldRunner::PrepareAddedEntities()
{
    if (!LoadBehaviors()) return false;
    frust_.prepareLevel(static_cast<std::int64_t>(world_.CurrentTick()));
    return true;
}

void RuntimeWorldRunner::ApplyTransition(const Hooks& hooks)
{
    if (pendingScene_.isEmpty())
        return;
    const auto requested = std::exchange(pendingScene_, {});
    const auto& scenes = source_.game.scenes;
    auto target = std::find_if(scenes.begin(), scenes.end(), [&](const auto& scene) { return scene.id == requested; });
    if (target == scenes.end())
        target = std::find_if(scenes.begin(), scenes.end(), [&](const auto& scene) { return scene.name.equalsIgnoreCase(requested); });
    if (target == scenes.end() || !source_.readScene) {
        error_ = "Scene transition target was not found: " + requested;
        return;
    }

    juce::ValueTree state;
    error_.clear();
    if (!source_.readScene(*target, state, error_) || !state.hasType("CreationEngineScene")) {
        if (error_.isEmpty()) error_ = "Invalid scene data: " + target->name;
        return;
    }

    if (hooks.canChangeScene && !hooks.canChangeScene()) {
        error_ = "The authority could not checkpoint before changing scenes.";
        return;
    }
    if (hooks.prepareScene && !hooks.prepareScene(*target, state, error_)) return;
    if (hooks.beforeSceneChange)
        hooks.beforeSceneChange();
    const auto tick = static_cast<std::int64_t>(world_.CurrentTick());
    frust_.releaseLevel(tick);
    pendingScene_.clear(); // The outgoing scene can no longer request another transition.
    project::EngineGameDocumentStore::restoreSceneState(world_, *target, state);
    scene_ = *target;
    physics_.ResetTimeline();
    LoadBehaviors();
    frust_.beginPlay(tick);
    if (hooks.afterSceneChange)
        hooks.afterSceneChange();
}

void RuntimeWorldRunner::Tick(const Hooks& hooks)
{
    if (!playing_)
        return;

    // Each stretch of the tick is a profiler section; scripts inside the FRust phases are also charged per module
    // ("FRust pod X", "FRust plugin Y", EngineFrustHost), so those phases include them.
    diagnostics::Profiler::Laps laps(profiler_);
    engine::Simulation::Step(world_, stepSeconds_);
    laps.Lap("simulation step", "simulation");
    engine::FoundationGameplay::Step(world_, {}, stepSeconds_);
    laps.Lap("foundation gameplay", "simulation");
    frust_.prePhysicsTick(static_cast<std::int64_t>(world_.CurrentTick()));
    laps.Lap("scripts before physics", "scripts");

    const float physicsAlpha = physics_.Advance(world_, stepSeconds_);
    laps.Lap("physics", "physics");
    {
        std::lock_guard lock(world_.RegistryMutex());
        physics_.InterpolateTransforms(world_, physicsAlpha);
    }
    laps.Lap("physics interpolation", "physics");
    if (hooks.afterPhysics)
        hooks.afterPhysics(stepSeconds_);
    laps.Lap("host after physics", "host");

    frust_.postPhysicsTick(static_cast<std::int64_t>(world_.CurrentTick()));
    laps.Lap("scripts after physics", "scripts");
    ApplyTransition(hooks);
    laps.Lap("scene transition", "simulation");
    profiler_.EndUnit(laps.Elapsed());
}

void RuntimeWorldRunner::NoteGraphNodes(const std::string& id, const frust::PodEntry& entry)
{
    std::map<std::string, std::vector<std::pair<std::int64_t, std::string>>> nodes;
    if (entry.authoringMode == frust::PodAuthoringMode::Graph) {
        for (const auto& [nodeId, node] : entry.graph.Nodes()) {
            if (node == nullptr) continue;
            const auto* type = frust_.nodeLibraries().FindNodeType(node->TypeName());
            if (type == nullptr || !type->isHostExtern || type->frustEntryPoint.empty()) continue;
            nodes[type->frustEntryPoint].emplace_back(static_cast<std::int64_t>(nodeId),
                                                      type->displayName.empty() ? node->TypeName() : type->displayName);
        }
    }
    frust_.setModuleNodes(id, std::move(nodes));
}

juce::var RuntimeWorldRunner::DescribeNavigation() const { return frust_.navigation().Describe(); }

juce::var RuntimeWorldRunner::DescribeTrace(int limit, const std::string& function, std::int64_t entity) const
{
    juce::Array<juce::var> rows;
    for (const auto& effect : frust_.recentEffects(static_cast<std::size_t>(juce::jlimit(1, 512, limit)), function, entity)) {
        auto* row = new juce::DynamicObject();
        row->setProperty("sequence", static_cast<juce::int64>(effect.sequence));
        row->setProperty("tick", static_cast<juce::int64>(effect.tick));
        row->setProperty("module", juce::String(effect.module));
        row->setProperty("hook", juce::String(effect.hook));
        row->setProperty("entity", static_cast<juce::int64>(effect.entity));
        if (effect.entity >= 0) {
            std::lock_guard lock(world_.RegistryMutex());
            const auto e = static_cast<entt::entity>(effect.entity);
            if (world_.Registry().valid(e))
                if (const auto* name = world_.Registry().try_get<const scene::Name>(e)) row->setProperty("entityName", name->value);
        }
        row->setProperty("function", juce::String(effect.function));
        row->setProperty("arguments", juce::String(effect.detail));
        juce::Array<juce::var> nodes;
        for (const auto& [nodeId, title] : effect.nodes)
            nodes.add(juce::var(new juce::DynamicObject()));
        for (int i = 0; i < nodes.size(); ++i) {
            nodes.getReference(i).getDynamicObject()->setProperty("node", static_cast<juce::int64>(effect.nodes[static_cast<std::size_t>(i)].first));
            nodes.getReference(i).getDynamicObject()->setProperty("title", juce::String(effect.nodes[static_cast<std::size_t>(i)].second));
        }
        if (!nodes.isEmpty()) {
            row->setProperty("nodes", nodes);
            row->setProperty("exact", nodes.size() == 1);
        }
        rows.add(juce::var(row));
    }
    auto* result = new juce::DynamicObject();
    result->setProperty("recorded", static_cast<juce::int64>(frust_.effectCount()));
    result->setProperty("effects", rows);
    return juce::var(result);
}

} // namespace ce::runtime
