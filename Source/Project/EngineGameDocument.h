#pragma once

#include <juce_core/juce_core.h>

#include <creation/assets/ProjectSession.h>

#include "engine/world.h"
#include "engine/vr_gameplay.h"
#include "Runtime/LoadingScreenSettings.h"

namespace juce { class ValueTree; }

namespace ce::project
{
struct SceneDocumentInfo
{
    juce::String id;
    juce::String name;

    // The creation::assets::AssetKind::scene manifest entry this scene is
    // registered as (see EngineGameDocumentStore::saveScene) -- what makes
    // it a real, listable/openable/deletable Thing in Content Browser, not
    // just an id/name pair. saveGeneratedAsset mints its own id on first
    // save, which is not guaranteed to equal `id` above, so it's captured
    // here rather than assumed. Empty until the scene has been saved at
    // least once.
    juce::String catalogAssetId;
};

// A game names the exact installed content pack versions it is allowed to
// resolve. This is the dependency boundary shared by editor, runtime, and
// eventual export.
struct RequiredPackInfo
{
    juce::String packId;
    juce::String version;
};

// A Game owns the policy for one controllable participant, not the character
// itself. The policy and roster are suite-wide character assets resolved by
// stable id/version through the project's VFS.
struct PlayerSlotInfo
{
    juce::String id;
    juce::String displayName;
    juce::String creatorPolicyAssetId;
    juce::String creatorPolicyVersionId;
    juce::String defaultRosterAssetId;
    juce::String defaultInstanceAssetId;
};

// Authoritative game-level spatial streaming configuration stored in engine/games.xml (<Spatial .../>).
// Empty regionSize means spatial streaming is not enabled by the game document itself.
struct SpatialConfigInfo
{
    juce::String regionSize;
    juce::String streamRadius{ "1" };
    juce::String neighborhood{ "cube" };
};

struct GameDocumentInfo
{
    juce::String id;
    juce::String name;
    juce::String entrySceneId;
    juce::Array<SceneDocumentInfo> scenes;
    juce::Array<RequiredPackInfo> requiredPacks;
    juce::Array<PlayerSlotInfo> playerSlots;
    engine::vr::GameplaySettings vr;
    SpatialConfigInfo spatial;
    ce::runtime::LoadingScreenSettings loadingScreen;
    bool hasLoadingScreen = false;   // the document carries a <LoadingScreen/> element

    // Input mappings are suite assets. A new Game pins the packaged mapping
    // it was created with; a designer edit publishes a project-owned asset
    // and replaces this reference without modifying the packaged original.
    juce::String inputMappingPackId;
    juce::String inputMappingPackVersion;
    juce::String inputMappingEntryPath;
    juce::String inputMappingAssetId;
    juce::String inputMappingAssetVersionId;

    // The creation::assets::AssetKind::game manifest entry this game is
    // registered as -- same reasoning as SceneDocumentInfo::catalogAssetId
    // above. games.xml (via saveGames) stays the sole source of truth for
    // scenes/entrySceneId/requiredPacks; this id exists only so Content
    // Browser can list/open/delete the game itself.
    juce::String catalogAssetId;

    [[nodiscard]] juce::String scenePath(const juce::String& sceneId) const;
    [[nodiscard]] juce::String assetRoot() const;
    [[nodiscard]] juce::String codeRoot() const;
};

// The only persistence boundary between an Engine game and its Suite project.
// All locations are VFS logical paths; a game never learns a machine path.
class EngineGameDocumentStore final
{
public:
    static juce::MemoryBlock encodeGame(const GameDocumentInfo&);
    static bool decodeGame(const juce::MemoryBlock&,GameDocumentInfo&,juce::String&);
    static bool decodeScene(const juce::MemoryBlock&,const SceneDocumentInfo&,juce::ValueTree&,juce::String&);
    static constexpr const char* catalogPath = "engine/games.xml";

    static bool loadGames(creation::assets::ProjectSession& session,
                          juce::Array<GameDocumentInfo>& games,
                          juce::String& errorMessage);
    static bool ensureInitialGame(creation::assets::ProjectSession& session,
                                  juce::Array<GameDocumentInfo>& games,
                                  juce::String& errorMessage);
    static bool createGame(creation::assets::ProjectSession& session,
                           const juce::String& name,
                           GameDocumentInfo& createdGame,
                           SceneDocumentInfo& createdScene,
                           juce::String& errorMessage,
                           const juce::String& templateSceneId = "DefaultScene");
    static bool createScene(creation::assets::ProjectSession& session,
                            GameDocumentInfo& game,
                            const juce::String& name,
                            SceneDocumentInfo& createdScene,
                            juce::String& errorMessage,
                            const juce::String& templateSceneId = "DefaultScene");

    // Removes a scene from `game` (in-memory and its registered asset),
    // reassigning entrySceneId if the deleted scene was the entry point.
    // Rejects deleting a game's last remaining scene -- a Game must always
    // have at least one Scene (see docs/OBJECT_MODEL.md).
    static bool deleteScene(creation::assets::ProjectSession& session,
                            GameDocumentInfo& game,
                            const juce::String& sceneId,
                            juce::String& errorMessage);

    // Removes a game (cascading deleteScene over every one of its scenes
    // first, then its own registered asset) from `games`. Rejects deleting
    // a project's last remaining game -- openActiveGame already hard-
    // assumes at least one exists.
    static bool deleteGame(creation::assets::ProjectSession& session,
                           juce::Array<GameDocumentInfo>& games,
                           const juce::String& gameId,
                           juce::String& errorMessage);

    static bool renameGame(creation::assets::ProjectSession& session,
                           juce::Array<GameDocumentInfo>& games,
                           const juce::String& gameId,
                           const juce::String& newName,
                           juce::String& errorMessage);

    static bool renameScene(creation::assets::ProjectSession& session,
                            GameDocumentInfo& game,
                            const juce::String& sceneId,
                            const juce::String& newName,
                            juce::String& errorMessage);
    // saveScene in two halves so the second can run on a worker: capture reads the live world (message thread) into an
    // independent ValueTree, persist encodes it and writes the scene asset into the session it is given.
    static juce::ValueTree captureSceneDocument(const GameDocumentInfo& game, const SceneDocumentInfo& scene, ce::engine::World& world);
    static bool persistSceneDocument(creation::assets::ProjectSession& session, const GameDocumentInfo& game,
                                     const SceneDocumentInfo& scene, const juce::ValueTree& document, juce::String& errorMessage);
    static bool saveScene(creation::assets::ProjectSession& session,
                          const GameDocumentInfo& game,
                          const SceneDocumentInfo& scene,
                          ce::engine::World& world,
                          juce::String& errorMessage);
    static bool readSceneState(const creation::assets::ProjectSession& session,
                               const GameDocumentInfo& game, const SceneDocumentInfo& scene,
                               juce::ValueTree& state, juce::String& errorMessage);
    static bool restoreSceneState(ce::engine::World& world, const SceneDocumentInfo& scene,
                                  const juce::ValueTree& state);
    static bool loadScene(creation::assets::ProjectSession& session,
                          const GameDocumentInfo& game,
                          const SceneDocumentInfo& scene,
                          ce::engine::World& world,
                          juce::String& errorMessage);
    static bool saveGames(creation::assets::ProjectSession& session,
                          const juce::Array<GameDocumentInfo>& games,
                          juce::String& errorMessage);
};
} // namespace ce::project
