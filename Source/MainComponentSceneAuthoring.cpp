#include "Scene/GameplayReferenceGrid.h"
#include "Diagnostics/RenderDiagnostics.h"
// The Developer API's scene commands (DeveloperApi/SceneCommands.h), executed on the message thread through the editor's own
// authoring code: the same cores its menus, drops, panels and Save use, and the shared entity layer (Scene/SceneAuthoring.h).
#include "Assets/AssetReport.h"
#include "Assets/GameResources.h"
#include "Assets/ProjectContentAssetStore.h"
#include "Content/ContentLayers.h"
#include "Deployment/ExportProfile.h"
#include "GameUi/GameUiSession.h"
#include "MainComponent.h"
#include "Material/MaterialAssets.h"
#include "Scene/EngineSceneSerializer.h"
#include "Scene/ParticleControl.h"

#include "Scene/SceneAuthoring.h"

#include <algorithm>
#include <set>

namespace
{
using ce::developer::SceneAction;

[[noreturn]] void Fail(const char* code, const juce::String& message, int status = 400)
{
    throw ce::developer::Failure{ code, message.toStdString(), status, {} };
}

bool Has(const juce::var& object, const char* name)
{
    const auto* dynamic = object.getDynamicObject();
    return dynamic != nullptr && dynamic->hasProperty(juce::Identifier(name));
}

ce::engine::Vec3 Vec(const juce::var& array)
{
    const auto* items = array.getArray();
    ce::engine::Vec3 v;
    v.x = static_cast<float>(static_cast<double>((*items)[0]));
    v.y = static_cast<float>(static_cast<double>((*items)[1]));
    v.z = static_cast<float>(static_cast<double>((*items)[2]));
    return v;
}

juce::var Triple(float x, float y, float z) { return juce::Array<juce::var>{ x, y, z }; }
juce::var Triple(const juce::Vector3D<float>& v) { return Triple(v.x, v.y, v.z); }

juce::Vector3D<float> Vec3D(const juce::var& array, juce::Vector3D<float> fallback)
{
    if (!array.isArray() || array.getArray()->size() != 3) return fallback;
    const auto v = Vec(array);
    return { v.x, v.y, v.z };
}

// position / rotationDegrees / scale as a Transform component patch (merged with whatever "components" already says).
juce::var WithTransform(const juce::var& arguments, juce::var patch)
{
    if (!Has(arguments, "position") && !Has(arguments, "rotationDegrees") && !Has(arguments, "scale")) return patch;
    if (!patch.isObject()) patch = ce::developer::Object();
    auto components = ce::developer::Get(patch, "components");
    if (!components.isObject()) { components = ce::developer::Object(); ce::developer::Put(patch, "components", components); }
    auto transform = ce::developer::Get(components, "Transform");
    if (!transform.isObject()) { transform = ce::developer::Object(); ce::developer::Put(components, "Transform", transform); }
    const auto put = [&](const char* name, const char* x, const char* y, const char* z, double scale) {
        if (!Has(arguments, name)) return;
        const auto v = Vec(ce::developer::Get(arguments, name));
        ce::developer::Put(transform, x, v.x * scale);
        ce::developer::Put(transform, y, v.y * scale);
        ce::developer::Put(transform, z, v.z * scale);
    };
    put("position", "posX", "posY", "posZ", 1.0);
    put("rotationDegrees", "rotX", "rotY", "rotZ", juce::MathConstants<double>::pi / 180.0);
    put("scale", "scaleX", "scaleY", "scaleZ", 1.0);
    return patch;
}

// Standard base64 (RFC 4648), as every Developer API client sends it. (juce::MemoryBlock::fromBase64Encoding reads only JUCE's
// own "<size>.<data>" form, which no client writes.)
bool DecodeBase64(const juce::String& text, juce::MemoryBlock& bytes)
{
    juce::MemoryOutputStream out(bytes, false);
    return juce::Base64::convertFromBase64(out, text);
}

bool ReadOnly(SceneAction action)
{
    switch (action) {
        case SceneAction::list: case SceneAction::assets: case SceneAction::entities: case SceneAction::entityGet:
        case SceneAction::components: case SceneAction::materials: case SceneAction::presentationGet:
        case SceneAction::capture: case SceneAction::textures: case SceneAction::textureSet: return true;   // presentation, not the scene
        case SceneAction::assetReport: case SceneAction::texturesCompress: case SceneAction::shadersPrepare: case SceneAction::imageRegister:
        case SceneAction::materialSave: return true;   // project assets, not the scene
        case SceneAction::contentLayers: case SceneAction::contentLayersSet: case SceneAction::contentLayerWrite:
        case SceneAction::contentLayerRemove: return true;   // project content layers, not the scene
        case SceneAction::history: case SceneAction::graphInspect: case SceneAction::graphReplace: case SceneAction::graphUndo:
        case SceneAction::graphRedo: case SceneAction::podOpen: case SceneAction::podSource: case SceneAction::podSave:
            return true;   // editor histories, graph panels and Pods, not the scene
        case SceneAction::viewGet: case SceneAction::viewSet: case SceneAction::viewFocus: case SceneAction::snapSet:
        case SceneAction::profile:
            return true;   // the editor's view and snapping, not the scene (editor.pointer edits it, as the mouse does)
        case SceneAction::uiDocument: case SceneAction::uiDocumentSet: case SceneAction::localization:
        case SceneAction::localizationSet:
            return true;   // the editor's view and snapping, not the scene (editor.pointer edits it, as the mouse does)
        case SceneAction::objectMaterials: case SceneAction::objectMaterialsSet:
            return true;   // the editor's view and snapping, not the scene (editor.pointer edits it, as the mouse does)
        default: return false;
    }
}

} // namespace

