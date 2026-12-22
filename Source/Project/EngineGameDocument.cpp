#include "Diagnostics/RenderDiagnostics.h"
#include "VR/PresentationConfig.h"
#include "Project/EngineGameDocument.h"

#include <creation/assets/ProjectAssetService.h>

#include "Assets/EngineAssetPack.h"
#include "Scene/Components.h"
#include "Scene/EngineSceneSerializer.h"

#include <iterator>
#include <map>

namespace ce::project
{
namespace
{
juce::String NewId()
{
    return juce::Uuid().toString().replaceCharacters("-", "");
}

juce::MemoryBlock ToMemory(const juce::ValueTree& tree)
{
    const auto xml = tree.createXml();
    const auto text = xml != nullptr ? xml->toString() : juce::String{};
    return { text.toRawUTF8(), static_cast<std::size_t>(text.getNumBytesAsUTF8()) };
}

bool ReadTree(const creation::assets::ProjectSession& session, const juce::String& path,
              juce::ValueTree& result, juce::String& error)
{
    juce::MemoryBlock data;
    if (!session.readEntry(path, data)) {
        error = "Missing Engine document: " + path;
        return false;
    }
    const auto text = juce::String::createStringFromData(data.getData(), static_cast<int>(data.getSize()));
    const auto xml = juce::XmlDocument::parse(text);
    if (xml == nullptr) {
        error = "Invalid Engine document: " + path;
        return false;
    }
    result = juce::ValueTree::fromXml(*xml);
    return true;
}

SceneDocumentInfo ReadSceneInfo(const juce::ValueTree& node)
{
    return { node.getProperty("id").toString(), node.getProperty("name").toString(),
             node.getProperty("catalogAssetId").toString() };
}

GameDocumentInfo ReadGameInfo(const juce::ValueTree& node)
{
    GameDocumentInfo game;
    game.id = node.getProperty("id").toString();
    game.name = node.getProperty("name").toString();
    game.entrySceneId = node.getProperty("entrySceneId").toString();
    game.catalogAssetId = node.getProperty("catalogAssetId").toString();
    game.vr = ce::vr::ReadSettings(node.getChildWithName("GameplayPresentation"));
    if (const auto spatialNode = node.getChildWithName("Spatial"); spatialNode.isValid()) {
        game.spatial.regionSize = spatialNode.getProperty("regionSize").toString().trim();
        if (spatialNode.hasProperty("streamRadius"))
            game.spatial.streamRadius = spatialNode.getProperty("streamRadius").toString().trim();
        if (spatialNode.hasProperty("neighborhood"))
            game.spatial.neighborhood = spatialNode.getProperty("neighborhood").toString().trim();
        else if (spatialNode.hasProperty("shape"))
            game.spatial.neighborhood = spatialNode.getProperty("shape").toString().trim();
    }
    if (const auto loading = node.getChildWithName("LoadingScreen"); loading.isValid()) {
        auto& l = game.loadingScreen;
        game.hasLoadingScreen = true;
        const auto text = [&](const char* key, juce::String& out) { if (loading.hasProperty(key)) out = loading.getProperty(key).toString().trim(); };
        text("background", l.background); text("logo", l.logo); text("title", l.title); text("status", l.status); text("fit", l.fit);
        text("backdropColour", l.backdropColour); text("accentColour", l.accentColour); text("textColour", l.textColour);
        if (loading.hasProperty("enabled")) l.enabled = static_cast<bool>(loading.getProperty("enabled"));
        if (loading.hasProperty("showProgress")) l.showProgress = static_cast<bool>(loading.getProperty("showProgress"));
        if (loading.hasProperty("showPercent")) l.showPercent = static_cast<bool>(loading.getProperty("showPercent"));
        if (loading.hasProperty("logoWidth")) l.logoWidth = juce::jlimit(0.05f, 0.9f, static_cast<float>(loading.getProperty("logoWidth")));
        if (loading.hasProperty("logoTop")) l.logoTop = juce::jlimit(0.0f, 0.8f, static_cast<float>(loading.getProperty("logoTop")));
        if (loading.hasProperty("headsetTimeoutSeconds"))
            l.headsetTimeoutSeconds = juce::jlimit(1.0f, 120.0f, static_cast<float>(loading.getProperty("headsetTimeoutSeconds")));
        if (l.fit != "cover") l.fit = "contain";
    }
    game.inputMappingPackId = node.getProperty("inputMappingPackId").toString();
    game.inputMappingPackVersion = node.getProperty("inputMappingPackVersion").toString();
    game.inputMappingEntryPath = node.getProperty("inputMappingEntryPath").toString();
    game.inputMappingAssetId = node.getProperty("inputMappingAssetId").toString();
    game.inputMappingAssetVersionId = node.getProperty("inputMappingAssetVersionId").toString();
    for (const auto child : node)
        if (child.hasType("Scene")) game.scenes.add(ReadSceneInfo(child));
    if (const auto requiredPacks = node.getChildWithName("RequiredPacks"); requiredPacks.isValid())
        for (const auto packNode : requiredPacks)
            if (packNode.hasType("Pack"))
                game.requiredPacks.add({ packNode.getProperty("packId").toString(),
                                         packNode.getProperty("version").toString() });
    if (const auto playerSlots = node.getChildWithName("PlayerSlots"); playerSlots.isValid())
        for (const auto slotNode : playerSlots)
            if (slotNode.hasType("PlayerSlot"))
                game.playerSlots.add({ slotNode.getProperty("id").toString(),
                                       slotNode.getProperty("displayName").toString(),
                                       slotNode.getProperty("creatorPolicyAssetId").toString(),
                                       slotNode.getProperty("creatorPolicyVersionId").toString(),
                                       slotNode.getProperty("defaultRosterAssetId").toString(),
                                       slotNode.getProperty("defaultInstanceAssetId").toString() });
    // Older game documents predate PlayerSlots.  They still participate in
    // the same suite-wide possession contract through the standard slot.
    if (game.playerSlots.isEmpty())
        game.playerSlots.add({ "player-1", "Player 1", {}, {}, {}, {} });
    return game;
}

// A new game scene is a project-owned copy of one authored starter scene
// from the Creation Engine Pack (e.g. "DefaultScene", or one of the
// starter-content templates the New Game picker offers). C++ only reads
// and stores authored scene data.
bool CopyStarterScene(creation::assets::ProjectSession& session,
                      const GameDocumentInfo& game,
                      SceneDocumentInfo& scene,
                      const juce::String& templateSceneId,
                      juce::String& error)
{
    juce::MemoryBlock templateSceneData;
    if (! ce::assets::EngineAssetPack::readScene(templateSceneId, templateSceneData, error)) return false;

    const auto xml = juce::XmlDocument::parse(juce::String::createStringFromData(
        templateSceneData.getData(), static_cast<int>(templateSceneData.getSize())));
    if (xml == nullptr)
    {
        error = "The Djehuti Engine Pack scene \"" + templateSceneId + "\" is not valid scene data.";
        return false;
    }

    auto sceneTree = juce::ValueTree::fromXml(*xml);
    if (! sceneTree.hasType("CreationEngineScene"))
    {
        error = "The Djehuti Engine Pack scene \"" + templateSceneId + "\" has the wrong document type.";
        return false;
    }

    // Every entity a scene starts with is an instance of that scene: it gets its own instance id (the template's, if it has any,
    // would be shared by every scene made from it), and references between the template's entities follow the new ids.
    {
        std::map<juce::String, juce::String> renamed;
        auto entities = sceneTree.getChildWithName("Entities");
        for (auto entity : entities) {
            const auto fresh = juce::Uuid().toString();
            if (const auto old = entity.getProperty("instanceId").toString(); old.isNotEmpty()) renamed[old] = fresh;
            entity.setProperty("instanceId", fresh, nullptr);
        }
        const auto follow = [&renamed](juce::ValueTree node, const char* property) {
            if (const auto found = renamed.find(node.getProperty(property).toString()); found != renamed.end())
                node.setProperty(property, found->second, nullptr);
        };
        for (auto entity : entities) {
            if (auto attached = entity.getChildWithName("Attached"); attached.isValid()) follow(attached, "parent");
            if (auto joints = entity.getChildWithName("Joints"); joints.isValid())
                for (auto joint : joints) follow(joint, "other");
        }
    }

    juce::ValueTree document("CreationEngineSceneDocument");
    document.setProperty("gameId", game.id, nullptr);
    document.setProperty("sceneId", scene.id, nullptr);
    document.setProperty("sceneName", scene.name, nullptr);
    document.addChild(sceneTree, -1, nullptr);

    creation::assets::ProjectAssetService::ImportOptions options;
    options.kind = creation::assets::AssetKind::scene;
    options.displayName = scene.name;
    options.logicalPath = game.scenePath(scene.id);
    options.mediaType = "application/x-creation-engine-scene";
    options.sourceApp = "Djehuti Engine";
    options.description = "Djehuti Engine Scene";
    creation::assets::AssetDescriptor savedAsset;
    if (! creation::assets::ProjectAssetService::saveGeneratedAsset(session, ToMemory(document), options, savedAsset, error))
    {
        error = "Could not create scene from \"" + templateSceneId + "\": " + error;
        return false;
    }
    scene.catalogAssetId = savedAsset.id;
    return true;
}

// Registers `game` as a real, listable/openable/deletable Thing (see
// docs/OBJECT_MODEL.md's "Entity, Thing, Object" section) -- the payload
// itself is a small inert marker, not a real data source; games.xml (via
// saveGames) stays the sole source of truth for scenes/entrySceneId/
// requiredPacks. This asset exists purely so Content Browser has
// something real to list/open/delete for "the game."
bool RegisterGameAsset(creation::assets::ProjectSession& session, GameDocumentInfo& game, juce::String& error)
{
    juce::ValueTree marker("GameRef");
    marker.setProperty("id", game.id, nullptr);
    marker.setProperty("name", game.name, nullptr);

    creation::assets::ProjectAssetService::ImportOptions options;
    options.kind = creation::assets::AssetKind::game;
    options.displayName = game.name;
    options.logicalPath = "engine/games/" + game.id + "/game.asset.xml";
    options.mediaType = "application/x-creation-engine-game";
    options.sourceApp = "Djehuti Engine";
    options.description = "Djehuti Engine Game";
    creation::assets::AssetDescriptor savedAsset;
    if (! creation::assets::ProjectAssetService::saveGeneratedAsset(session, ToMemory(marker), options, savedAsset, error))
        return false;
    game.catalogAssetId = savedAsset.id;
    return true;
}

juce::ValueTree WriteGameInfo(const GameDocumentInfo& game)
{
    juce::ValueTree node("Game");
    node.setProperty("id", game.id, nullptr);
    node.setProperty("name", game.name, nullptr);
    node.setProperty("entrySceneId", game.entrySceneId, nullptr);
    node.setProperty("catalogAssetId", game.catalogAssetId, nullptr);
    if (game.vr.presentation!=engine::vr::Presentation::desktop) node.appendChild(ce::vr::WriteSettings(game.vr),nullptr);
    if (game.spatial.regionSize.isNotEmpty()) {
        juce::ValueTree spatialNode("Spatial");
        spatialNode.setProperty("regionSize", game.spatial.regionSize, nullptr);
        if (game.spatial.streamRadius.isNotEmpty())
            spatialNode.setProperty("streamRadius", game.spatial.streamRadius, nullptr);
        if (game.spatial.neighborhood.isNotEmpty())
            spatialNode.setProperty("neighborhood", game.spatial.neighborhood, nullptr);
        node.appendChild(spatialNode, nullptr);
    }
    if (game.hasLoadingScreen) {
        const auto& l = game.loadingScreen;
        juce::ValueTree loading("LoadingScreen");
        const auto put = [&](const char* key, const juce::var& value) { loading.setProperty(key, value, nullptr); };
        put("enabled", l.enabled); put("background", l.background); put("logo", l.logo); put("title", l.title);
        put("status", l.status); put("fit", l.fit); put("showProgress", l.showProgress); put("showPercent", l.showPercent);
        put("logoWidth", l.logoWidth); put("logoTop", l.logoTop); put("backdropColour", l.backdropColour);
        put("accentColour", l.accentColour); put("textColour", l.textColour); put("headsetTimeoutSeconds", l.headsetTimeoutSeconds);
        node.appendChild(loading, nullptr);
    }
    node.setProperty("inputMappingPackId", game.inputMappingPackId, nullptr);
    node.setProperty("inputMappingPackVersion", game.inputMappingPackVersion, nullptr);
    node.setProperty("inputMappingEntryPath", game.inputMappingEntryPath, nullptr);
    node.setProperty("inputMappingAssetId", game.inputMappingAssetId, nullptr);
    node.setProperty("inputMappingAssetVersionId", game.inputMappingAssetVersionId, nullptr);
    for (const auto& scene : game.scenes) {
        juce::ValueTree sceneNode("Scene");
        sceneNode.setProperty("id", scene.id, nullptr);
        sceneNode.setProperty("name", scene.name, nullptr);
        sceneNode.setProperty("catalogAssetId", scene.catalogAssetId, nullptr);
        node.addChild(sceneNode, -1, nullptr);
    }
    juce::ValueTree requiredPacks("RequiredPacks");
    for (const auto& pack : game.requiredPacks)
    {
        juce::ValueTree packNode("Pack");
        packNode.setProperty("packId", pack.packId, nullptr);
        packNode.setProperty("version", pack.version, nullptr);
        requiredPacks.addChild(packNode, -1, nullptr);
    }
    node.addChild(requiredPacks, -1, nullptr);
    juce::ValueTree playerSlots("PlayerSlots");
    for (const auto& slot : game.playerSlots)
    {
        juce::ValueTree slotNode("PlayerSlot");
        slotNode.setProperty("id", slot.id, nullptr);
        slotNode.setProperty("displayName", slot.displayName, nullptr);
        slotNode.setProperty("creatorPolicyAssetId", slot.creatorPolicyAssetId, nullptr);
        slotNode.setProperty("creatorPolicyVersionId", slot.creatorPolicyVersionId, nullptr);
        slotNode.setProperty("defaultRosterAssetId", slot.defaultRosterAssetId, nullptr);
        slotNode.setProperty("defaultInstanceAssetId", slot.defaultInstanceAssetId, nullptr);
        playerSlots.addChild(slotNode, -1, nullptr);
    }
    node.addChild(playerSlots, -1, nullptr);
    return node;
}

void AssignPackagedInputMapping(GameDocumentInfo& game)
{
    game.inputMappingPackId = ce::assets::EngineAssetPack::packId;
    game.inputMappingPackVersion = ce::assets::EngineAssetPack::version;
    game.inputMappingEntryPath = ce::assets::EngineAssetPack::defaultInputMappingPath();
    game.inputMappingAssetId = {};
    game.inputMappingAssetVersionId = {};
}

} // namespace

juce::String GameDocumentInfo::scenePath(const juce::String& sceneId) const
{
    return "engine/games/" + id + "/scenes/" + sceneId + ".xml";
}

juce::String GameDocumentInfo::assetRoot() const { return "engine/games/" + id + "/assets/"; }
juce::String GameDocumentInfo::codeRoot() const { return "engine/games/" + id + "/code/"; }

juce::MemoryBlock EngineGameDocumentStore::encodeGame(const GameDocumentInfo& game)
{
    return ToMemory(WriteGameInfo(game));
}
bool EngineGameDocumentStore::decodeGame(const juce::MemoryBlock& bytes,GameDocumentInfo& game,juce::String& error)
{
    const auto root=juce::ValueTree::fromXml(bytes.toString());
    if (root.hasType("Game")) {
        game=ReadGameInfo(root);
        if (game.id.isNotEmpty() && !game.scenes.isEmpty()) return true;
    }
    error="The packaged game document is invalid.";
    return false;
}

bool EngineGameDocumentStore::loadGames(creation::assets::ProjectSession& session,
                                        juce::Array<GameDocumentInfo>& games,
                                        juce::String& errorMessage)
{
    games.clear();
    if (!session.containsEntry(catalogPath)) return true;
    juce::ValueTree catalog;
    if (!ReadTree(session, catalogPath, catalog, errorMessage)) return false;
    if (!catalog.hasType("CreationEngineGames")) {
        errorMessage = "Engine game catalog has the wrong document type.";
        return false;
    }
    for (const auto child : catalog)
        if (child.hasType("Game")) games.add(ReadGameInfo(child));
    return true;
}

bool EngineGameDocumentStore::saveGames(creation::assets::ProjectSession& session,
                                        const juce::Array<GameDocumentInfo>& games,
                                        juce::String& errorMessage)
{
    juce::ValueTree catalog("CreationEngineGames");
    catalog.setProperty("formatVersion", 1, nullptr);
    for (const auto& game : games) catalog.addChild(WriteGameInfo(game), -1, nullptr);
    if (!session.writeEntry(catalogPath, ToMemory(catalog))) {
        errorMessage = "Could not save the Engine game catalog.";
        return false;
    }
    return true;
}

bool EngineGameDocumentStore::ensureInitialGame(creation::assets::ProjectSession& session,
                                                juce::Array<GameDocumentInfo>& games,
                                                juce::String& errorMessage)
{
    if (!loadGames(session, games, errorMessage)) return false;
    if (!games.isEmpty()) {
        bool migrated = false;
        for (auto& existing : games) {
            if (existing.inputMappingPackId.isEmpty() && existing.inputMappingAssetId.isEmpty()) {
                AssignPackagedInputMapping(existing);
                migrated = true;
            }
        }
        return !migrated || saveGames(session, games, errorMessage);
    }

    GameDocumentInfo game;
    game.id = NewId();
    game.name = "Game";
    game.requiredPacks.add({ ce::assets::EngineAssetPack::packId, ce::assets::EngineAssetPack::version });
    AssignPackagedInputMapping(game);
    game.playerSlots.add({ "player-1", "Player 1", {}, {}, {}, {} });
    SceneDocumentInfo scene{ NewId(), "Main" };
    game.entrySceneId = scene.id;

    if (! CopyStarterScene(session, game, scene, "DefaultScene", errorMessage)) return false;
    game.scenes.add(scene);
    if (! RegisterGameAsset(session, game, errorMessage)) return false;
    games.add(game);
    return saveGames(session, games, errorMessage);
}

bool EngineGameDocumentStore::createGame(creation::assets::ProjectSession& session,
                                         const juce::String& name,
                                         GameDocumentInfo& createdGame,
                                         SceneDocumentInfo& createdScene,
                                         juce::String& errorMessage,
                                         const juce::String& templateSceneId)
{
    juce::Array<GameDocumentInfo> games;
    if (!ensureInitialGame(session, games, errorMessage)) return false;
    createdGame.id = NewId();
    createdGame.name = name.trim().isEmpty() ? "New Game" : name.trim();
    createdGame.requiredPacks.add({ ce::assets::EngineAssetPack::packId, ce::assets::EngineAssetPack::version });
    AssignPackagedInputMapping(createdGame);
    createdGame.playerSlots.add({ "player-1", "Player 1", {}, {}, {}, {} });
    createdScene = { NewId(), "Main" };
    createdGame.entrySceneId = createdScene.id;
    if (! CopyStarterScene(session, createdGame, createdScene, templateSceneId, errorMessage)) return false;
    createdGame.scenes.add(createdScene);
    if (! RegisterGameAsset(session, createdGame, errorMessage)) return false;
    games.add(createdGame);
    return saveGames(session, games, errorMessage);
}

bool EngineGameDocumentStore::createScene(creation::assets::ProjectSession& session,
                                          GameDocumentInfo& game,
                                          const juce::String& name,
                                          SceneDocumentInfo& createdScene,
                                          juce::String& errorMessage,
                                          const juce::String& templateSceneId)
{
    createdScene = { NewId(), name.trim().isEmpty() ? "New Scene" : name.trim() };
    if (! CopyStarterScene(session, game, createdScene, templateSceneId, errorMessage)) return false;
    game.scenes.add(createdScene);
    juce::Array<GameDocumentInfo> games;
    if (!loadGames(session, games, errorMessage)) return false;
    for (auto& listedGame : games)
        if (listedGame.id == game.id) listedGame = game;
    return saveGames(session, games, errorMessage);
}

juce::ValueTree EngineGameDocumentStore::captureSceneDocument(const GameDocumentInfo& game, const SceneDocumentInfo& scene,
                                                              ce::engine::World& world)
{
    juce::ValueTree document("CreationEngineSceneDocument");
    document.setProperty("gameId", game.id, nullptr);
    document.setProperty("sceneId", scene.id, nullptr);
    document.setProperty("sceneName", scene.name, nullptr);
    {
        ce::diagnostics::RenderDiagnostics::ScopedBlock block("saveScene: serialise the world to a ValueTree", 0.0);
        document.addChild(ce::scene::EngineSceneSerializer::serializeScene(world), -1, nullptr);
    }
    return document;
}

bool EngineGameDocumentStore::saveScene(creation::assets::ProjectSession& session,
                                        const GameDocumentInfo& game,
                                        const SceneDocumentInfo& scene,
                                        ce::engine::World& world,
                                        juce::String& errorMessage)
{
    return persistSceneDocument(session, game, scene, captureSceneDocument(game, scene, world), errorMessage);
}

bool EngineGameDocumentStore::persistSceneDocument(creation::assets::ProjectSession& session, const GameDocumentInfo& game,
                                                   const SceneDocumentInfo& scene, const juce::ValueTree& document,
                                                   juce::String& errorMessage)
{
    ce::diagnostics::RenderDiagnostics::ScopedBlock encodeBlock("saveScene: encode the document", 0.0);
    const auto encoded = ToMemory(document);
    encodeBlock.Detail(juce::String(static_cast<juce::int64>(encoded.getSize())) + " bytes");

    // Same logicalPath every save -- saveGeneratedAsset reuses the existing
    // asset id and bumps its revision, so this is real version history,
    // not a rename/duplicate. scene.catalogAssetId (set once, at creation)
    // stays valid across every subsequent save.
    creation::assets::ProjectAssetService::ImportOptions options;
    options.kind = creation::assets::AssetKind::scene;
    options.displayName = scene.name;
    options.logicalPath = game.scenePath(scene.id);
    options.mediaType = "application/x-creation-engine-scene";
    options.sourceApp = "Djehuti Engine";
    options.description = "Djehuti Engine Scene";
    creation::assets::AssetDescriptor savedAsset;
    ce::diagnostics::RenderDiagnostics::ScopedBlock writeBlock("saveScene: save generated asset (compress + VFS)", 0.0);
    if (!creation::assets::ProjectAssetService::saveGeneratedAsset(session, encoded, options, savedAsset, errorMessage)) {
        errorMessage = "Could not save scene \"" + scene.name + "\": " + errorMessage;
        return false;
    }
    return true;
}

bool EngineGameDocumentStore::readSceneState(const creation::assets::ProjectSession& session,
                                             const GameDocumentInfo& game, const SceneDocumentInfo& scene,
                                             juce::ValueTree& state, juce::String& errorMessage)
{
    juce::MemoryBlock bytes;
    if (!session.readEntry(game.scenePath(scene.id),bytes)) {
        errorMessage="Could not read scene "+scene.name+".";
        return false;
    }
    return decodeScene(bytes,scene,state,errorMessage);
}

bool EngineGameDocumentStore::decodeScene(const juce::MemoryBlock& bytes,const SceneDocumentInfo& scene,
                                         juce::ValueTree& state,juce::String& errorMessage)
{
    const auto document=juce::ValueTree::fromXml(bytes.toString());
    state = document.hasType("CreationEngineSceneDocument")
        ? document.getChildWithName("CreationEngineScene") : document;
    if (state.hasType("CreationEngineScene")) return true;
    errorMessage = "Invalid scene data: " + scene.name;
    return false;
}

bool EngineGameDocumentStore::restoreSceneState(ce::engine::World& world, const SceneDocumentInfo& scene,
                                                 const juce::ValueTree& state)
{
    if (!ce::scene::EngineSceneSerializer::restoreScene(world, state)) return false;
    if (scene.id.isEmpty()) return true;

    // The Scene itself is a real Thing with its own metric (see
    // docs/OBJECT_MODEL.md's "Entity, Thing, Object" section) -- a root
    // entity every otherwise-unparented entity is positioned relative to,
    // synthesized fresh here rather than persisted (see SceneRoot's own
    // comment). restoreScene() just rebuilt the registry from scratch, so
    // every entity restored above is either genuinely parented already or
    // needs attaching to this new root.
    {
        std::lock_guard<std::mutex> lock(world.RegistryMutex());
        auto& reg = world.Registry();
        const auto root = reg.create();
        reg.emplace<ce::scene::Name>(root, ce::scene::Name{ scene.name });
        reg.emplace<ce::scene::Transform>(root, ce::scene::Transform{});
        reg.emplace<ce::scene::SceneRoot>(root, ce::scene::SceneRoot{ scene.id });

        for (auto entity : reg.storage<entt::entity>())
        {
            if (entity == root || !reg.valid(entity) || reg.all_of<ce::scene::SceneRoot>(entity)) continue;
            // "Top-level" is Parent{entt::null} (the convention every
            // existing placement call site -- ObjectFactory::instantiate
            // included -- already uses for "no real parent"), not merely
            // "no Parent component at all". A restored entity with no
            // saved parentId falls into the same bucket, since
            // EngineSceneSerializer::restoreScene never emplaces Parent
            // for one at all -- try_get below handles both shapes.
            if (const auto* parent = reg.try_get<ce::scene::Parent>(entity); parent == nullptr || parent->value == entt::null)
                reg.emplace_or_replace<ce::scene::Parent>(entity, ce::scene::Parent{ root });
        }
    }

    return true;
}

bool EngineGameDocumentStore::loadScene(creation::assets::ProjectSession& session,
                                        const GameDocumentInfo& game,
                                        const SceneDocumentInfo& scene,
                                        ce::engine::World& world,
                                        juce::String& errorMessage)
{
    juce::ValueTree sceneState;
    if (!readSceneState(session, game, scene, sceneState, errorMessage)) return false;
    if (!restoreSceneState(world, scene, sceneState)) {
        errorMessage = "Scene data could not be restored: " + scene.name;
        return false;
    }

    world.ResetTick();
    return true;
}

namespace {
// Removes every version of a registered asset -- same shape
// ContentBrowserPanel::PerformDelete already uses generically for any
// AssetKind (Source/Views/ContentBrowserPanel.cpp). "Delete" here means
// gone, not "gone except for reimport history nobody can reach anymore."
bool RemoveRegisteredAsset(creation::assets::ProjectSession& session, const juce::String& assetId, juce::String& error)
{
    if (assetId.isEmpty()) return true; // never registered (e.g. created before this feature existed) -- nothing to remove.
    bool anyFailure = false;
    for (const auto& version : session.getManifest().assetCatalog.findAllVersions(assetId)) {
        if (!session.removeEntry(version.logicalPath)) anyFailure = true;
        if (!session.removeAssetDescriptorByVersionId(version.versionId)) anyFailure = true;
    }
    if (anyFailure) error = "Could not fully remove asset \"" + assetId + "\".";
    return !anyFailure;
}
} // namespace

bool EngineGameDocumentStore::deleteScene(creation::assets::ProjectSession& session,
                                          GameDocumentInfo& game,
                                          const juce::String& sceneId,
                                          juce::String& errorMessage)
{
    if (game.scenes.size() <= 1) {
        errorMessage = "A Game must always have at least one Scene.";
        return false;
    }
    const int index = [&] {
        for (int i = 0; i < game.scenes.size(); ++i)
            if (game.scenes.getReference(i).id == sceneId) return i;
        return -1;
    }();
    if (index < 0) {
        errorMessage = "Scene not found.";
        return false;
    }

    const auto removedScene = game.scenes[index];
    RemoveRegisteredAsset(session, removedScene.catalogAssetId, errorMessage);
    session.removeEntry(game.scenePath(sceneId));
    game.scenes.remove(index);
    if (game.entrySceneId == sceneId) game.entrySceneId = game.scenes.getReference(0).id;

    juce::Array<GameDocumentInfo> games;
    if (!loadGames(session, games, errorMessage)) return false;
    for (auto& listedGame : games)
        if (listedGame.id == game.id) listedGame = game;
    if (!saveGames(session, games, errorMessage)) return false;
    return session.commit(errorMessage);
}

bool EngineGameDocumentStore::deleteGame(creation::assets::ProjectSession& session,
                                         juce::Array<GameDocumentInfo>& games,
                                         const juce::String& gameId,
                                         juce::String& errorMessage)
{
    if (games.size() <= 1) {
        errorMessage = "A project must always have at least one Game.";
        return false;
    }
    const int index = [&] {
        for (int i = 0; i < games.size(); ++i)
            if (games.getReference(i).id == gameId) return i;
        return -1;
    }();
    if (index < 0) {
        errorMessage = "Game not found.";
        return false;
    }

    auto game = games[index];
    for (const auto& scene : game.scenes) {
        RemoveRegisteredAsset(session, scene.catalogAssetId, errorMessage);
        session.removeEntry(game.scenePath(scene.id));
    }
    RemoveRegisteredAsset(session, game.catalogAssetId, errorMessage);
    games.remove(index);

    if (!saveGames(session, games, errorMessage)) return false;
    return session.commit(errorMessage);
}

bool EngineGameDocumentStore::renameGame(creation::assets::ProjectSession& session,
                                         juce::Array<GameDocumentInfo>& games,
                                         const juce::String& gameId,
                                         const juce::String& newName,
                                         juce::String& errorMessage)
{
    const auto trimmed = newName.trim();
    if (trimmed.isEmpty()) {
        errorMessage = "A Game needs a name.";
        return false;
    }
    for (auto& game : games) {
        if (game.id != gameId) continue;
        game.name = trimmed;
        if (!RegisterGameAsset(session, game, errorMessage)) return false; // same logicalPath -- bumps revision, updates displayName.
        if (!saveGames(session, games, errorMessage)) return false;
        return session.commit(errorMessage);
    }
    errorMessage = "Game not found.";
    return false;
}

bool EngineGameDocumentStore::renameScene(creation::assets::ProjectSession& session,
                                          GameDocumentInfo& game,
                                          const juce::String& sceneId,
                                          const juce::String& newName,
                                          juce::String& errorMessage)
{
    const auto trimmed = newName.trim();
    if (trimmed.isEmpty()) {
        errorMessage = "A Scene needs a name.";
        return false;
    }
    for (auto& scene : game.scenes) {
        if (scene.id != sceneId) continue;
        scene.name = trimmed;

        juce::ValueTree document;
        if (!ReadTree(session, game.scenePath(sceneId), document, errorMessage)) return false;
        document.setProperty("sceneName", trimmed, nullptr);

        creation::assets::ProjectAssetService::ImportOptions options;
        options.kind = creation::assets::AssetKind::scene;
        options.displayName = trimmed;
        options.logicalPath = game.scenePath(sceneId);
        options.mediaType = "application/x-creation-engine-scene";
        options.sourceApp = "Djehuti Engine";
        options.description = "Djehuti Engine Scene";
        creation::assets::AssetDescriptor savedAsset;
        if (!creation::assets::ProjectAssetService::saveGeneratedAsset(session, ToMemory(document), options, savedAsset, errorMessage))
            return false;

        juce::Array<GameDocumentInfo> games;
        if (!loadGames(session, games, errorMessage)) return false;
        for (auto& listedGame : games)
            if (listedGame.id == game.id) listedGame = game;
        if (!saveGames(session, games, errorMessage)) return false;
        return session.commit(errorMessage);
    }
    errorMessage = "Scene not found.";
    return false;
}
} // namespace ce::project