ce::developer::Value MainComponent::ExecuteSceneCommand(ce::developer::SceneAction action, const ce::developer::Value& arguments)
{
    ce::diagnostics::RenderDiagnostics::ScopedBlock diagBlock("developer scene command (message thread)", 5.0);
    diagBlock.Detail("SceneAction " + juce::String(static_cast<int>(action)));
    using namespace ce::developer;
    namespace authoring = ce::scene::authoring;

    if (!ReadOnly(action) && RuntimePhase() != Phase::stopped)
        Fail("conflict", "Stop the runtime before authoring the scene: edits made while it runs are discarded when it stops.", 409);
    if (!projectSession_.isValid()) Fail("unavailable", "No project is open.", 409);
    const bool needsScene = action != SceneAction::list && action != SceneAction::open && action != SceneAction::create &&
                            action != SceneAction::assets && action != SceneAction::components && action != SceneAction::materials &&
                            action != SceneAction::materialAssign && action != SceneAction::presentationGet &&
                            action != SceneAction::presentationSet && action != SceneAction::assetReport &&
                            action != SceneAction::texturesCompress && action != SceneAction::shadersPrepare && action != SceneAction::imageRegister && action != SceneAction::materialSave &&
                            action != SceneAction::contentLayers && action != SceneAction::contentLayersSet &&
                            action != SceneAction::contentLayerWrite && action != SceneAction::contentLayerRemove &&
                            action != SceneAction::history && action != SceneAction::graphInspect &&
                            action != SceneAction::graphReplace && action != SceneAction::graphUndo && action != SceneAction::graphRedo &&
                            action != SceneAction::podOpen && action != SceneAction::podSource && action != SceneAction::podSave &&
                            action != SceneAction::viewGet && action != SceneAction::viewSet && action != SceneAction::snapSet &&
                            action != SceneAction::profile && action != SceneAction::uiDocument &&
                            action != SceneAction::uiDocumentSet && action != SceneAction::localization &&
                            action != SceneAction::localizationSet && action != SceneAction::objectMaterials &&
                            action != SceneAction::objectMaterialsSet;
    if (needsScene && activeScene_.id.isEmpty()) Fail("unavailable", "No scene is open. scene.open or scene.create opens one.", 409);

    // A command that changed the scene is one undo step, recorded when it returns (a command that failed records what it
    // changed, if anything, at the next checkpoint). Opening or creating a scene starts a new history instead.
    struct CheckpointWhenDone {
        MainComponent& owner;
        bool active;
        ~CheckpointWhenDone() { if (active && std::uncaught_exceptions() == 0) owner.CheckpointScene("Developer API edit"); }
    } checkpointWhenDone{ *this, !ReadOnly(action) && action != SceneAction::undo && action != SceneAction::redo &&
                                     action != SceneAction::open && action != SceneAction::create && action != SceneAction::save &&
                                     action != SceneAction::remove && action != SceneAction::select &&
                                     // a pointer drag is one step, recorded at its release, as with the mouse
                                     !(action == SceneAction::pointer && static_cast<bool>(Get(arguments, "down"))) };

    const auto changed = [this] {
        sceneGraphPanel_.Refresh();
        propertiesPanel_.Refresh();
        viewport_.RefreshDesktopGizmo();
        viewport_.MarkFrameSnapshotDirty();
    };
    const auto findEntity = [this](const juce::var& reference) {
        std::lock_guard<std::mutex> lock(world_.RegistryMutex());
        const auto entity = authoring::Find(world_.Registry(), reference.toString());
        if (entity == entt::null) Fail("not_found", "No entity \"" + reference.toString() + "\" in the open scene.", 404);
        return entity;
    };
    const auto describe = [this](entt::entity entity) {
        std::lock_guard<std::mutex> lock(world_.RegistryMutex());
        return authoring::ToJson(world_.Registry(), entity);
    };
    // Applies an entity patch the way a hand edit does (the command's checkpoint makes it one undo step).
    const auto apply = [this](entt::entity entity, const juce::var& patch) {
        if (!patch.isObject()) return;
        juce::String error;
        {
            std::lock_guard<std::mutex> lock(world_.RegistryMutex());
            auto& registry = world_.Registry();
            if (const auto* flags = registry.try_get<ce::scene::SceneFlags>(entity); flags != nullptr && flags->locked) {
                const auto attributes = Get(patch, "attributes");
                const bool unlocking = Has(attributes, "locked") && !static_cast<bool>(Get(attributes, "locked"));
                if (!unlocking) Fail("conflict", "The entity is locked. Unlock it first (attributes.locked = false).", 409);
            }
            if (!authoring::Apply(registry, entity, patch, error)) Fail("invalid_input", error);
        }
        if (Has(Get(patch, "attributes"), "meshAssetId")) viewport_.ResolveProjectAssets(projectSession_, suiteSettings_);
    };
    const auto placementPatch = [&arguments]() {
        auto patch = Object();
        if (Has(arguments, "name")) Put(patch, "attributes", Object({{"name", Get(arguments, "name")}}));
        if (Has(arguments, "parent")) {
            const auto parent = Get(arguments, "parent").toString();
            Put(patch, "parent", parent.isEmpty() ? juce::var() : juce::var(parent));
        }
        return WithTransform(arguments, patch);
    };
    const auto summarize = [this](entt::entity entity) {
        std::lock_guard<std::mutex> lock(world_.RegistryMutex());
        return authoring::Summary(world_.Registry(), entity);
    };
    const auto isFullDetail = [&arguments]() {
        return Get(arguments, "detail").toString() == "full";
    };
    const auto sceneAck = [this] {
        return Object({{"gameId", activeGame_.id}, {"gameName", activeGame_.name},
                       {"sceneId", activeScene_.id}, {"sceneName", activeScene_.name}});
    };
    const auto sceneState = [this](const juce::String& gameFilter = {}) {
        juce::Array<juce::var> games;
        for (const auto& game : games_) {
            if (gameFilter.isNotEmpty() && game.id != gameFilter) continue;
            juce::Array<juce::var> scenes;
            for (const auto& scene : game.scenes) scenes.add(Object({{"id", scene.id}, {"name", scene.name}}));
            games.add(Object({{"id", game.id}, {"name", game.name}, {"entrySceneId", game.entrySceneId}, {"scenes", scenes}}));
        }
        return Object({{"projectId", projectSession_.getProjectId()}, {"projectName", projectSession_.getManifest().projectName},
                       {"gameId", activeGame_.id}, {"gameName", activeGame_.name}, {"sceneId", activeScene_.id},
                       {"sceneName", activeScene_.name}, {"games", games}});
    };

    switch (action) {
    case SceneAction::list:
        return sceneState(Get(arguments, "gameId").toString());

    case SceneAction::open: {
        const auto gameId = Has(arguments, "gameId") ? Get(arguments, "gameId").toString() : activeGame_.id;
        const ce::project::GameDocumentInfo* game = nullptr;
        for (const auto& candidate : games_) if (candidate.id == gameId) game = &candidate;
        if (game == nullptr) Fail("not_found", "No game \"" + gameId + "\" in the project.", 404);
        const ce::project::SceneDocumentInfo* scene = nullptr;
        for (const auto& candidate : game->scenes) if (candidate.id == Get(arguments, "sceneId").toString()) scene = &candidate;
        if (scene == nullptr) Fail("not_found", "No scene \"" + Get(arguments, "sceneId").toString() + "\" in " + game->name + ".", 404);
        const auto chosenGame = *game;
        const auto chosenScene = *scene;
        if (activeScene_.id.isNotEmpty()) {
            juce::String error;
            if (!SaveActiveScene(error)) Fail("conflict", "The open scene could not be saved before switching: " + error, 409);
        }
        juce::String error;
        if (!LoadGameAndScene(chosenGame, chosenScene, error)) Fail("failed", "The scene could not be opened: " + error, 500);
        return isFullDetail() ? sceneState() : sceneAck();
    }

    case SceneAction::create: {
        ce::project::SceneDocumentInfo scene;
        juce::String error;
        if (activeScene_.id.isNotEmpty() && !SaveActiveScene(error))
            Fail("conflict", "The open scene could not be saved before creating another: " + error, 409);
        const auto templateId = Has(arguments, "template") ? Get(arguments, "template").toString() : juce::String("DefaultScene");
        if (!CreateAndOpenScene(Get(arguments, "name").toString(), templateId, scene, error)) Fail("failed", error, 500);
        return isFullDetail() ? sceneState() : sceneAck();
    }

    case SceneAction::remove: {
        const auto gameId = Has(arguments, "gameId") ? Get(arguments, "gameId").toString() : activeGame_.id;
        juce::String error;
        if (!DeleteScene(gameId, Get(arguments, "sceneId").toString(), error)) Fail("failed", error, 409);
        auto state = isFullDetail() ? sceneState() : sceneAck();
        Put(state, "deleted", Get(arguments, "sceneId").toString());
        return state;
    }

    case SceneAction::save: {
        juce::String error;
        if (Has(arguments, "background") && static_cast<bool>(Get(arguments, "background"))) {
            // What Ctrl+S does: capture now, finish on a worker. The next synchronous save, scene switch or close waits for it.
            SaveActiveSceneInBackground(true);
            auto state = sceneAck();
            Put(state, "saved", false);
            Put(state, "queued", true);
            return state;
        }
        if (!SaveActiveScene(error)) Fail("failed", error, 500);
        headerBar_.setStatusText("Saved " + activeGame_.name + " / " + activeScene_.name);
        auto state = isFullDetail() ? sceneState() : sceneAck();
        Put(state, "saved", true);
        Put(state, "projectRevision", projectSession_.getManifest().revision);
        return state;
    }

    case SceneAction::assets: {
        const auto kind = Get(arguments, "kind").toString();
        const auto search = Get(arguments, "search").toString();
        const int limit = Has(arguments, "limit") ? std::clamp(static_cast<int>(Get(arguments, "limit")), 1, 500) : 50;
        const int offset = Has(arguments, "offset") ? std::max(0, static_cast<int>(Get(arguments, "offset"))) : 0;
        juce::Array<juce::var> allRender, allDefinitions;
        if (kind.isEmpty() || kind == "render")
            for (const auto& asset : projectSession_.getManifest().assetCatalog.assets) {
                if (asset.kind != creation::assets::AssetKind::render) continue;
                if (search.isNotEmpty() && !asset.displayName.containsIgnoreCase(search) && !asset.logicalPath.containsIgnoreCase(search)) continue;
                allRender.add(Object({{"asset", asset.id}, {"version", asset.versionId}, {"name", asset.displayName}, {"path", asset.logicalPath}}));
            }
        if (kind.isEmpty() || kind == "objectDefinition")
            for (const auto& id : objectDefinitions_.ids()) {
                if (search.isNotEmpty() && !id.containsIgnoreCase(search)) continue;
                const auto* definition = objectDefinitions_.find(id);
                allDefinitions.add(Object({{"asset", id}, {"name", definition != nullptr ? definition->displayName : id}}));
            }
        juce::Array<juce::var> render, definitions;
        for (int i = offset; i < allRender.size() && render.size() < limit; ++i) render.add(allRender[i]);
        for (int i = offset; i < allDefinitions.size() && definitions.size() < limit; ++i) definitions.add(allDefinitions[i]);
        const bool hasMore = (offset + render.size() < allRender.size()) || (offset + definitions.size() < allDefinitions.size());
        auto out = Object({{"totalRender", allRender.size()}, {"totalObjectDefinitions", allDefinitions.size()},
                           {"offset", offset}, {"limit", limit}, {"hasMore", hasMore},
                           {"render", render}, {"objectDefinitions", definitions}});
        if (hasMore) Put(out, "nextOffset", offset + limit);
        return out;
    }

    case SceneAction::entities: {
        const auto name = Get(arguments, "name").toString();
        const auto componentFilter = Get(arguments, "component").toString();
        const auto builtInFilter = Get(arguments, "builtIn").toString();
        const bool rootOnly = Has(arguments, "rootOnly") && static_cast<bool>(Get(arguments, "rootOnly"));
        const int limit = Has(arguments, "limit") ? std::clamp(static_cast<int>(Get(arguments, "limit")), 1, 500) : 50;
        const int offset = Has(arguments, "offset") ? std::max(0, static_cast<int>(Get(arguments, "offset"))) : 0;
        std::set<juce::String> fields;
        if (const auto* list = Get(arguments, "fields").getArray())
            for (const auto& f : *list) fields.insert(f.toString());

        juce::Array<juce::var> matched;
        {
            std::lock_guard<std::mutex> lock(world_.RegistryMutex());
            auto& registry = world_.Registry();
            std::vector<entt::entity> candidates;
            if (Has(arguments, "under")) {
                const auto root = authoring::Find(registry, Get(arguments, "under").toString());
                if (root == entt::null) Fail("not_found", "No entity \"" + Get(arguments, "under").toString() + "\" in the open scene.", 404);
                candidates = authoring::Subtree(registry, root);
            } else {
                for (const auto entity : registry.storage<entt::entity>()) candidates.push_back(entity);
            }
            for (const auto entity : candidates) {
                if (!authoring::Authorable(registry, entity)) continue;
                if (rootOnly) {
                    const auto* p = registry.try_get<ce::scene::Parent>(entity);
                    if (p != nullptr && p->value != entt::null && authoring::Authorable(registry, p->value)) continue;
                }
                if (name.isNotEmpty()) {
                    const auto* label = registry.try_get<ce::scene::Name>(entity);
                    if (label == nullptr || !label->value.containsIgnoreCase(name)) continue;
                }
                if (componentFilter.isNotEmpty()) {
                    const auto serialized = ce::scene::EngineSceneSerializer::writeEntity(registry, entity);
                    if (!serialized.getChildWithName(juce::Identifier(componentFilter)).isValid()) continue;
                }
                auto row = authoring::Summary(registry, entity);
                if (builtInFilter.isNotEmpty() && !Get(row, "builtIn").toString().equalsIgnoreCase(builtInFilter)) continue;
                if (!fields.empty()) {
                    auto filtered = Object();
                    if (const auto* obj = row.getDynamicObject())
                        for (const auto& prop : obj->getProperties())
                            if (fields.contains(prop.name.toString()))
                                filtered.getDynamicObject()->setProperty(prop.name, prop.value);
                    row = std::move(filtered);
                }
                matched.add(std::move(row));
            }
        }
        const int total = matched.size();
        juce::Array<juce::var> page;
        for (int i = offset; i < total && page.size() < limit; ++i) page.add(matched[i]);
        const bool hasMore = offset + page.size() < total;
        auto out = Object({{"total", total}, {"count", page.size()}, {"offset", offset}, {"limit", limit},
                           {"hasMore", hasMore}, {"entities", page}});
        if (hasMore) Put(out, "nextOffset", offset + page.size());
        return out;
    }

    case SceneAction::entityGet: {
        const auto entity = findEntity(Get(arguments, "entity"));
        const auto full = describe(entity);
        const bool wantSummary = Get(arguments, "detail").toString() == "summary";
        const auto* compList = Get(arguments, "components").getArray();
        const auto* attrList = Get(arguments, "attributes").getArray();
        const auto* propList = Get(arguments, "properties").getArray();
        const bool targeted = (compList != nullptr) || (attrList != nullptr) || (propList != nullptr);
        if (!wantSummary && !targeted) return full;

        auto out = Object({{"entity", Get(full, "entity")}});
        if (Has(full, "parent") && !Get(full, "parent").isVoid()) Put(out, "parent", Get(full, "parent"));
        if (wantSummary && !targeted) {
            if (const auto* attrs = Get(full, "attributes").getDynamicObject()) {
                if (attrs->hasProperty("name")) Put(out, "name", attrs->getProperty("name"));
                juce::Array<juce::var> attrNames;
                for (const auto& p : attrs->getProperties()) attrNames.add(p.name.toString());
                Put(out, "attributeNames", attrNames);
            }
            if (const auto* comps = Get(full, "components").getDynamicObject()) {
                juce::Array<juce::var> compNames;
                for (const auto& p : comps->getProperties()) compNames.add(p.name.toString());
                Put(out, "componentNames", compNames);
                if (const auto tr = comps->getProperty("Transform"); tr.isObject())
                    Put(out, "position", juce::Array<juce::var>{ Get(tr, "posX"), Get(tr, "posY"), Get(tr, "posZ") });
            }
            return out;
        }
        if (attrList != nullptr) {
            auto attrsOut = Object();
            const auto* src = Get(full, "attributes").getDynamicObject();
            for (const auto& nameVar : *attrList) {
                const auto k = juce::Identifier(nameVar.toString());
                if (src != nullptr && src->hasProperty(k)) attrsOut.getDynamicObject()->setProperty(k, src->getProperty(k));
            }
            Put(out, "attributes", attrsOut);
        }
        if (compList != nullptr) {
            auto compsOut = Object();
            const auto* src = Get(full, "components").getDynamicObject();
            for (const auto& nameVar : *compList) {
                const auto k = juce::Identifier(nameVar.toString());
                if (src != nullptr && src->hasProperty(k)) compsOut.getDynamicObject()->setProperty(k, src->getProperty(k));
            }
            Put(out, "components", compsOut);
        }
        if (propList != nullptr) {
            auto propsOut = Object();
            const auto* srcAttrs = Get(full, "attributes").getDynamicObject();
            const auto* srcComps = Get(full, "components").getDynamicObject();
            for (const auto& pathVar : *propList) {
                const auto path = pathVar.toString();
                const auto dot = path.indexOfChar('.');
                if (dot > 0) {
                    const auto head = path.substring(0, dot);
                    const auto tail = path.substring(dot + 1);
                    if (head == "attributes" && srcAttrs != nullptr && srcAttrs->hasProperty(juce::Identifier(tail))) {
                        Put(propsOut, path.toRawUTF8(), srcAttrs->getProperty(juce::Identifier(tail)));
                    } else if (srcComps != nullptr && srcComps->hasProperty(juce::Identifier(head))) {
                        const auto comp = srcComps->getProperty(juce::Identifier(head));
                        if (const auto* co = comp.getDynamicObject(); co != nullptr && co->hasProperty(juce::Identifier(tail)))
                            Put(propsOut, path.toRawUTF8(), co->getProperty(juce::Identifier(tail)));
                    }
                } else if (srcAttrs != nullptr && srcAttrs->hasProperty(juce::Identifier(path))) {
                    Put(propsOut, path.toRawUTF8(), srcAttrs->getProperty(juce::Identifier(path)));
                }
            }
            Put(out, "properties", propsOut);
        }
        return out;
    }

    case SceneAction::entityCreate: {
        const auto kind = Get(arguments, "kind").toString();
        const auto position = Has(arguments, "position") ? Vec(Get(arguments, "position")) : ce::scene::ToVec3(viewport_.SpawnPosition());
        entt::entity entity = entt::null;
        if (kind == "empty" || kind == "folder") {
            entt::entity parent = entt::null;
            if (Has(arguments, "parent") && Get(arguments, "parent").toString().isNotEmpty()) parent = findEntity(Get(arguments, "parent"));
            const auto name = Has(arguments, "name") ? Get(arguments, "name").toString() : juce::String(kind == "folder" ? "Folder" : "Entity");
            entity = authoring::CreateEmpty(world_, name, kind == "folder", position, parent);
            if (kind == "empty" && (Has(arguments, "rotationDegrees") || Has(arguments, "scale"))) apply(entity, WithTransform(arguments, Object()));
        } else {
            static const std::pair<const char*, ce::scene::BuiltInKind> kinds[] = {
                {"spawner", ce::scene::BuiltInKind::spawner}, {"playerStart", ce::scene::BuiltInKind::playerStart},
                {"cameraMarker", ce::scene::BuiltInKind::cameraMarker}, {"triggerVolume", ce::scene::BuiltInKind::triggerVolume},
                {"waypoint", ce::scene::BuiltInKind::waypoint}, {"audioEmitter", ce::scene::BuiltInKind::audioEmitter},
                {"pointLight", ce::scene::BuiltInKind::pointLight}, {"spotLight", ce::scene::BuiltInKind::spotLight},
                {"particleEmitter", ce::scene::BuiltInKind::particleEmitter}, {"decal", ce::scene::BuiltInKind::decal},
                {"impactResponse", ce::scene::BuiltInKind::impactResponse}, {"audioZone", ce::scene::BuiltInKind::audioZone} };
            for (const auto& [token, builtIn] : kinds)
                if (kind == token) entity = CreateBuiltInAt(builtIn, position);
            if (entity == entt::null) Fail("invalid_input", "Unknown entity kind \"" + kind + "\".");
            auto patch = placementPatch();
            if (auto* object = patch.getDynamicObject(); object != nullptr && object->getProperties().size() > 0) apply(entity, patch);
        }
        changed();
        return isFullDetail() ? describe(entity) : summarize(entity);
    }

    case SceneAction::entityInstantiate: {
        const auto asset = Get(arguments, "asset").toString();
        auto kind = creation::assets::AssetKind::unknown;
        juce::String versionId, displayName;
        const auto& catalog = projectSession_.getManifest().assetCatalog;
        const auto* descriptor = Has(arguments, "version") ? catalog.findByVersionId(Get(arguments, "version").toString()) : catalog.findById(asset);
        if (descriptor != nullptr && descriptor->id == asset && descriptor->kind == creation::assets::AssetKind::render) {
            kind = creation::assets::AssetKind::render;
            versionId = descriptor->versionId;
            displayName = descriptor->displayName;
        } else if (objectDefinitions_.find(asset) != nullptr) {
            kind = creation::assets::AssetKind::objectDefinition;
            displayName = asset;
        } else {
            Fail("not_found", "No render asset or object definition \"" + asset + "\" in the project. scene.assets lists them.", 404);
        }
        const auto position = Has(arguments, "position") ? Vec(Get(arguments, "position")) : ce::scene::ToVec3(viewport_.SpawnPosition());
        juce::String message;
        const auto root = PlaceAsset(kind, asset, versionId, displayName, position, message);
        if (root == entt::null) Fail("failed", message, 500);
        auto patch = placementPatch();
        if (auto* object = patch.getDynamicObject(); object != nullptr && object->getProperties().size() > 0) apply(root, patch);
        changed();
        auto result = isFullDetail() ? describe(root) : summarize(root);
        if (message.isNotEmpty()) Put(result, "note", message);
        return result;
    }

    case SceneAction::entityDuplicate: {
        const auto original = findEntity(Get(arguments, "entity"));
        juce::String error;
        const auto copy = authoring::Duplicate(world_, original, error);
        if (copy == entt::null) Fail("failed", error, 500);
        changed();
        return isFullDetail() ? describe(copy) : summarize(copy);
    }

    case SceneAction::entityRemove: {
        const auto entity = findEntity(Get(arguments, "entity"));
        int removed = 0;
        {
            std::lock_guard<std::mutex> lock(world_.RegistryMutex());
            removed = static_cast<int>(authoring::Subtree(world_.Registry(), entity).size());
        }
        const bool wasSelected = interactions_.selected() == entity;
        propertiesPanel_.DeleteEntity(entity);
        if (wasSelected) interactions_.select(entt::null);
        changed();
        return Object({{"removed", removed}});
    }

    case SceneAction::entitySet: {
        const auto entity = findEntity(Get(arguments, "entity"));
        auto patch = Object();
        juce::Array<juce::var> changedFields;
        if (Has(arguments, "attributes")) {
            Put(patch, "attributes", Get(arguments, "attributes"));
            if (const auto* obj = Get(arguments, "attributes").getDynamicObject())
                for (const auto& p : obj->getProperties()) changedFields.add("attributes." + p.name.toString());
        }
        if (Has(arguments, "components")) {
            Put(patch, "components", Get(arguments, "components"));
            if (const auto* obj = Get(arguments, "components").getDynamicObject())
                for (const auto& p : obj->getProperties()) changedFields.add("components." + p.name.toString());
        }
        if (Has(arguments, "parent")) {
            const auto parent = Get(arguments, "parent");
            Put(patch, "parent", parent.isVoid() || parent.toString().isEmpty() ? juce::var() : juce::var(parent.toString()));
            changedFields.add("parent");
        }
        for (const auto* tf : { "position", "rotationDegrees", "scale" })
            if (Has(arguments, tf)) changedFields.add(tf);
        apply(entity, WithTransform(arguments, patch));
        changed();
        if (isFullDetail()) return describe(entity);
        auto ack = Object({{"updated", true}, {"changed", changedFields}});
        {
            std::lock_guard<std::mutex> lock(world_.RegistryMutex());
            Put(ack, "entity", authoring::Reference(world_.Registry(), entity));
            if (const auto* label = world_.Registry().try_get<ce::scene::Name>(entity))
                Put(ack, "name", label->value);
        }
        return ack;
    }

    case SceneAction::components: {
        const auto catalog = authoring::Catalog();
        const auto compName = Get(arguments, "component").toString();
        const auto attrName = Get(arguments, "attribute").toString();
        if (compName.isNotEmpty()) {
            const auto* comps = Get(catalog, "components").getDynamicObject();
            if (comps == nullptr || !comps->hasProperty(juce::Identifier(compName)))
                Fail("not_found", "Unknown component \"" + compName + "\".", 404);
            return Object({{"component", compName}, {"schema", comps->getProperty(juce::Identifier(compName))}});
        }
        if (attrName.isNotEmpty()) {
            const auto* attrs = Get(catalog, "attributes").getDynamicObject();
            if (attrs == nullptr || !attrs->hasProperty(juce::Identifier(attrName)))
                Fail("not_found", "Unknown attribute \"" + attrName + "\".", 404);
            return Object({{"attribute", attrName}, {"schema", attrs->getProperty(juce::Identifier(attrName))}});
        }
        if (isFullDetail()) return catalog;
        juce::Array<juce::var> attrNames, compNames;
        if (const auto* attrs = Get(catalog, "attributes").getDynamicObject())
            for (const auto& p : attrs->getProperties()) attrNames.add(p.name.toString());
        if (const auto* comps = Get(catalog, "components").getDynamicObject())
            for (const auto& p : comps->getProperties()) compNames.add(p.name.toString());
        return Object({{"attributes", attrNames}, {"components", compNames}});
    }

    case SceneAction::materials: {
        juce::Array<juce::var> installed;
        for (const auto& name : viewport_.Catalog().MaterialNames()) installed.add(name);
        return Object({{"installed", installed}, {"library", viewport_.MaterialDiagnostics()}});
    }

    case SceneAction::materialAssign: {
        const auto mesh = Get(arguments, "meshAsset").toString();
        const auto material = Get(arguments, "material").toString();
        if (!viewport_.Catalog().AssignMaterial(mesh, material))
            Fail("not_found", "\"" + mesh + "\" isn't a known mesh asset.", 404);
        viewport_.MarkFrameSnapshotDirty();
        // The editor's assignment lives in its asset catalog for this session; the scene save does not record it.
        return Object({{"assigned", true}, {"meshAsset", mesh}, {"material", material}, {"persisted", false}});
    }

    case SceneAction::materialSave: {
        namespace ns = ce::node_system;
        const auto name = Get(arguments, "name").toString().trim();
        if (!ce::material::IsValidMaterialName(name))
            Fail("invalid_arguments", "name must be 1 to 64 letters, digits, spaces, '-', '_' or '.', not starting or ending with a space or a dot.", 400);
        const auto assetRoot = activeGame_.assetRoot();
        if (assetRoot.isEmpty()) Fail("unavailable", "No game is open: a material is saved into the open game's assets.", 409);
        if (Has(arguments, "graph") == Has(arguments, "nodes")) Fail("invalid_arguments", "Give either graph or nodes (with links).", 400);

        ns::NodeTypeRegistry registry;
        ce::material::RegisterMaterialNodes(registry);
        std::unique_ptr<ns::Graph> graph;
        if (Has(arguments, "graph")) {
            std::string error;
            graph = ns::DeserializeGraph(Get(arguments, "graph").toString().toStdString(), error);
            if (!graph) Fail("invalid_arguments", "graph is not valid .frgraph text: " + juce::String(error), 400);
            graph->SetTarget(ns::GraphTarget::Material);
        } else {
            graph = std::make_unique<ns::Graph>(name.toStdString(), ns::GraphTarget::Material);
            std::map<juce::String, ns::NodeId> keys;
            const auto* nodes = Get(arguments, "nodes").getArray();
            int index = 0;
            for (const auto& entry : *nodes) {
                const auto key = entry.getProperty("id", juce::var()).toString();
                const auto type = entry.getProperty("type", juce::var()).toString();
                if (key.isEmpty() || type.isEmpty()) Fail("invalid_arguments", "Every node needs an id and a type.", 400);
                if (keys.count(key) != 0) Fail("invalid_arguments", "Node id \"" + key + "\" is used twice.", 400);
                std::string error;
                auto* node = ns::AddRegisteredNode(*graph, registry, type.toStdString(), &error);
                if (node == nullptr) Fail("invalid_arguments", "Node \"" + key + "\": " + type + " is not a material node type. " + juce::String(error), 400);
                node->SetEditorPosition(40.0f + 240.0f * static_cast<float>(index % 4), 80.0f + 160.0f * static_cast<float>(index / 4));
                ++index;
                keys[key] = node->Id();
                if (const auto* values = entry.getProperty("values", juce::var()).getDynamicObject())
                    for (const auto& property : values->getProperties()) {
                        const auto pinName = property.name.toString().toStdString();
                        const auto found = std::find_if(node->Inputs().begin(), node->Inputs().end(),
                                                        [&](const ns::Pin& pin) { return pin.name == pinName; });
                        if (found == node->Inputs().end())
                            Fail("invalid_arguments", "Node \"" + key + "\" (" + type + ") has no input " + property.name.toString() + ".", 400);
                        auto* pin = node->FindPin(found->id);
                        const auto& value = property.value;
                        const auto bad = [&] { Fail("invalid_arguments", "Node \"" + key + "\" input " + property.name.toString() + " has the wrong kind of value.", 400); };
                        if (const auto* list = value.getArray()) {
                            if (list->size() != 3) bad();
                            pin->defaultValue = ns::Vec3Default{static_cast<float>(static_cast<double>((*list)[0])), static_cast<float>(static_cast<double>((*list)[1])),
                                                                static_cast<float>(static_cast<double>((*list)[2]))};
                        } else if (value.isString()) {
                            pin->defaultValue = value.toString().toStdString();
                        } else if (value.isBool()) {
                            pin->defaultValue = static_cast<bool>(value);
                        } else if (value.isInt() || value.isInt64() || value.isDouble()) {
                            if (std::holds_alternative<std::int64_t>(pin->defaultValue)) pin->defaultValue = static_cast<std::int64_t>(value);
                            else pin->defaultValue = static_cast<float>(static_cast<double>(value));
                        } else {
                            bad();
                        }
                    }
            }
            if (const auto* links = Get(arguments, "links").getArray())
                for (const auto& link : *links) {
                    const auto from = link.getProperty("from", juce::var()).toString();
                    const auto to = link.getProperty("to", juce::var()).toString();
                    const auto split = [&](const juce::String& end, bool output) {
                        const auto key = end.upToFirstOccurrenceOf(".", false, false);
                        const auto pinName = end.fromFirstOccurrenceOf(".", false, false).toStdString();
                        const auto node = keys.find(key);
                        if (node == keys.end()) Fail("invalid_arguments", "Link end \"" + end + "\" names no node (write node.pin).", 400);
                        const auto* graphNode = graph->FindNode(node->second);
                        const auto& pins = output ? graphNode->Outputs() : graphNode->Inputs();
                        const auto pin = std::find_if(pins.begin(), pins.end(), [&](const ns::Pin& p) { return p.name == pinName; });
                        if (pin == pins.end())
                            Fail("invalid_arguments", "Node \"" + key + "\" has no " + (output ? "output " : "input ") + juce::String(pinName) + ".", 400);
                        return std::pair<ns::NodeId, ns::PinId>{node->second, pin->id};
                    };
                    const auto source = split(from, true);
                    const auto target = split(to, false);
                    if (!graph->Connect(source.first, source.second, target.first, target.second).has_value())
                        Fail("invalid_arguments", "Could not link " + from + " to " + to + " (the pin types do not connect).", 400);
                }
        }

        creation::assets::AssetDescriptor saved;
        juce::String error;
        if (!ce::material::SaveMaterialAsset(projectSession_, assetRoot, name, *graph, registry, saved, error))
            Fail("invalid_arguments", "Not saved: " + error, 400);
        viewport_.ResolveMaterialAssets(ce::assets::ProjectResources(projectSession_));
        materialsPanel_.refreshLists();
        viewport_.MarkFrameSnapshotDirty();
        juce::Array<juce::var> problems;
        if (const auto* diagnostics = viewport_.MaterialDiagnostics().getDynamicObject())
            if (const auto* list = diagnostics->getProperty("problems").getArray())
                for (const auto& problem : *list)
                    if (problem.toString().contains("\"" + name + "\"")) problems.add(problem);
        juce::Array<juce::var> dependencies;
        for (const auto& dependency : saved.dependencies) dependencies.add(dependency.assetId);
        return Object({{"saved", true}, {"name", name}, {"assetId", saved.id}, {"versionId", saved.versionId},
                       {"logicalPath", saved.logicalPath}, {"dependencies", dependencies}, {"problems", problems},
                       {"installed", viewport_.Catalog().FindMaterial(name) != nullptr},
                       {"projectRevision", projectSession_.getManifest().revision}});
    }

    case SceneAction::presentationGet: {
        const auto grid = [&] {
            const std::lock_guard lock(world_.RegistryMutex());
            return ce::scene::GameplayReferenceGrid(world_.Registry());
        }();
        const auto sun = viewport_.GetSunLight();
        juce::Array<juce::var> lights;
        for (int i = 0; i < viewport_.GetPointLightCount(); ++i) {
            const auto light = viewport_.GetPointLight(i);
            lights.add(Object({{"position", Triple(light.position)}, {"color", Triple(light.color)}, {"intensity", light.intensity}}));
        }
        const auto environment = viewport_.GetEnvironment();
        const auto shadows = viewport_.GetShadowSettings();
        const auto post = viewport_.GetPostSettings();
        return Object({
            {"gameplayReferenceGrid", grid.value_or(false)}, {"gameplayReferenceGridConfigured", grid.has_value()},
            {"sun", Object({{"direction", Triple(sun.direction)}, {"color", Triple(sun.color)}, {"intensity", sun.intensity}})},
            {"pointLights", lights}, {"maxPointLights", ce::kMaxPointLights},
            {"environment", Object({{"enabled", environment.enabled}, {"timeOfDay", environment.timeOfDay},
                                    {"fogDensity", environment.fogDensity}, {"overcast", environment.overcast}})},
            {"shadows", Object({{"enabled", shadows.enabled}, {"sunDistance", shadows.sunDistance},
                                {"sunResolution", shadows.sunResolution}, {"spotResolution", shadows.spotResolution}})},
            {"post", Object({{"enabled", post.enabled}, {"exposure", post.exposure},
                             {"tonemapper", post.tonemapper == ce::PostProcessor::Tonemapper::aces ? "aces" : "reinhard"},
                             {"bloomIntensity", post.bloomIntensity}, {"bloomThreshold", post.bloomThreshold},
                             {"contrast", post.contrast}, {"saturation", post.saturation},
                             {"tint", juce::Array<juce::var>{post.tint[0], post.tint[1], post.tint[2]}},
                             {"vignette", post.vignette}, {"fxaa", post.fxaa}, {"ambientOcclusion", post.ambientOcclusion},
                             {"aoRadius", post.aoRadius}, {"aoIntensity", post.aoIntensity}})},
            {"camera", Object({{"position", Triple(viewport_.CameraPosition())}, {"forward", Triple(viewport_.CameraForward())}})},
            {"persisted", false}});
    }

    case SceneAction::presentationSet: {
        if (Has(arguments, "gameplayReferenceGrid")) {
            if (isPlaying_) Fail("invalid_state", "Stop editor play before changing the authored reference grid.", 409);
            {
                const std::lock_guard lock(world_.RegistryMutex());
                auto& registry = world_.Registry();
                auto entity = ce::scene::GameplayReferenceGridEntity(registry);
                if (entity == entt::null) {
                    entity = world_.CreateEntity();
                    registry.emplace_or_replace<ce::scene::InstanceId>(entity, ce::scene::InstanceId{ce::scene::kGameplayReferenceGrid});
                    registry.emplace_or_replace<ce::scene::Name>(entity, ce::scene::Name{"Gameplay Reference Grid"});
                }
                registry.get_or_emplace<ce::scene::SceneFlags>(entity).visible = static_cast<bool>(Get(arguments, "gameplayReferenceGrid"));
            }
            changed();
        }
        if (Has(arguments, "sun")) {
            const auto values = Get(arguments, "sun");
            auto sun = viewport_.GetSunLight();
            sun.direction = Vec3D(Get(values, "direction"), sun.direction);
            sun.color = Vec3D(Get(values, "color"), sun.color);
            if (Has(values, "intensity")) sun.intensity = static_cast<float>(static_cast<double>(Get(values, "intensity")));
            viewport_.SetSunLight(sun);
        }
        if (Has(arguments, "pointLights")) {
            const auto* lights = Get(arguments, "pointLights").getArray();
            if (lights->size() > ce::kMaxPointLights)
                Fail("invalid_input", "At most " + juce::String(ce::kMaxPointLights) + " point lights.");
            while (viewport_.GetPointLightCount() > 0) viewport_.RemovePointLight(viewport_.GetPointLightCount() - 1);
            for (int i = 0; i < lights->size(); ++i) {
                viewport_.AddPointLight();
                ce::PointLight light;
                const auto& values = (*lights)[i];
                light.position = Vec3D(Get(values, "position"), light.position);
                light.color = Vec3D(Get(values, "color"), light.color);
                if (Has(values, "intensity")) light.intensity = static_cast<float>(static_cast<double>(Get(values, "intensity")));
                viewport_.SetPointLight(i, light);
            }
        }
        if (Has(arguments, "environment")) {
            const auto values = Get(arguments, "environment");
            auto environment = viewport_.GetEnvironment();
            if (Has(values, "enabled")) environment.enabled = static_cast<bool>(Get(values, "enabled"));
            if (Has(values, "timeOfDay")) environment.timeOfDay = static_cast<float>(static_cast<double>(Get(values, "timeOfDay")));
            if (Has(values, "fogDensity")) environment.fogDensity = static_cast<float>(static_cast<double>(Get(values, "fogDensity")));
            if (Has(values, "overcast")) environment.overcast = static_cast<float>(static_cast<double>(Get(values, "overcast")));
            viewport_.SetEnvironment(environment);
        }
        if (Has(arguments, "shadows")) {
            const auto values = Get(arguments, "shadows");
            auto shadows = viewport_.GetShadowSettings();
            if (Has(values, "enabled")) shadows.enabled = static_cast<bool>(Get(values, "enabled"));
            if (Has(values, "sunDistance")) shadows.sunDistance = juce::jlimit(5.0f, 1000.0f, static_cast<float>(static_cast<double>(Get(values, "sunDistance"))));
            if (Has(values, "sunResolution")) shadows.sunResolution = juce::jlimit(256, 8192, static_cast<int>(Get(values, "sunResolution")));
            if (Has(values, "spotResolution")) shadows.spotResolution = juce::jlimit(256, 4096, static_cast<int>(Get(values, "spotResolution")));
            viewport_.SetShadowSettings(shadows);
        }
        if (Has(arguments, "post")) {
            const auto values = Get(arguments, "post");
            auto post = viewport_.GetPostSettings();
            const auto number = [&](const char* name, float& field, float low, float high) {
                if (Has(values, name)) field = juce::jlimit(low, high, static_cast<float>(static_cast<double>(Get(values, name))));
            };
            if (Has(values, "enabled")) post.enabled = static_cast<bool>(Get(values, "enabled"));
            if (Has(values, "tonemapper")) {
                const auto name = Get(values, "tonemapper").toString();
                if (name != "reinhard" && name != "aces") Fail("invalid_input", "post.tonemapper is \"reinhard\" or \"aces\".");
                post.tonemapper = name == "aces" ? ce::PostProcessor::Tonemapper::aces : ce::PostProcessor::Tonemapper::reinhard;
            }
            number("exposure", post.exposure, -16.0f, 16.0f);
            number("bloomIntensity", post.bloomIntensity, 0.0f, 4.0f);
            number("bloomThreshold", post.bloomThreshold, 0.0f, 64.0f);
            number("contrast", post.contrast, 0.0f, 4.0f);
            number("saturation", post.saturation, 0.0f, 4.0f);
            number("vignette", post.vignette, 0.0f, 1.0f);
            number("aoRadius", post.aoRadius, 0.05f, 5.0f);
            number("aoIntensity", post.aoIntensity, 0.0f, 1.0f);
            if (Has(values, "tint")) {
                const auto tint = Vec3D(Get(values, "tint"), juce::Vector3D<float>(post.tint[0], post.tint[1], post.tint[2]));
                post.tint = { juce::jlimit(0.0f, 4.0f, tint.x), juce::jlimit(0.0f, 4.0f, tint.y), juce::jlimit(0.0f, 4.0f, tint.z) };
            }
            if (Has(values, "fxaa")) post.fxaa = static_cast<bool>(Get(values, "fxaa"));
            if (Has(values, "ambientOcclusion")) post.ambientOcclusion = static_cast<bool>(Get(values, "ambientOcclusion"));
            viewport_.SetPostSettings(post);
        }
        lightPanel_.RefreshFromViewport();
        viewport_.MarkFrameSnapshotDirty();
        return isFullDetail() ? ExecuteSceneCommand(SceneAction::presentationGet, Object())
                              : Object({{"updated", true}, {"persisted", false}});
    }

    case SceneAction::select: {
        const auto reference = Get(arguments, "entity").toString();
        interactions_.select(reference.isEmpty() ? entt::null : findEntity(reference));
        return Object({{"selected", reference}});
    }

    case SceneAction::capture: {
        const auto folder = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getSiblingFile("logs").getChildFile("captures");
        folder.createDirectory();
        const auto file = folder.getChildFile("editor-" + juce::Time::getCurrentTime().formatted("%Y%m%d-%H%M%S") + "-"
                                              + juce::String(juce::Time::getMillisecondCounter() % 1000) + ".png");
        viewport_.CaptureFrame([file](juce::Image image) {
            const auto partial = file.withFileExtension(".partial");
            {
                juce::FileOutputStream stream(partial);
                if (stream.openedOk()) juce::PNGImageFormat().writeImageToStream(image, stream);
            }
            partial.moveFileTo(file);
        });
        return Object({{"path", file.getFullPathName()}});
    }

    case SceneAction::textures:
        return Object({{"textures", viewport_.DescribeRuntimeTextures()}});

    case SceneAction::assetReport: {
        const bool full = isFullDetail();
        std::set<std::string> include;
        if (const auto* list = Get(arguments, "include").getArray())
            for (const auto& item : *list) include.insert(item.toString().toStdString());
        const auto wants = [&](const char* name) { return full || include.contains(name); };
        const bool wantAssets = wants("assets") || Has(arguments, "kind") || Has(arguments, "search") || Has(arguments, "limit") || Has(arguments, "offset");
        const int limit = Has(arguments, "limit") ? std::clamp(static_cast<int>(Get(arguments, "limit")), 1, 5000) : (full ? 500 : 25);
        const int offset = Has(arguments, "offset") ? std::max(0, static_cast<int>(Get(arguments, "offset"))) : 0;

        ce::assets::AssetReportOptions options;
        options.kind = Get(arguments, "kind").toString();
        options.search = Get(arguments, "search").toString();
        options.limit = wantAssets ? std::min(5000, offset + limit) : 0;
        {
            // Pack assets the open scene places: the catalog of the project does not list them.
            std::map<juce::String, ce::assets::PackUse> uses;
            std::lock_guard<std::mutex> lock(world_.RegistryMutex());
            for (auto [entity, reference] : world_.Registry().view<const ce::scene::MeshAssetReference>().each()) {
                if (reference.packId.isEmpty()) continue;
                auto& use = uses[reference.packId + "@" + reference.packVersion + "/" + reference.assetId];
                use.packId = reference.packId;
                use.packVersion = reference.packVersion;
                use.assetId = reference.assetId;
                ++use.instances;
            }
            for (auto& [key, use] : uses) options.packUses.push_back(use);
        }
        auto fullReport = ce::assets::BuildAssetReport(projectSession_, options);
        if (full) {
            Put(fullReport, "editorMemory", viewport_.DescribeAssetMemory());
            Put(fullReport, "editorTextureStreaming", viewport_.DescribeTextureStreaming());
            if (textureBuilder_) Put(fullReport, "textureBuilder", textureBuilder_->Describe());
            return fullReport;
        }
        auto out = Object({{"project", Get(fullReport, "project")},
                           {"revision", Get(fullReport, "revision")},
                           {"totals", Get(fullReport, "totals")}});
        const auto arraySize = [&](const char* key) {
            const auto* a = Get(fullReport, key).getArray();
            return a != nullptr ? a->size() : 0;
        };
        Put(out, "counts", Object({{"unused", arraySize("unused")}, {"missing", arraySize("missing")}, {"packs", arraySize("packs")}}));
        if (wants("largest")) Put(out, "largest", Get(fullReport, "largest"));
        if (wants("unused")) Put(out, "unused", Get(fullReport, "unused"));
        if (wants("missing")) Put(out, "missing", Get(fullReport, "missing"));
        if (wants("packs")) Put(out, "packs", Get(fullReport, "packs"));
        if (wantAssets) {
            juce::Array<juce::var> page;
            if (const auto* rows = Get(fullReport, "assets").getArray()) {
                for (int i = offset; i < rows->size() && page.size() < limit; ++i) page.add((*rows)[i]);
            }
            const int matching = static_cast<int>(Get(Get(fullReport, "totals"), "matching"));
            Put(out, "offset", offset);
            Put(out, "limit", limit);
            Put(out, "count", page.size());
            Put(out, "hasMore", offset + page.size() < matching);
            if (offset + page.size() < matching) Put(out, "nextOffset", offset + page.size());
            Put(out, "assets", page);
        }
        const auto mem = viewport_.DescribeAssetMemory();
        if (wants("editorMemory")) {
            Put(out, "editorMemory", mem);
        } else {
            auto memSummary = Object();
            if (const auto* mo = mem.getDynamicObject()) {
                for (const auto* k : { "totalBytes", "meshBytes", "textureBytes", "totalMB", "assets", "meshes", "textures" }) {
                    if (mo->hasProperty(k)) {
                        const auto v = mo->getProperty(k);
                        if (v.isArray()) Put(memSummary, k, v.getArray()->size());
                        else Put(memSummary, k, v);
                    }
                }
            }
            Put(out, "editorMemorySummary", memSummary);
        }
        if (wants("editorTextureStreaming")) Put(out, "editorTextureStreaming", viewport_.DescribeTextureStreaming());
        if (wants("textureBuilder") && textureBuilder_) Put(out, "textureBuilder", textureBuilder_->Describe());
        return out;
    }

    case SceneAction::shadersPrepare: {
        if (viewport_.AssetResolveBusy()) Fail("conflict", "Assets are still resolving; prepare shaders when loading has finished.", 409);
        return viewport_.PrepareShaders();
    }

    case SceneAction::texturesCompress: {
        const bool everything = Has(arguments, "everything") && static_cast<bool>(Get(arguments, "everything"));
        if (Has(arguments, "wait") && static_cast<bool>(Get(arguments, "wait"))) {
            juce::StringArray problems;
            const auto started = juce::Time::getMillisecondCounterHiRes();
            const int built = ce::assets::BuildGpuTexturesNow(projectSession_, everything, problems);
            juce::Array<juce::var> list;
            for (const auto& p : problems) list.add(p);
            return Object({{"built", built}, {"problems", list}, {"milliseconds", juce::Time::getMillisecondCounterHiRes() - started},
                           {"projectRevision", projectSession_.getManifest().revision}});
        }
        const int queued = textureBuilder_ ? textureBuilder_->Scan(everything) : 0;
        auto state = textureBuilder_ ? textureBuilder_->Describe() : juce::var(new juce::DynamicObject());
        Put(state, "newlyQueued", queued);
        return state;
    }

    case SceneAction::imageRegister: {
        juce::MemoryBlock bytes;
        if (Has(arguments, "base64") == Has(arguments, "path")) Fail("invalid_arguments", "Give either base64 (with fileName) or path.", 400);
        auto fileName = Has(arguments, "fileName") ? Get(arguments, "fileName").toString() : juce::String();
        juce::String origin = "developer-api:" + fileName;
        if (Has(arguments, "path")) {
            const auto path = Get(arguments, "path").toString();
            if (!projectSession_.readEntry(path, bytes)) Fail("not_found", path + " is not an entry of the open project.", 404);
            if (fileName.isEmpty()) fileName = path.fromLastOccurrenceOf("/", false, false);
            origin = path;
        } else if (fileName.isEmpty()) {
            Fail("invalid_arguments", "fileName gives the format of base64 bytes.", 400);
        } else if (!DecodeBase64(Get(arguments, "base64").toString(), bytes) || bytes.getSize() == 0) {
            Fail("invalid_arguments", "base64 is not valid.", 400);
        }
        juce::StringArray tags;
        if (const auto* list = Get(arguments, "tags").getArray())
            for (const auto& tag : *list) tags.add(tag.toString());
        ce::assets::ProjectContentAssetStore::RegisteredImage registered;
        juce::String error;
        if (!ce::assets::ProjectContentAssetStore::registerImage(projectSession_, activeGame_.assetRoot(), Get(arguments, "name").toString(),
                                                                 fileName, bytes, origin,
                                                                 Has(arguments, "asset") ? Get(arguments, "asset").toString() : juce::String(),
                                                                 Has(arguments, "description") ? Get(arguments, "description").toString() : juce::String(),
                                                                 tags, registered, error))
            Fail("invalid_arguments", error, 400);
        contentBrowserPanel_.Refresh();
        if (textureBuilder_) textureBuilder_->Scan(false);
        const auto& d = registered.descriptor;
        return Object({{"assetId", d.id}, {"versionId", d.versionId}, {"reference", ce::assets::AssetReferenceFor(d.id)},
                       {"name", d.displayName}, {"logicalPath", d.logicalPath}, {"revision", d.revision},
                       {"width", registered.width}, {"height", registered.height}, {"created", registered.created}});
    }

    case SceneAction::textureSet: {
        const auto name = Get(arguments, "name").toString().toStdString();
        std::string error;
        if (Has(arguments, "graph")) {
            ce::render::TextureGraphRequest request;
            request.graph = Get(arguments, "graph").toString().toStdString();
            if (Has(arguments, "output")) request.output = Get(arguments, "output").toString().toStdString();
            if (const auto* params = Get(arguments, "params").getDynamicObject())
                for (const auto& property : params->getProperties()) {
                    if (!property.value.isDouble() && !property.value.isInt() && !property.value.isInt64() && !property.value.isBool())
                        Fail("invalid_arguments", "params." + property.name.toString() + " must be a number.", 400);
                    request.params[property.name.toString().toStdString()] = static_cast<double>(property.value);
                }
            if (!viewport_.RequestRuntimeTexture(name, std::move(request), error)) Fail("invalid_arguments", juce::String(error), 400);
            return Object({{"name", juce::String(name)}, {"state", "queued"}});
        }
        if (!Has(arguments, "pixels") || !Has(arguments, "width") || !Has(arguments, "height"))
            Fail("invalid_arguments", "Give graph, or width, height and pixels.", 400);
        std::vector<float> pixels;
        if (const auto* values = Get(arguments, "pixels").getArray())
            for (const auto& v : *values) pixels.push_back(static_cast<float>(static_cast<double>(v)));
        if (!viewport_.SetRuntimeTexturePixels(name, static_cast<int>(Get(arguments, "width")), static_cast<int>(Get(arguments, "height")), pixels,
                                               Has(arguments, "data") && static_cast<bool>(Get(arguments, "data")), error))
            Fail("invalid_arguments", juce::String(error), 400);
        return Object({{"name", juce::String(name)}, {"state", "ready"}});
    }

    case SceneAction::particles: {
        const auto reference = Get(arguments, "entity").toString();
        const auto entity = findEntity(reference);
        const auto action = ce::scene::ParticleActionFromName(Get(arguments, "action").toString().toStdString());
        std::array<float, 3> position{};
        if (Has(arguments, "position")) {
            const auto p = Vec3D(Get(arguments, "position"), {});
            position = { p.x, p.y, p.z };
        }
        const int count = Has(arguments, "count") ? static_cast<int>(Get(arguments, "count")) : 0;
        const double value = Has(arguments, "value") ? static_cast<double>(Get(arguments, "value")) : 0.0;
        bool done = false;
        {
            std::lock_guard<std::mutex> lock(world_.RegistryMutex());
            done = action && ce::scene::ControlParticles(world_.Registry(), entity, *action, count, position, value);
        }
        if (!done) Fail("invalid_input", "\"" + reference + "\" has no particle emitter, or the request's values are out of range.");
        viewport_.MarkFrameSnapshotDirty();   // the stopped editor publishes a snapshot only when something changed
        // A preview control: playing state is a component value (saved like an edit); bursts, restarts and spawns are not.
        return Object({{"done", true}, {"action", Get(arguments, "action")}});
    }

    case SceneAction::contentLayers: case SceneAction::contentLayersSet: case SceneAction::contentLayerWrite:
    case SceneAction::contentLayerRemove: {
        if (activeGame_.id.isEmpty()) Fail("unavailable", "No game is open: content layers belong to a game.", 409);
        const auto root = ce::content::ProjectLayerRoot(activeGame_);
        const auto report = [this] {
            if (contentLayersPanel_) contentLayersPanel_->Refresh();
            return ContentLayerReport(nullptr);
        };
        if (action == SceneAction::contentLayers) return ContentLayerReport(nullptr);
        if (action == SceneAction::contentLayersSet) {
            juce::StringArray order;
            for (const auto& id : *Get(arguments, "enabled").getArray()) order.add(id.toString());
            if (const auto why = SaveContentLoadOrder(order); why.isNotEmpty()) Fail("invalid_arguments", why, 400);
            return report();
        }
        const auto layer = Get(arguments, "layer").toString();
        if (!ce::deployment::Token(layer, 64)) Fail("invalid_arguments", "layer must be a portable identifier (letters, digits, '-', '_', '.').", 400);
        const auto path = Get(arguments, "path").toString();
        const bool validPath = path == ce::content::layerManifestName ||
                               (path.startsWith("files/") && ce::deployment::PortablePath(path.substring(6)));
        if (action == SceneAction::contentLayerWrite) {
            if (!validPath) Fail("invalid_arguments", "path must be layer.json or files/<logical path of the game resource>.", 400);
            if (Has(arguments, "text") == Has(arguments, "base64")) Fail("invalid_arguments", "Give either text or base64.", 400);
            juce::MemoryBlock bytes;
            if (Has(arguments, "text")) {
                const auto text = Get(arguments, "text").toString();
                bytes.append(text.toRawUTF8(), text.getNumBytesAsUTF8());
            } else if (!DecodeBase64(Get(arguments, "base64").toString(), bytes)) Fail("invalid_arguments", "base64 is not valid.", 400);
            if (!projectSession_.writeEntry(root + layer + "/" + path, bytes)) Fail("storage_failure", projectSession_.getLastWriteError(), 500);
            return report();
        }
        if (path.isNotEmpty()) {
            if (!validPath || !projectSession_.containsEntry(root + layer + "/" + path) || !projectSession_.removeEntry(root + layer + "/" + path))
                Fail("not_found", "That layer file does not exist or could not be removed.", 404);
        } else {
            int removed = 0;
            for (const auto& entry : projectSession_.listEntryPaths())
                if (entry.startsWith(root + layer + "/") && projectSession_.removeEntry(entry)) ++removed;
            if (removed == 0) Fail("not_found", "No layer " + layer + " in the open game.", 404);
        }
        return report();
    }

    case SceneAction::undo: {
        const bool done = UndoSceneEdit();
        return Object({{"done", done}, {"history", sceneHistory_.Describe()}});
    }
    case SceneAction::redo: {
        const bool done = RedoSceneEdit();
        return Object({{"done", done}, {"history", sceneHistory_.Describe()}});
    }
    case SceneAction::history: {
        juce::Array<juce::var> graphs;
        graphs.add(materialsPanel_.DescribeGraph());
        for (const auto& [name, entry] : openPodEditors_) graphs.add(entry.editor->DescribeGraph());
        for (auto& graph : graphs) if (auto* object = graph.getDynamicObject()) object->removeProperty("graph");
        return Object({{"scene", sceneHistory_.Describe()}, {"graphs", graphs}});
    }
    case SceneAction::viewGet: case SceneAction::viewSet: case SceneAction::viewFocus: case SceneAction::snapSet: {
        static const char* modeNames[] = { "perspective", "top", "front", "right" };
        juce::var framed;
        if (action == SceneAction::viewSet) {
            const auto mode = Get(arguments, "mode").toString();
            for (int m = 0; m < 4; ++m)
                if (mode == modeNames[m]) viewport_.SetEditorViewMode(static_cast<ce::EditorViewMode>(m));
            if (Has(arguments, "position") || Has(arguments, "halfHeight")) {
                const auto current = viewport_.CurrentEditorView();
                std::optional<juce::Vector3D<float>> target;
                if (Has(arguments, "target")) target = Vec3D(Get(arguments, "target"), current.position + current.forward);
                std::optional<float> halfHeight;
                if (Has(arguments, "halfHeight")) halfHeight = static_cast<float>(static_cast<double>(Get(arguments, "halfHeight")));
                viewport_.PlaceEditorView(Vec3D(Get(arguments, "position"), current.position), target, halfHeight);
            }
        }
        if (action == SceneAction::viewFocus) {
            const auto reference = Get(arguments, "entity").toString();
            const auto entity = reference.isEmpty() ? interactions_.selected() : findEntity(reference);
            juce::Vector3D<float> centre;
            float radius = 0.0f;
            if (entity == entt::null || !viewport_.EntityBounds(entity, centre, radius))
                Fail("not_found", reference.isEmpty() ? "Nothing is selected to frame." : "No entity \"" + reference + "\" in the open scene.", 404);
            viewport_.FrameEntity(entity);
            framed = Object({{"centre", Triple(centre)}, {"radius", radius}});
        }
        if (action == SceneAction::snapSet) {
            auto& snap = interactions_.snapSettings();
            auto& angle = interactions_.angleSnapSettings();
            if (Has(arguments, "grid")) snap.enabled = static_cast<bool>(Get(arguments, "grid"));
            if (Has(arguments, "gridMeters")) snap.translationMeters = static_cast<float>(static_cast<double>(Get(arguments, "gridMeters")));
            if (Has(arguments, "surface")) snap.surface = static_cast<bool>(Get(arguments, "surface"));
            if (Has(arguments, "angle")) angle.enabled = static_cast<bool>(Get(arguments, "angle"));
            if (Has(arguments, "angleDegrees")) angle.degrees = static_cast<float>(static_cast<double>(Get(arguments, "angleDegrees")));
        }
        const auto view = viewport_.CurrentEditorView();
        const auto& snap = interactions_.snapSettings();
        const auto& angle = interactions_.angleSnapSettings();
        auto result = Object({{"mode", modeNames[static_cast<int>(view.mode) & 3]},
                              {"requestedMode", modeNames[static_cast<int>(viewport_.GetEditorViewMode()) & 3]},
                              {"position", Triple(view.position)}, {"forward", Triple(view.forward)}, {"up", Triple(view.up)},
                              {"halfHeight", view.halfHeight}, {"moving", viewport_.IsEditorViewMoving()},
                              {"viewport", juce::Array<juce::var>{ viewport_.getWidth(), viewport_.getHeight() }},
                              {"snap", Object({{"grid", snap.enabled}, {"gridMeters", snap.translationMeters}, {"surface", snap.surface},
                                               {"angle", angle.enabled}, {"angleDegrees", angle.degrees}})},
                              {"lastSurfaceSnap", viewport_.DescribeLastSurfaceSnap()}});
        if (!framed.isVoid()) Put(result, "framed", framed);
        return result;
    }
    case SceneAction::uiDocument: case SceneAction::uiDocumentSet: {
        if (activeGame_.id.isEmpty()) Fail("unavailable", "No game is open.", 409);
        ce::gameui::ProjectUi ui(projectSession_, activeGame_);
        juce::String error;
        ce::gameui::Definition document;
        if (action == SceneAction::uiDocumentSet) {
            if (!ce::gameui::decode(juce::JSON::toString(Get(arguments, "document")), document, error) || !ui.save(document, error))
                Fail("invalid_arguments", error, 400);
            if (!isFullDetail())
                return Object({{"saved", true}, {"interfaces", static_cast<int>(document.interfaces.size())}});
        }
        if (!ui.load(document, error)) Fail("operation_failed", error, 500);
        const auto encoded = juce::JSON::parse(ce::gameui::encode(document));
        if (isFullDetail()) return encoded;
        const auto ifaceFilter = Get(arguments, "interface").toString();
        const auto compFilter = Get(arguments, "component").toString();
        if (ifaceFilter.isNotEmpty()) {
            if (const auto* list = Get(encoded, "interfaces").getArray()) {
                for (const auto& item : *list) {
                    if (Get(item, "id").toString() != ifaceFilter) continue;
                    if (compFilter.isEmpty()) return item;
                    if (const auto* nodes = Get(item, "components").getArray()) {
                        for (const auto& node : *nodes)
                            if (Get(node, "id").toString() == compFilter)
                                return Object({{"interface", ifaceFilter}, {"component", node}});
                    }
                    Fail("not_found", "No component \"" + compFilter + "\" in interface \"" + ifaceFilter + "\".", 404);
                }
            }
            Fail("not_found", "No interface \"" + ifaceFilter + "\" in ui/interfaces.json.", 404);
        }
        juce::Array<juce::var> summaries;
        for (const auto& item : document.interfaces) {
            auto row = Object({{"id", item.id}, {"mode", item.mode}, {"automatic", item.automatic},
                               {"layer", item.layer}, {"componentCount", static_cast<int>(item.nodes.size())}});
            if (item.anchor.isNotEmpty()) Put(row, "anchor", item.anchor);
            if (item.vrAttachment.isNotEmpty()) Put(row, "vrAttachment", item.vrAttachment);
            summaries.add(row);
        }
        const auto countObj = [](const juce::var& v) {
            const auto* o = v.getDynamicObject();
            return o != nullptr ? o->getProperties().size() : 0;
        };
        return Object({{"interfaceCount", summaries.size()},
                       {"styleCount", countObj(Get(encoded, "styles"))},
                       {"classCount", countObj(Get(encoded, "classes"))},
                       {"compositeCount", countObj(Get(encoded, "composites"))},
                       {"interfaces", summaries}});
    }
    case SceneAction::objectMaterials: case SceneAction::objectMaterialsSet: {
        using ce::scene::AssetCatalog;
        const auto id = Get(arguments, "definition").toString();
        const auto* found = objectDefinitions_.find(id);
        if (found == nullptr) Fail("not_found", "No Object Definition \"" + id + "\".", 404);
        auto definition = *found;
        const auto installed = viewport_.Catalog().MaterialNames();
        const auto isInstalled = [&](const juce::String& name) { return std::find(installed.begin(), installed.end(), name) != installed.end(); };
        juce::Array<juce::var> unknown;

        if (action == SceneAction::objectMaterialsSet) {
            const auto wanted = Get(arguments, "component").toString();
            ce::scene::ObjectComponentEntry* part = nullptr;
            for (auto& c : definition.components)
                if (c.kind == ce::scene::ObjectComponentKind::Mesh && (c.componentInstanceId == wanted || c.meshNodeName == wanted)) { part = &c; break; }
            if (part == nullptr) Fail("not_found", "\"" + id + "\" has no mesh part \"" + wanted + "\" (componentInstanceId or node name).", 404);
            if (Has(arguments, "material")) part->materialName = Get(arguments, "material").toString().trim();
            if ((bool) Get(arguments, "replace")) part->surfaceMaterials.clear();
            if (const auto* surfaces = Get(arguments, "surfaces").getDynamicObject()) {
                for (const auto& p : surfaces->getProperties()) {
                    const auto surface = p.name.toString();
                    const auto material = p.value.isVoid() ? juce::String() : p.value.toString().trim();
                    auto& list = part->surfaceMaterials;
                    list.erase(std::remove_if(list.begin(), list.end(), [&](const auto& e) { return e.surfaceId == surface; }), list.end());
                    if (material.isNotEmpty()) list.push_back({ surface, material });
                }
            }
            juce::String error;
            if (!objectDefinitions_.upsert(definition, error)) Fail("invalid_arguments", error, 400);
            if (!objectDefinitions_.Save(projectSession_, id, error)) Fail("io_error", "Assigned, but the definition could not be saved: " + error, 500);
            // Placed instances in the open scene draw with the new materials at once.
            {
                std::lock_guard<std::mutex> lock(world_.RegistryMutex());
                auto& registry = world_.Registry();
                for (const auto [entity, reference] : registry.view<ce::scene::MeshAssetReference>().each()) {
                    const auto* parent = registry.try_get<const ce::scene::Parent>(entity);
                    const auto* owner = parent != nullptr && registry.valid(parent->value)
                        ? registry.try_get<const ce::scene::ObjectDefinitionRef>(parent->value) : nullptr;
                    if (owner == nullptr || owner->definitionId != id || reference.assetId != part->meshAssetId
                        || reference.nodeIndex != part->meshNodeIndex) continue;
                    reference.materialName = part->materialName;
                    reference.surfaceMaterials = part->surfaceMaterials;
                }
            }
            viewport_.MarkFrameSnapshotDirty();
        }

        juce::Array<juce::var> parts;
        for (const auto& c : definition.components) {
            if (c.kind != ce::scene::ObjectComponentKind::Mesh) continue;
            const auto asset = viewport_.Catalog().Find(
                AssetCatalog::PartAssetKey(c.meshAssetId, c.meshAssetVersionId, c.meshPackId, c.meshPackVersion, c.meshNodeIndex));
            juce::Array<juce::var> surfaces;
            for (const auto& s : asset.surfaces) surfaces.add(s.id);
            if (c.materialName.isNotEmpty() && !isInstalled(c.materialName)) unknown.addIfNotAlreadyThere(c.materialName);
            for (const auto& s : c.surfaceMaterials) if (!isInstalled(s.materialName)) unknown.addIfNotAlreadyThere(s.materialName);
            parts.add(Object({{"componentInstanceId", c.componentInstanceId}, {"node", c.meshNodeName}, {"nodeIndex", c.meshNodeIndex},
                              {"meshAsset", c.meshAssetId}, {"material", c.materialName},
                              {"surfaceMaterials", ce::scene::SurfaceMaterialsToVar(c.surfaceMaterials)},
                              {"modelLoaded", asset.mesh != nullptr}, {"surfaces", surfaces}}));
        }
        return Object({{"definition", id}, {"parts", parts}, {"notInstalled", unknown}});
    }

    case SceneAction::localization: case SceneAction::localizationSet: {
        if (activeGame_.id.isEmpty()) Fail("unavailable", "No game is open.", 409);
        ce::gameui::ProjectUi ui(projectSession_, activeGame_);
        juce::String error;
        ce::localization::StringTable table;
        if (action == SceneAction::localizationSet) {
            if (!table.Parse(juce::JSON::toString(Get(arguments, "table")), error) || !ui.saveStrings(table, error))
                Fail("invalid_arguments", error, 400);
        }
        if (!ui.loadStrings(table, error)) Fail("operation_failed", error, 500);
        juce::Array<juce::var> problems;
        for (const auto& problem : table.Problems()) problems.add(problem);
        const auto fullTable = table.ToVar();
        if (isFullDetail()) return Object({{"table", fullTable}, {"problems", problems}});

        const auto* entriesObj = Get(fullTable, "entries").getDynamicObject();
        const int totalKeys = entriesObj != nullptr ? entriesObj->getProperties().size() : 0;
        if (action == SceneAction::localizationSet) {
            return Object({{"saved", true}, {"defaultLanguage", Get(fullTable, "defaultLanguage")},
                           {"languages", Get(fullTable, "languages")}, {"keyCount", totalKeys}, {"problems", problems}});
        }
        const auto langFilter = Get(arguments, "language").toString();
        const auto prefixFilter = Get(arguments, "prefix").toString();
        const bool targeted = langFilter.isNotEmpty() || prefixFilter.isNotEmpty() || Has(arguments, "limit") || Has(arguments, "offset");
        auto out = Object({{"defaultLanguage", Get(fullTable, "defaultLanguage")},
                           {"languages", Get(fullTable, "languages")},
                           {"keyCount", totalKeys}, {"problems", problems}});
        if (targeted && entriesObj != nullptr) {
            const int limit = Has(arguments, "limit") ? std::clamp(static_cast<int>(Get(arguments, "limit")), 1, 5000) : 50;
            const int offset = Has(arguments, "offset") ? std::max(0, static_cast<int>(Get(arguments, "offset"))) : 0;
            juce::Array<juce::Identifier> keys;
            for (const auto& prop : entriesObj->getProperties()) {
                if (prefixFilter.isNotEmpty() && !prop.name.toString().startsWithIgnoreCase(prefixFilter)) continue;
                keys.add(prop.name);
            }
            auto pageEntries = Object();
            int returned = 0;
            for (int i = offset; i < keys.size() && returned < limit; ++i) {
                const auto val = entriesObj->getProperty(keys[i]);
                if (langFilter.isNotEmpty()) {
                    if (const auto* vo = val.getDynamicObject(); vo != nullptr && vo->hasProperty(juce::Identifier(langFilter)))
                        pageEntries.getDynamicObject()->setProperty(keys[i], vo->getProperty(juce::Identifier(langFilter)));
                    else
                        continue;
                } else {
                    pageEntries.getDynamicObject()->setProperty(keys[i], val);
                }
                ++returned;
            }
            Put(out, "total", keys.size());
            Put(out, "count", returned);
            Put(out, "offset", offset);
            Put(out, "limit", limit);
            Put(out, "hasMore", offset + returned < keys.size());
            Put(out, "entries", pageEntries);
        }
        return out;
    }
    case SceneAction::profile: {
        if (static_cast<bool>(Get(arguments, "open"))) EnsureProfilerPanelOpen();
        std::int64_t entity = -1;
        if (const auto reference = Get(arguments, "entity").toString(); reference.isNotEmpty())
            entity = static_cast<std::int64_t>(static_cast<std::uint32_t>(findEntity(reference)));
        return DescribeProfile(Has(arguments, "traceLimit") ? static_cast<int>(Get(arguments, "traceLimit")) : 40,
                               Get(arguments, "function").toString().toStdString(), entity);
    }
    case SceneAction::pointer: {
        juce::Point<float> at{ static_cast<float>(static_cast<double>(Get(arguments, "x"))), static_cast<float>(static_cast<double>(Get(arguments, "y"))) };
        if (Has(arguments, "world") && !viewport_.ProjectToView(Vec3D(Get(arguments, "world"), {}), at))
            Fail("conflict", "That point is behind the camera.", 409);
        const bool down = static_cast<bool>(Get(arguments, "down"));
        entt::entity under = entt::null;
        juce::Vector3D<float> rayOrigin, rayDirection;
        const bool hasRay = viewport_.PickAt(at, under, rayOrigin, rayDirection);
        viewport_.InjectPointer(at, down);
        const auto selected = interactions_.selected();
        juce::var reference;
        if (selected != entt::null) {
            std::lock_guard<std::mutex> lock(world_.RegistryMutex());
            reference = ce::scene::authoring::Reference(world_.Registry(), selected);
        }
        juce::var underReference;
        if (under != entt::null) {
            std::lock_guard<std::mutex> lock(world_.RegistryMutex());
            underReference = ce::scene::authoring::Reference(world_.Registry(), under);
        }
        return Object({{"x", at.x}, {"y", at.y}, {"down", down}, {"selected", reference}, {"under", underReference},
                       {"ray", hasRay ? juce::var(Object({{"origin", Triple(rayOrigin)}, {"direction", Triple(rayDirection)}})) : juce::var()},
                       {"toolActive", viewport_.HasToolPointer()}, {"lastSurfaceSnap", viewport_.DescribeLastSurfaceSnap()}});
    }
    case SceneAction::podOpen: case SceneAction::podSource: case SceneAction::podSave: {
        const auto pod = Get(arguments, "pod").toString();
        if (action == SceneAction::podOpen) {
            if (podCatalog_.FindEntry(pod) == nullptr) {
                const auto create = Get(arguments, "create").toString();
                if (create.isEmpty()) Fail("not_found", "The project has no Pod \"" + pod + "\" (create makes one).", 404);
                if (create == "source") podCatalog_.GetOrCreateSource(pod, ce::frust::PodKind::Behavior);
                else podCatalog_.GetOrCreateGraph(pod, ce::frust::PodKind::Behavior);
                juce::String error;
                if (!podCatalog_.Save(projectSession_, pod, error)) Fail("failed", "Could not save the new Pod: " + error, 500);
                contentBrowserPanel_.Refresh();
            }
            OpenPodEditor(pod);
        }
        const auto found = openPodEditors_.find(pod);
        if (found == openPodEditors_.end()) Fail("not_found", "The Pod \"" + pod + "\" is not open in the Pod editor (editor.pod.open opens it).", 404);
        auto& editor = *found->second.editor;
        if (action == SceneAction::podSource && !editor.SetSourceText(Get(arguments, "source").toString()))
            Fail("conflict", "The open Pod is a graph Pod; its graph is edited with editor.graph.replace.", 409);
        if (action == SceneAction::podSave) editor.Save();
        const bool source = podCatalog_.AuthoringMode(pod) == ce::frust::PodAuthoringMode::Source;
        return Object({{"pod", pod}, {"mode", source ? "source" : "graph"}, {"status", editor.StatusText()}});
    }
    case SceneAction::graphInspect: case SceneAction::graphReplace: case SceneAction::graphUndo: case SceneAction::graphRedo: {
        auto* panel = GraphPanel(Get(arguments, "panel").toString(), Get(arguments, "pod").toString());
        if (panel == nullptr) Fail("not_found", "No such graph panel is open (a behavior Pod opens in the Pod editor).", 404);
        if (action == SceneAction::graphReplace) {
            juce::String error;
            if (!panel->ReplaceGraph(Get(arguments, "graph").toString().toStdString(), error)) Fail("invalid_input", error);
        }
        bool done = true;
        if (action == SceneAction::graphUndo) done = panel->UndoGraphEdit();
        if (action == SceneAction::graphRedo) done = panel->RedoGraphEdit();
        auto result = panel->DescribeGraph();
        Put(result, "done", done);
        return result;
    }
    }
    Fail("unsupported", "Unknown scene command.", 404);
}
