#pragma once

#include <cstdint>
#include <functional>
#include <atomic>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include <array>
#include <deque>
#include <entt/entt.hpp>
#include <creation/frust/PanicGuard.h>
#include <creation/frust/PluginRuntime.h>
#include "engine/terrain_lod.h"
#include "node_system/node_library.h"
#include "Frust/DataBridge.h"
#include "Diagnostics/Profiler.h"
#include "Navigation/NavigationMesh.h"
#include "Frust/SteamBridge.h"
#include "Economy/TokenLedger.h"

namespace ce { struct Vertex; }
namespace ce::items { class ItemWorld; }

namespace ce::engine
{
class World;
}

namespace ce::input
{
class InputActionSystem;
}


namespace ce::physics
{
class PhysicsWorld;
}

namespace ce::frust
{
enum class EngineFrustEvent : std::int64_t
{
    simulationStarted = 1,
    simulationPaused = 2,
    simulationTick = 3
};

// Owns the Engine's first FRust capability boundary. New capabilities are
// registered deliberately here rather than exposing engine internals to every
// plugin by default.
class EngineFrustHost final
{
public:
    explicit EngineFrustHost(engine::World& world, bool isServer = false);
    ~EngineFrustHost();

    EngineFrustHost(const EngineFrustHost&) = delete;
    EngineFrustHost& operator=(const EngineFrustHost&) = delete;

    bool load(const std::string& pluginPath, std::string& error);
    bool loadBundled(std::string& error);
    bool loadObjectBehavior(const std::string& podId, const std::string& pluginPath, std::string& error);
    using ReadModule = std::function<bool(const std::string&, std::string&)>;
    bool loadObjectBehaviorSource(const std::string& podId, const std::string& source,
                                  const ReadModule& readModule, std::string& error);
    // A game plugin (Plugins/GamePlugins.h): a module loaded beside the object behaviors that receives every gameplay event, the
    // simulation tick, and its own lifecycle hooks. Plugins load in the order given and unload with the behaviors.
    bool loadGamePlugin(const std::string& name, const std::string& source, const ReadModule& readModule, std::string& error);
    static bool cacheGamePlugin(const std::string& name, const std::string& source,
                                const ReadModule& readModule, std::string& error);
    [[nodiscard]] const std::vector<std::string>& gamePlugins() const noexcept { return gamePlugins_; }
    // Live patching (docs/LIVE_PATCHING.md). A loaded behavior or game plugin is replaced by a new build of its source while
    // the world runs: the new build is compiled and loaded beside the old one first, so a source that does not compile leaves
    // the running module untouched (failed, with the compiler's message). Only then is the old build unloaded (its on_unload
    // runs, its game jobs are released) and the new one takes its place in every hook. Entity state (components, ObjectState)
    // is the world's and carries over; the module's own globals start fresh, and an optional on_reload(tick) hook (per object
    // for a behavior, once for a plugin) lets the new build rebuild them. Lifecycle hooks already run (on_spawn, on_begin_play)
    // are not run again. unchanged: the source and every sibling module it reads are the same as the running build's.
    enum class PatchOutcome { unchanged, patched, failed, notLoaded };
    PatchOutcome patchObjectBehaviorSource(const std::string& podId, const std::string& source, const ReadModule& readModule,
                                           std::int64_t tick, std::string& error);
    PatchOutcome patchGamePlugin(const std::string& name, const std::string& source, const ReadModule& readModule,
                                 std::int64_t tick, std::string& error);
    // A game plugin taken out of the running game (a patch that no longer lists it).
    void unloadGamePlugin(const std::string& name);
    [[nodiscard]] std::uint64_t patchCount() const noexcept { return patchCount_; }

    // Profiling and tracing (docs/PROFILER.md). Each hook call's time is charged to "FRust <module>" in `profiler`.
    void setProfiler(diagnostics::Profiler* profiler) noexcept { profiler_ = profiler; }
    // This world's navigation mesh (docs/NAVIGATION.md): built from static collision by engine_nav_build or the first query,
    // dropped when the level is released.
    [[nodiscard]] navigation::NavigationMesh& navigation() noexcept { return navigation_; }
    [[nodiscard]] const navigation::NavigationMesh& navigation() const noexcept { return navigation_; }
    // Graph trace (O-8-c): every call a script makes that changes the world or emits something is recorded with the
    // module, hook, entity and tick it came from, and for a graph Pod the node(s) that make that call (setModuleNodes).
    struct TracedEffect {
        std::int64_t tick = 0, entity = -1;
        std::string module, hook, function, detail;
        std::vector<std::pair<std::int64_t, std::string>> nodes;   // node id, display name (several when the call is ambiguous)
        std::uint64_t sequence = 0;
    };
    // For a behaviour Pod built from a graph: which nodes call each host function (from its graph's host-extern nodes).
    void setModuleNodes(const std::string& podId, std::map<std::string, std::vector<std::pair<std::int64_t, std::string>>> nodes);
    // The newest effects first, at most `limit`, matching a function substring and an entity (-1: any).
    [[nodiscard]] std::vector<TracedEffect> recentEffects(std::size_t limit, const std::string& function = {}, std::int64_t entity = -1) const;
    [[nodiscard]] std::uint64_t effectCount() const noexcept { return effectSequence_.load(std::memory_order_relaxed); }
    // Called by the traced host functions (EngineFrustHost.cpp) with the function name and its arguments as text.
    static void RecordHostEffect(const char* function, std::string detail);
    std::int64_t dispatch(EngineFrustEvent event, std::int64_t argument = 0);
    void prepareLevel(std::int64_t tick);
    void releaseLevel(std::int64_t tick);
    void unloadObjectBehaviors();
    [[nodiscard]] std::vector<std::string> behaviorIds() const;
    // A FRust panic ends only the offending invocation (see creation/frust/PanicGuard.h). The module that panicked is
    // unloaded, so its later hooks do nothing, and the fault is recorded here as "module: message".
    [[nodiscard]] const std::vector<std::string>& moduleFaults() const noexcept { return moduleFaults_; }
    void beginPlay(std::int64_t tick);
    void prePhysicsTick(std::int64_t tick);
    void postPhysicsTick(std::int64_t tick);
    // Compatibility entry point for callers that do not own a split physics
    // phase yet. New runtime hosts call prePhysicsTick/postPhysicsTick.
    void tick(std::int64_t tick);
    void endPlay(std::int64_t tick);
    // Server-placed impact marks (copies of a scene Decal used as a template), kept here so a player who joins later is sent
    // the marks that are still showing. Returns the mark's id, or 0 when it could not be sent (no event bindings).
    std::int64_t placeImpactMark(const std::string& decal, const std::array<float, 3>& point, const std::array<float, 3>& normal, float size);
    bool clearImpactMarks();
    [[nodiscard]] std::size_t impactMarkCount() const noexcept { return impactMarks_.size(); }
    void notifyObjectDestroyed(entt::entity entity, std::int64_t tick);

    // Game and scene references cross the FRust boundary as UTF-8 names/IDs,
    // never as encoded numeric tokens. The owner of the running game resolves
    // them against its current scene catalog.
    void setSceneTransitionRequestHandler(std::function<void(const std::string&)> handler);
    void setActiveGameIdProvider(std::function<std::string()> provider);
    void setActiveSceneIdProvider(std::function<std::string()> provider);
    // Backs core.asset.exists (Phase 8 of the Node/Behavior Graph
    // Foundations plan) -- the host doesn't own ProjectSession/
    // AssetCatalog directly (MainComponent does), same provider-callback
    // pattern as the two providers just above, not a new convention.
    void setAssetExistsProvider(std::function<bool(const std::string&)> provider);
    // The running game's content documents (content/<name> under its code root); empty where no game runs.
    void setContentTextProvider(std::function<bool(const std::string&, std::string&)> provider);
    // engine_text_lookup(key, language): the game string table (localization/strings.json) text for a key; language "" = the table default.
    void setTextLookupProvider(std::function<bool(const std::string&, const std::string&, std::string&)> provider);
    // Game-defined session starting parameters, a JSON object as text, behind engine_session_*. Supplied by whoever starts the
    // session (start-local, a hosted or dedicated server's --session-params); the Engine does not interpret them.
    // Returns false (and keeps no parameters) when the text is not a JSON object or exceeds 64 KiB.
    bool setSessionParameters(const std::string& jsonObject);
    [[nodiscard]] const std::string& sessionParameters() const noexcept { return sessionParameters_; }
    // Input Binding System plan -- backs the Domain::Input query nodes
    // (core.input.isActionActive et al.). Raw pointer, not a std::function
    // provider like the callbacks above: InputActionSystem lives for the
    // whole session on MainComponent, same direct-access shape
    // nodeLibraries() below already uses, no indirection to hide.
    void setInputActionSystem(input::InputActionSystem* system) noexcept { inputActionSystem_ = system; }
    // Jolt vendoring plan (Decision 5) -- backs the Domain::Core physics
    // config/action/query nodes below. Raw pointer, same lifetime shape as
    // inputActionSystem_ above: PhysicsWorld lives for the whole session on
    // MainComponent, not owned by this host.
    void setPhysicsWorld(physics::PhysicsWorld* physics) noexcept { physicsWorld_ = physics; }
    // Input Combo Events plan -- re-derives the "input-combos" node
    // library (one Domain::Event marker per name) via
    // NodeLibraryRegistry::ReplaceLibrary, so a newly added/renamed/
    // removed combo is a placeable Schematic node the next time a Pod
    // editor is opened. Called whenever the active Game's combo list
    // changes (MainComponent's game-load call sites, InputBindingsPanel
    // after a save).
    struct SpatialBindings {
        std::function<std::string(double, double, double)> address;
        std::function<std::string(const std::string&)> membership;
        // (name, x, y, z, behavior, id): `id` empty lets the engine choose one; otherwise it is used as given (see keyedId).
        std::function<std::string(const std::string&, double, double, double, const std::string&, const std::string&)> create;
        std::function<bool(const std::string&)> destroy;
        std::function<bool(const std::string&, double, double, double)> transform;
        std::function<bool(const std::string&, std::int64_t, const std::string&)> begin;
        std::function<bool(const Vertex&)> vertex;
        std::function<bool(std::int64_t)> index;
        std::function<bool(bool)> finish;
        std::function<bool(const std::string&, bool)> remove;
        // Volumetric chunk: (entity, material, field samples, per-sample material ids, cells per axis, spacing, origin, seams).
        std::function<bool(const std::string&, const std::string&, std::vector<float>&&, std::vector<std::uint16_t>&&,
                           std::array<int, 3>, double, std::array<double, 3>, const engine::LodSeams&)> fieldMesh;
        // Whole-mesh submission: validates, copies and installs the vertices and triangle indices in one call.
        std::function<bool(const std::string&, std::int64_t, const std::string&, std::vector<Vertex>&&, std::vector<std::uint32_t>&&)> submit;
        // (entity, flag): the entity's generated geometry is rebuilt by the game from its own state instead of being saved.
        std::function<bool(const std::string&, bool)> reconstructible;
        // (entity, flag): visual surface is reconstructed deterministically on clients (omitted from replication packets).
        std::function<bool(const std::string&, bool)> clientReconstructed;
    };
    void setSpatialBindings(SpatialBindings bindings) { spatial_ = std::move(bindings); }

    // Background jobs for game pods (engine_job_submit). A job runs one function of the submitting pod, `pub fn f(job: i64)
    // -> i64`, on a worker thread. There it can read its input (engine_job_input*), write its outputs (engine_job_output_*)
    // and use the deterministic math functions; every other host function refuses (it has no world to act on), so a job
    // is a pure function of its input and the pod's code. Its result is delivered on the simulation thread, in submission
    // order, to the pod's on_job_done hook, which reads it with engine_job_done_* / engine_job_read_* or meshes it
    // directly (engine_job_field_mesh). `submit` hands the work to the session's scheduler: `run` on a worker, then
    // `deliver` on the simulation thread.
    struct JobBindings {
        std::function<bool(std::function<void()> run, std::function<void()> deliver)> submit;
    };
    struct JobLimits { std::size_t perModule = 32, total = 128; std::int64_t inputElements = 4096; };
    struct JobStats { std::uint64_t submitted = 0, delivered = 0, refused = 0, faulted = 0, cancelled = 0; std::size_t outstanding = 0; };
    void setJobBindings(JobBindings bindings, JobLimits limits = {}) { jobs_ = std::move(bindings); jobLimits_ = limits; }
    [[nodiscard]] JobStats jobStats() const;
    // Cancels every queued game job and waits for running ones (a session stopping).
    void cancelGameJobs() { releaseModuleJobs({}); }

    // Runtime objects: creating an instance of an authored object definition (its model, material, collider, behaviors and parts).
    // Destroying uses the runtime-entity destroy binding above, which takes the parts of the object with it.
    struct ObjectBindings {
        std::function<std::string(const std::string&, double, double, double)> spawn;
        std::function<std::vector<std::string>()> definitions; // the ids of every authored definition that can be spawned
    };
    // Players (Order 005, Phase 2). Keyed arrays written while "acting as" a player are that player's private state; a key
    // starting with "my_" is also replicated to that player alone.
    struct PlayerBindings {
        std::function<bool(const std::string&)> scope;                 // act as this player until the request ends ("" = the world)
        std::function<std::vector<std::string>()> list;                // every known player id
        std::function<std::int64_t(const std::string&)> entity;        // a player's body, or -1
        std::function<bool(const std::string&)> online;
        std::function<bool(const std::string&, double, double, double)> place; // stand a player's body at these feet, if clear
        // Implausible-behaviour hook: raise an incident (kind, weight 0..1000, detail) against a player, read a player's
        // suspicion score, and remove a remote player with a reason. The session owns scoring, decay and removal.
        std::function<bool(const std::string&, const std::string&, std::int64_t, const std::string&)> flag;
        std::function<std::int64_t(const std::string&)> suspicion;
        std::function<bool(const std::string&, const std::string&)> remove;
        // A connected player's server permissions (1 architect, 2 administrator, 4 moderator); 0 when not connected.
        std::function<std::int64_t(const std::string&)> permissions;
    };
    void setPlayerBindings(PlayerBindings bindings) { players_ = std::move(bindings); }
    void setObjectBindings(ObjectBindings bindings) { objects_ = std::move(bindings); }

    // Client presentation (Order 005, Phase 3): what a client plugin can see and make. It reads what the server already replicates
    // and creates decorative objects that exist only on this client; nothing here reaches the authoritative world.
    struct ClientBindings {
        std::function<std::int64_t(const std::string&)> appLength;                  // elements of a replicated value (1 for a scalar, -1 if absent)
        std::function<double(const std::string&, std::int64_t)> appValue;            // element i of a replicated value (as f64)
        std::function<std::int64_t(const std::string&, std::int64_t)> appInt;        // element i of a replicated scalar or i64 array (lossless i64)
        std::function<std::string(const std::string&)> appText;                      // replicated UTF-8 string value (empty if absent)
        std::function<std::int64_t(const std::string&, double, double, double)> decorSpawn; // a local decorative object, or -1
        std::function<bool(std::int64_t, double, double, double)> decorMove;
        std::function<bool(std::int64_t)> decorDestroy;
        std::function<std::int64_t()> decorCount;
        std::function<double(std::int64_t)> playerPosition;                          // axis 0..2 of this client's own player
        std::function<bool(const std::string&, double)> environment;                 // the outdoors: time_of_day, fog_density, overcast, enabled
        // Runtime audio (Phase 6): positioned voices heard from the player's own camera, on buses the game can turn up or down.
        std::function<std::int64_t(const std::string&, double, double, double)> audioPlay; // a voice for a game clip, or -1
        std::function<bool(std::int64_t)> audioStop;
        std::function<bool(std::int64_t, double, double, double)> audioMove;
        std::function<bool(std::int64_t, const std::string&, double)> audioSet;     // gain, pitch, loop, spatial, min_distance, max_distance, bus
        std::function<bool(const std::string&, double)> audioBus;                   // master, sfx, music, ambient, ui
        std::function<std::int64_t()> audioVoices;
        // Cinematic sequences (Phase 8): presentation-only direction of client objects and the camera.
        std::function<bool(const std::string&, std::int64_t)> sequencePlay;  // name, end policy (0 hold, 1 restore, 2 loop)
        std::function<bool()> sequenceStop;
        std::function<bool()> sequencePlaying;
        std::function<std::string()> sequencePoll;                            // next event the sequence raised, or ""
        // Asks the host to take this player out of the game (an in-world Exit). False when the host cannot.
        std::function<bool()> leaveGame;
        // A haptic pulse on this player's VR controllers: hand 0 left, 1 right, -1 both; amplitude 0..1. False without a headset.
        std::function<bool(std::int64_t, double, double)> haptic;
        // Runtime textures (docs/RUNTIME_TEXTURES.md), sampled as runtime:<name>: linear RGBA pixels the game computed
        // (width, height, values, data), or an Image Graph asset evaluated with params (name, graph, output). `textureParam`
        // stages a param for the next graph request of that name; `textureGenerated` counts finished images (-1 failed).
        std::function<bool(const std::string&, std::int64_t, std::int64_t, std::vector<float>, bool)> texturePixels;
        std::function<bool(const std::string&, const std::string&, double)> textureParam;
        std::function<bool(const std::string&, const std::string&, const std::string&)> textureGraph;
        std::function<std::int64_t(const std::string&)> textureGenerated;
        // Environmental volumes (docs/ENVIRONMENT_VOLUMES.md) made and changed at run time by name, or an authored one
        // overridden by its entity name; `volumeInside` is 1 while this player's listener is in the volume.
        std::function<bool(const std::string&, const std::string&, double)> volumeSet;
        std::function<bool(const std::string&)> volumeRemove;
        std::function<std::int64_t(const std::string&)> volumeInside;
        // Client-local visual-only volumetric terrain meshing (server retains full physics & simulation authority).
        std::function<bool(const std::string&, const std::string&, std::vector<float>&&, std::vector<std::uint16_t>&&,
                           std::array<int, 3>, double, std::array<double, 3>, const engine::LodSeams&)> fieldMesh;
        std::function<bool(const std::string&)> fieldRemove;
        std::function<std::int64_t()> fieldCount;
        // Sandboxed persistent client region cache (key -> i64 array on disk under client cache root).
        std::function<bool(const std::string&, const std::vector<std::int64_t>&)> cacheWrite;
        std::function<std::int64_t(const std::string&, std::int64_t*, std::int64_t)> cacheRead;
        std::function<bool(const std::string&)> cacheDelete;
    };
    void setClientBindings(ClientBindings bindings) { client_ = std::move(bindings); }
    // Delivers a hook ("on_client_frame", "on_client_baseline"...) to every loaded plugin that defines it.
    void pluginEvent(const char* hook, std::int64_t tick) { callPluginHook(hook, -1, tick); }

    // Spatial bodies and absolute positions. A body is a place with its own gravity that surface frames stand on; the game defines
    // them (centre, extent, surface gravity), and defines them before the content that stands on them.
    struct ZoneBindings {
        std::function<bool(std::int64_t, double, double, double, double, double)> defineBody;
        std::function<std::int64_t(double, double, double)> bodyAt;
        std::function<double(const std::string&, std::int64_t)> entityPosition;
    };
    void setZoneBindings(ZoneBindings bindings) { zones_ = std::move(bindings); }
    // The editor's terrain tool (Source/Terrain), when one is open: a script edits and queries the authored terrain through
    // the same validated edit path the brush uses. A host with no terrain tool (the Server, the Player) leaves these unset and
    // the functions refuse.
    struct TerrainBindings {
        std::function<bool(std::int64_t op, double x, double y, double z, double radius, double strength, std::int64_t material)> edit;
        std::function<double(double ox, double oy, double oz, double dx, double dy, double dz, double maxDistance)> raycast; // distance, or -1
        std::function<double(double x, double z)> height; // surface height, or terrainNoHeight
        // Makes the authored terrain asset `name` the one the other functions work on (the runtime: from the game's assets);
        // chunks rebuilt by an edit wear the material graph asset `material`.
        std::function<bool(const std::string& name, const std::string& material)> load;
    };
    static constexpr double terrainNoHeight = -1.0e30;
    void setTerrainBindings(TerrainBindings bindings) { terrain_ = std::move(bindings); }

    // Vegetation copies (docs/VEGETATION.md): an authoritative host (Server, local authority) answers; any other leaves these
    // unset and the functions report -1 / refuse. `entity` is the Vegetation entity's instance id and `index` the copy's number.
    struct VegetationBindings {
        std::function<std::int64_t(const std::string& entity)> count;   // copies in the scatter, or -1 when unknown
        std::function<std::int64_t(const std::string& entity, double x, double y, double z, double radius)> nearest;   // nearest intact copy within radius of the point (simulation frame), or -1
        std::function<double(const std::string& entity, std::int64_t index, std::int64_t what)> position;   // what: 0 x, 1 y, 2 z (simulation frame), 3 yaw (radians), 4 scale; NaN when unknown
        std::function<std::int64_t(const std::string& entity, std::int64_t index)> state;   // 0 intact, 1..255 the game's state, -1 unknown copy
        std::function<std::int64_t(const std::string& entity, std::int64_t index, std::int64_t state)> setState;   // 1 changed, 0 already so, -1 refused
        std::function<std::int64_t(const std::string& entity)> modified;   // copies not intact, or -1
    };
    void setVegetationBindings(VegetationBindings bindings) { vegetation_ = std::move(bindings); }

    struct GameplayBindings {
        std::function<std::string()> world, player, request, target;
        std::function<std::int64_t(const std::string&)> read;
        std::function<bool(const std::string&, std::int64_t, bool)> write;
        std::function<bool(const std::string&, const std::string&)> submit;
    };
    void setGameplayBindings(GameplayBindings bindings) { gameplay_ = std::move(bindings); }

    // Keyed typed arrays (engine_gameplay_write_floats and friends). `kind` is 0 for f32, 1 for i64; elements travel as
    // raw little-endian bytes. The session owns scoping (world or current player), limits, persistence and replication.
    struct KeyedBindings {
        // Stores (or, with `publish`, replicates to clients without storing) an array; false when a limit or the scope refuses it.
        std::function<bool(const std::string& key, std::int64_t kind, std::vector<std::uint8_t>&& bytes, bool publish)> write;
        // Copies up to `capacity` elements into `out`; returns the stored element count, or -1 when absent or of another kind.
        std::function<std::int64_t(const std::string& key, std::int64_t kind, std::uint8_t* out, std::int64_t capacity)> read;
        // Stored element count, or -1 when absent.
        std::function<std::int64_t(const std::string& key)> length;
        std::function<bool(const std::string& key)> erase;
    };
    void setKeyedBindings(KeyedBindings bindings) { keyed_ = std::move(bindings); }
    struct ItemBindings {
        items::ItemWorld* world = nullptr;
        // Lets a player see (open) or stop seeing a container that is not their own, such as a chest they stand at.
        std::function<bool(const std::string& player, const std::string& container, bool open)> access;
    };
    void setItemBindings(ItemBindings bindings) { items_ = std::move(bindings); }
    [[nodiscard]] items::ItemWorld* ItemWorldBinding() const noexcept { return items_.world; }
    // engine_ledger_* / engine_currency_*: the integer token ledger (docs/TOKEN_LEDGER.md). Server-only: the world session
    // binds its ledger; without a binding every function reports failure (-1, false or "").
    struct LedgerBindings {
        economy::TokenLedger* ledger = nullptr;
        economy::CurrencyBook* currencies = nullptr;
        // Lets a player see (open) or stop seeing an account that is not their own.
        std::function<bool(const std::string& player, const std::string& account, bool open)> access;
    };
    void setLedgerBindings(LedgerBindings bindings) { ledgerBindings_ = std::move(bindings); }
    [[nodiscard]] const LedgerBindings& LedgerBinding() const noexcept { return ledgerBindings_; }
    // Text returned to a script stays valid until the outermost callback returns ("" outside a callback).
    static const char* ReturnCallbackText(std::string text);
    // Transient server-to-client events (engine_gameplay_event_*): a server plugin names an event, adds typed values to it (the
    // kinds of a request's arguments) and sends it to every player, one player, or the players near a point. The session
    // validates and delivers it once, reliably and in order; it is not stored, persisted or replayed after a resynchronisation.
    // `kind` is 0 integer, 1 number, 2 boolean, 3 text, 4 f32 array, 5 i64 array; arrays travel as raw little-endian bytes.
    struct EventBindings {
        std::function<bool(const std::string& name)> begin;
        std::function<bool(std::int64_t kind, std::int64_t integer, double number, const std::string& text, std::vector<std::uint8_t>&& bytes)> add;
        std::function<bool(const std::string& audience)> send;                 // "" every player, else one player id
        std::function<bool(double x, double y, double z, double radius)> sendNear;
    };
    void setEventBindings(EventBindings bindings) { events_ = std::move(bindings); }
    // On a client: the name of the event an on_client_event hook is handling (engine_client_event_name). Its values are read
    // with engine_client_event_arg_*, served by the argument bindings the client sets for the duration of the hook.
    void setClientEventName(std::function<std::string()> name) { clientEventName_ = std::move(name); }
    // Game-defined databases (engine_data_*). Installed on the authority side only; without one every call fails with
    // "unsupported" and scripts see empty results.
    void setDataBridge(std::shared_ptr<DataBridge> bridge) { data_ = std::move(bridge); }
    void setSteamBridge(std::shared_ptr<SteamBridge> bridge) { steam_ = std::move(bridge); }
    // The typed arguments of the request being handled (engine_gameplay_arg_*). The session validated structure and size;
    // `kind` is 0 integer, 1 number, 2 boolean, 3 text, 4 f32 array, 5 i64 array, or -1 for an index out of range.
    struct ArgumentBindings {
        std::function<std::int64_t()> count;
        std::function<std::int64_t(std::int64_t index)> kind;
        std::function<std::int64_t(std::int64_t index)> integer;
        std::function<double(std::int64_t index)> number;
        std::function<bool(std::int64_t index)> boolean;
        std::function<std::string(std::int64_t index)> text;
        // Text bytes or array elements; -1 for a scalar.
        std::function<std::int64_t(std::int64_t index)> length;
        // Copies up to `capacity` elements of an array argument of `kind` (4 or 5); returns its element count, or -1.
        std::function<std::int64_t(std::int64_t index, std::int64_t kind, std::uint8_t* out, std::int64_t capacity)> read;
    };
    void setArgumentBindings(ArgumentBindings bindings) { arguments_ = std::move(bindings); }
    void gameplayEvent(std::int64_t entity, const char* hook, std::int64_t tick);

    bool RefreshComboEventNodes(const std::vector<std::string>& comboNames, std::string& error);
    [[nodiscard]] bool isLoaded() const noexcept;
    [[nodiscard]] bool isServer() const noexcept { return serverMode || static_cast<bool>(gameplay_.world); }
    [[nodiscard]] bool isObjectBehaviorLoaded(const std::string& podId) const noexcept;
    [[nodiscard]] const node_system::NodeLibraryRegistry& nodeLibraries() const noexcept { return nodeLibraries_; }

private:
    static const char* gameplayWorld();
    static const char* gameplayPlayer();
    static const char* gameplayRequest();
    static const char* gameplayTarget();
    static const char* gameplayText(std::size_t field);
    static std::int64_t gameplayRead(const char* key);
    static bool gameplayWrite(const char* key, std::int64_t value);
    static bool gameplayPublish(const char* key, std::int64_t value);
    static bool gameplaySubmit(const char* name, const char* target);
    // Keyed arrays. Writes take a Vector<f32> / Vector<i64>; reads fill the caller's Array<T, N> (`count` is its length) and
    // return the stored element count, so a caller sizes its Array with engine_gameplay_length first.
    static bool keyedWriteFloats(const char* key, const void* values);
    static bool keyedWriteInts(const char* key, const void* values);
    static bool keyedWriteText(const char* key, const char* value);
    static bool keyedPublishFloats(const char* key, const void* values);
    static bool keyedPublishInts(const char* key, const void* values);
    static bool keyedPublishText(const char* key, const char* value);
    static std::int64_t keyedReadFloats(const char* key, void* destination, std::int64_t count);
    static std::int64_t keyedReadInts(const char* key, void* destination, std::int64_t count);
    static const char* keyedReadText(const char* key);
    static std::int64_t textByte(const char* value, std::int64_t index);
    // Read-only JSON queries for game code (docs/FRUST_PLUGIN_CAPABILITIES.md, "JSON"). `path` is dot-separated; a
    // numeric segment indexes an array; an empty path is the whole value.
    static const char* jsonText(const char* json, const char* path);
    static double jsonNumber(const char* json, const char* path);
    static std::int64_t jsonCount(const char* json, const char* path);
    static const char* jsonKey(const char* json, const char* path, std::int64_t index);
    static bool jsonHas(const char* json, const char* path);
    static const char* keepCallbackText(std::string text);
    static std::int64_t keyedLength(const char* key);
    static bool keyedErase(const char* key);
    // engine_data_*: see Frust/DataBridge.h. Registered by registerDataFunctions().
    void registerDataFunctions();
    // engine_steam_*: Steamworks through steam::Runtime (Steam/SteamRuntime.h).
    void registerSteamFunctions();
    // engine_nav_*: navigation mesh and pathfinding (docs/NAVIGATION.md).
    void registerNavigationFunctions();
    static bool navigationBuild();
    // engine_gameplay_event_* (server) and engine_client_event_* (client).
    void registerEventFunctions();
    // engine_item_*: generic items and inventories (docs/ITEMS_AND_INVENTORY.md). The server's world session binds its item
    // world and container access; without a binding every function reports failure (0, -1, false or "").
    void registerItemFunctions();
    void registerLedgerFunctions();
    static std::int64_t ledgerOpen(const char* account, const char* owner);
    static std::int64_t ledgerClose(const char* account);
    static std::int64_t ledgerFreeze(const char* account, bool frozen);
    static bool ledgerExists(const char* account);
    static std::int64_t ledgerBalance(const char* account);
    static const char* ledgerOwner(const char* account);
    static const char* ledgerAccountsOf(const char* owner);
    static std::int64_t ledgerTransfer(const char* from, const char* to, std::int64_t amount, const char* transaction, const char* reason);
    static std::int64_t ledgerTransferJson(const char* legsJson, const char* transaction, const char* reason);
    static std::int64_t ledgerMint(const char* to, std::int64_t amount, const char* transaction, const char* reason);
    static std::int64_t ledgerBurn(const char* from, std::int64_t amount, const char* transaction, const char* reason);
    static bool ledgerReplayed();
    static std::int64_t ledgerMinted();
    static std::int64_t ledgerBurned();
    static std::int64_t ledgerSupply();
    static bool ledgerAudit();
    static bool ledgerConsistent();
    static const char* ledgerJournal(std::int64_t count);
    static bool ledgerAccess(const char* player, const char* account, bool open);
    static const char* ledgerLastError();
    static bool currencyDefine(const char* json);
    static const char* currencyFormat(const char* currency, std::int64_t tokens);
    static const char* currencyFormatDecimal(const char* currency, std::int64_t tokens);
    static std::int64_t currencyParse(const char* currency, const char* text);
    static std::int64_t currencyParseDecimal(const char* currency, const char* text);
    static const char* currencyBreak(const char* currency, std::int64_t tokens);
    static bool itemDefine(const char* json);
    static bool itemSocketDefine(const char* json);
    static const char* itemHandSlot(const char* container, std::int64_t hand);
    static bool itemContainerAttach(const char* entityInstanceId, const char* specJson);
    static bool itemContainerDetach(const char* entityInstanceId);
    static const char* itemEntityContainer(const char* entityInstanceId);
    static const char* itemInside(std::int64_t item);
    static std::int64_t itemCreate(const char* definition, std::int64_t quantity, const char* container, const char* slot);
    static std::int64_t itemMove(std::int64_t item, std::int64_t quantity, const char* container, const char* slot);
    static bool itemCanMove(std::int64_t item, std::int64_t quantity, const char* container, const char* slot);
    static bool itemDestroy(std::int64_t item);
    static const char* itemDrop(std::int64_t item, double x, double y, double z);
    static std::int64_t itemPickUp(std::int64_t item, const char* container, const char* slot);
    static std::int64_t itemQuantity(std::int64_t item);
    static bool itemSetQuantity(std::int64_t item, std::int64_t quantity);
    static const char* itemDefinition(std::int64_t item);
    static const char* itemContainer(std::int64_t item);
    static const char* itemSlot(std::int64_t item);
    static std::int64_t itemState(std::int64_t item);
    static double itemCondition(std::int64_t item);
    static bool itemSetCondition(std::int64_t item, double condition);
    static double itemPropertyNumber(std::int64_t item, const char* name);
    static const char* itemPropertyJson(std::int64_t item, const char* name);
    static bool itemSetPropertyJson(std::int64_t item, const char* name, const char* json);
    static const char* itemDefinitionJson(const char* definition);
    static std::int64_t itemContentsCount(const char* container);
    static std::int64_t itemContentsAt(const char* container, std::int64_t index);
    static std::int64_t itemInSlot(const char* container, const char* slot);
    static std::int64_t itemCount(const char* container, const char* definition, bool nested);
    static double itemMass(std::int64_t item);
    static double itemContentsMass(const char* container);
    static bool itemAccess(const char* player, const char* container, bool open);
    static const char* itemLastError();
    // Request arguments. Reads outside the request, out of range, or of the wrong kind return 0 / false / "" / -1.
    static std::int64_t argumentCount();
    static std::int64_t argumentKind(std::int64_t index);
    static std::int64_t argumentInteger(std::int64_t index);
    static double argumentNumber(std::int64_t index);
    static bool argumentBoolean(std::int64_t index);
    static const char* argumentText(std::int64_t index);
    static std::int64_t argumentLength(std::int64_t index);
    static std::int64_t argumentReadFloats(std::int64_t index, void* destination, std::int64_t count);
    static std::int64_t argumentReadInts(std::int64_t index, void* destination, std::int64_t count);
    // Session starting parameters (engine_session_*).
    static const char* sessionParametersText();
    static const char* sessionParameter(const char* key);
    static bool sessionHasParameter(const char* key);
    static const char* regionAt(double x, double y, double z);
    static const char* entityRegion(const char* id);
    static const char* createRuntimeEntity(const char* name, double x, double y, double z, const char* behavior);
    // Integer-keyed runtime entities (engine_runtime_keyed_id, engine_runtime_entity_create_keyed). The id of the entity a
    // game addresses by (name, key) is "<name>.<key>", made by the engine, so a server can keep a table of its entities by
    // integer (a chunk index, a slot) and find any of them again, after eviction or a restart, without building text.
    [[nodiscard]] static std::string keyedId(const char* name, std::int64_t key);
    static const char* runtimeKeyedId(const char* name, std::int64_t key);
    static const char* createKeyedRuntimeEntity(const char* name, std::int64_t key, double x, double y, double z, const char* behavior);
    static bool destroyRuntimeEntity(const char* id);
    static bool setRuntimeReconstructible(const char* id, bool reconstructible);
    static bool setRuntimeClientReconstructed(const char* id, bool clientReconstructed);
    // The key of an id made by engine_runtime_entity_create_keyed ("<name>.<key>"), or -1.
    static std::int64_t runtimeEntityKey(const char* id);
    static bool moveRuntimeEntity(const char* id, double x, double y, double z);
    static bool defineBody(std::int64_t id, double x, double y, double z, double extent, double gravity);
    static std::int64_t bodyAt(double x, double y, double z);
    static double entityPosition(const char* id, std::int64_t axis);
    static bool geometryBegin(const char* id, std::int64_t kind, const char* material);
    static bool geometryVertex(double x, double y, double z, double nx, double ny, double nz, double u, double v);
    static bool geometryIndex(std::int64_t index);
    static bool geometryFinish(bool commit);
    static bool geometryRemove(const char* id, bool collision);
    // Bulk path: `vertices` is a Vector<f32> of interleaved position(3) normal(3) uv(2); `indices` is a Vector<i64>.
    static bool geometrySubmit(const char* id, std::int64_t kind, const char* material, const void* vertices, const void* indices);
    // As geometrySubmit, plus `blends`: a Vector<f32> of 8 floats per vertex, four texture-layer ids then their four weights
    // (weights sum to 1, ids below 8). The ids pick layers in a material's Layer Texture Sample / Triplanar Sample nodes.
    static bool geometrySubmitBlended(const char* id, std::int64_t kind, const char* material, const void* vertices, const void* indices,
                                      const void* blends);
    // As engine_geometry_submit, with one linear RGBA colour (4 floats, 0 to 1) per vertex.
    static bool geometrySubmitColored(const char* id, std::int64_t kind, const char* material, const void* vertices,
                                      const void* indices, const void* colors);
    static bool submitGeometry(const char* id, std::int64_t kind, const char* material, const void* vertices, const void* indices,
                               const void* blends,
                               const void* colors);
    // Meshes a sampled scalar field on a worker and installs the surface and static collision on the entity when it finishes.
    // `field` is a Vector<f32> of (cells + 4)^3 samples, x fastest; `materials` is an optional Vector<i64> of the same length
    // holding a material id per sample (pass an empty Vector for none). See engine/scalar_field_mesher.h for the layout.
    // `seams` (engine_lod_seams, engine::LodSeams::Pack) gives the spacing of each face and chunk edge where the chunk borders
    // another level of detail, so the chunks meet watertight; pass 0 where every neighbour shares the chunk's level.
    static bool fieldMesh(const char* id, const char* material, const void* field, const void* materials, std::int64_t cellsX,
                          std::int64_t cellsY, std::int64_t cellsZ, double spacing, double originX, double originY, double originZ,
                          std::int64_t seams);
    bool submitFieldMesh(const char* id, const char* material, std::span<const float> field, std::span<const std::int64_t> materials,
                         std::int64_t cellsX, std::int64_t cellsY, std::int64_t cellsZ, double spacing, double originX, double originY,
                         double originZ, std::int64_t seams);
    // Background jobs (see JobBindings).
    static std::int64_t jobSubmit(const char* function, const void* input, std::int64_t tag);
    static std::int64_t jobId();
    static std::int64_t jobInputCount();
    static double jobInput(std::int64_t index);
    static bool jobOutputFloats(const void* values);
    static bool jobOutputInts(const void* values);
    static std::int64_t jobDoneId();
    static std::int64_t jobDoneTag();
    static std::int64_t jobDoneStatus();
    static std::int64_t jobReadFloats(void* destination, std::int64_t count);
    static std::int64_t jobReadInts(void* destination, std::int64_t count);
    static bool jobFieldMesh(const char* id, const char* material, std::int64_t cellsX, std::int64_t cellsY, std::int64_t cellsZ,
                             double spacing, double originX, double originY, double originZ, std::int64_t seams);
    // Terrain level of detail (engine/terrain_lod.h): pure functions, exact at any absolute distance. Neighbour levels are -1
    // where nothing is loaded.
    // Authored terrain (editor only): op 0 raise, 1 lower, 2 smooth, 3 flatten, 4 paint; the brush arguments are those of
    // engine::TerrainEdit and are validated the same way. Raycast returns the distance along a unit direction to the ground,
    // or -1. Height returns the surface height above (x, z), or -1e30.
    static bool terrainEdit(std::int64_t op, double x, double y, double z, double radius, double strength, std::int64_t material);
    static double terrainRaycast(double ox, double oy, double oz, double dx, double dy, double dz, double maxDistance);
    static double terrainHeight(double x, double z);
    static bool terrainLoad(const char* name, const char* material);
    static std::int64_t vegetationCount(const char* entity);
    static std::int64_t vegetationNearest(const char* entity, double x, double y, double z, double radius);
    static double vegetationPosition(const char* entity, std::int64_t index, std::int64_t what);
    static std::int64_t vegetationState(const char* entity, std::int64_t index);
    static std::int64_t vegetationSetState(const char* entity, std::int64_t index, std::int64_t state);
    static std::int64_t vegetationModified(const char* entity);
    static std::int64_t lodLevel(double distance, double baseDistance, std::int64_t levels, double hysteresis, std::int64_t current);
    // A chunk's packed seams (engine::LodSeams::Pack) from its level and a Vector<i64> of 18 neighbour levels: the six face
    // neighbours (-x +x -y +y -z +z), then the twelve edge neighbours in engine::LodEdgeNeighbours order. -1 on bad input.
    static std::int64_t lodSeams(std::int64_t level, const void* neighbours);
    SpatialBindings spatial_;
    ObjectBindings objects_;
    ClientBindings client_;
    static std::int64_t clientAppLength(const char* key);
    static double clientAppValue(const char* key, std::int64_t index);
    static std::int64_t clientAppInt(const char* key, std::int64_t index);
    static const char* clientAppText(const char* key);
    static std::int64_t clientAppReadInts(const char* key, void* destination, std::int64_t count);
    static bool clientFieldMesh(const char* chunkKey, const char* material, const void* field, const void* materials,
                                std::int64_t cellsX, std::int64_t cellsY, std::int64_t cellsZ, double spacing,
                                double originX, double originY, double originZ, std::int64_t seams);
    static bool clientJobFieldMesh(const char* chunkKey, const char* material, std::int64_t cellsX, std::int64_t cellsY,
                                   std::int64_t cellsZ, double spacing, double originX, double originY, double originZ,
                                   std::int64_t seams);
    static bool clientFieldRemove(const char* chunkKey);
    static std::int64_t clientFieldCount();
    static bool clientCacheWrite(const char* key, const void* ints);
    static std::int64_t clientCacheRead(const char* key, void* destination, std::int64_t count);
    static bool clientCacheDelete(const char* key);
    bool submitClientFieldMesh(const char* chunkKey, const char* material, std::span<const float> samples,
                               std::span<const std::int64_t> ids, std::int64_t cellsX, std::int64_t cellsY,
                               std::int64_t cellsZ, double spacing, double originX, double originY, double originZ,
                               std::int64_t seams);
    static std::int64_t clientDecorSpawn(const char* definition, double x, double y, double z);
    static bool clientDecorMove(std::int64_t handle, double x, double y, double z);
    static bool clientDecorDestroy(std::int64_t handle);
    static std::int64_t clientDecorCount();
    static double clientPlayerPosition(std::int64_t axis);
    static bool clientLeaveGame();
    static bool clientEnvironmentSet(const char* key, double value);
    static std::int64_t clientAudioPlay(const char* clip, double x, double y, double z);
    static bool clientAudioStop(std::int64_t handle);
    static bool clientAudioMove(std::int64_t handle, double x, double y, double z);
    static bool clientAudioSet(std::int64_t handle, const char* key, double value);
    static bool clientAudioBus(const char* bus, double gain);
    static std::int64_t clientAudioVoices();
    static bool clientSequencePlay(const char* name, std::int64_t policy);
    static bool clientSequenceStop();
    static bool clientSequencePlaying();
    static const char* clientSequencePoll();
    PlayerBindings players_;
    ZoneBindings zones_;
    TerrainBindings terrain_;
    VegetationBindings vegetation_;

    GameplayBindings gameplay_;
    KeyedBindings keyed_;
    ItemBindings items_;
    LedgerBindings ledgerBindings_;
    std::shared_ptr<DataBridge> data_;
    std::shared_ptr<SteamBridge> steam_;
    ArgumentBindings arguments_;
    EventBindings events_;
    std::function<std::string()> clientEventName_;

    static std::int64_t currentTick();
    static std::int64_t runtimeIsServer();
    static std::int64_t firstTransformEntity();
    static std::int64_t currentObjectEntity();
    // Cross-entity reference by placed-instance name (ce::scene::Name) --
    // the one thing "core.entity.self" can't do: a Pod naming a *different*
    // specific object (e.g. a button Pod acting on a separately-placed door).
    // -1 if no entity currently carries that Name.
    static std::int64_t entityFindByName(const char* name);
    // Pod-to-Scene-Instance References plan, Phase 2: the real drag-onto-
    // graph capability entityFindByName's own comment named as still-future
    // work. Resolves ce::scene::InstanceId (a stable identity minted once at
    // placement, unlike Name which is mutable and non-unique) to an entity
    // id -- -1 if no live entity currently carries that InstanceId (e.g. the
    // referenced instance was deleted since the Pod last saved).
    static std::int64_t entityFindByInstanceId(const char* instanceId);
    static std::int64_t setPositionX(std::int64_t entityId, std::int64_t positionX);
    // r/g/b are 0-255 -- the FFI boundary here only carries i64 (see every
    // other extern fn in EngineLifecycle.frust; this doesn't introduce a
    // new convention), so an ordinary byte-color encoding is the natural
    // fit for a value FRust scripts will type as literal integers anyway.
    static std::int64_t setMaterialColorParameter(std::int64_t entityId, const char* parameterName,
                                                   std::int64_t r255, std::int64_t g255, std::int64_t b255);
    // value is per-mille (0-1000 representing 0.0-1.0) -- more headroom
    // than a byte for scalar parameters like roughness/an animation phase
    // that aren't naturally 0-255 color channels.
    static std::int64_t setMaterialScalarParameter(std::int64_t entityId, const char* parameterName, std::int64_t valuePerMille);
    // 0..1, multiplied into the entity's material opacity; below 1 the entity draws in the sorted blended pass.
    static std::int64_t setMaterialOpacity(std::int64_t entityId, double opacity);
    // A scene light entity (Light component), client presentation: switch it, set its brightness or its linear colour.
    static std::int64_t clientLightSet(std::int64_t entityId, bool enabled, double intensity);
    static std::int64_t clientLightColor(std::int64_t entityId, double r, double g, double b);
    // Particle emitters (scene::ControlParticles): 1 when the entity has an emitter and the request was taken.
    static std::int64_t clientParticlesPlay(std::int64_t entityId, bool playing);
    static std::int64_t clientParticlesBurst(std::int64_t entityId, std::int64_t count);
    static std::int64_t clientParticlesRestart(std::int64_t entityId);
    static std::int64_t clientParticlesRate(std::int64_t entityId, double rate);
    // Decals (scene::Decal) on this client: opacity 0..1 (fade a mark in or out) and the flipbook frame.
    static std::int64_t clientDecalOpacity(std::int64_t entityId, double opacity);
    static std::int64_t clientDecalFrame(std::int64_t entityId, std::int64_t frame);
    static std::int64_t clientParticlesSpawn(std::int64_t entityId, double x, double y, double z, std::int64_t count);
    static std::int64_t requestSceneTransition(const char* sceneReference);
    static const char* activeGameId();
    static const char* activeSceneId();
    // Pod Variable get/set (Node/Behavior Graph Foundations plan Phase 5)
    // -- storage is the entity's existing ObjectState.values
    // (juce::NamedValueSet, already generic, already serialized), keyed
    // by "<podId>.<name>" so two attached Pods can't collide on a
    // variable name. Bool crosses the FFI boundary directly -- verified
    // clean in both directions by FrustLang's own dedicated test harness
    // (LANGUAGE_GAPS.md #9), not just assumed. Float is deliberately not
    // included yet: no equivalent dedicated f64-FFI verification exists
    // in this codebase to point to, unlike bool/i64/String which all do.
    static bool podGetVariableBool(std::int64_t entityId, const char* podId, const char* name);
    static std::int64_t podSetVariableBool(std::int64_t entityId, const char* podId, const char* name, bool value);
    static std::int64_t podGetVariableInt(std::int64_t entityId, const char* podId, const char* name);
    static std::int64_t podSetVariableInt(std::int64_t entityId, const char* podId, const char* name, std::int64_t value);
    static const char* podGetVariableString(std::int64_t entityId, const char* podId, const char* name);
    static std::int64_t podSetVariableString(std::int64_t entityId, const char* podId, const char* name, const char* value);
    static bool assetExists(const char* assetDisplayName);
    static const char* contentText(const char* name);
    static const char* textLookup(const char* key, const char* language);
    // Animation Control plan Phase 2 -- host-extern nodes backing
    // Domain::Animation (RegisterCoreAnimationNodes), reading/writing the
    // named entity's scene::Animator. Same i64/string/bool-only FFI
    // convention as every function above (no float parameter anywhere in
    // this class) -- durations/speeds cross as milliseconds/per-mille
    // integers, decoded to float only on this side of the boundary.
    static std::int64_t animSetActiveClip(std::int64_t entityId, const char* clipName);
    static std::int64_t animCrossfadeTo(std::int64_t entityId, const char* clipName, std::int64_t blendMillis);
    static std::int64_t animSetPlaybackSpeedPerMille(std::int64_t entityId, std::int64_t speedPerMille);
    static const char* animGetActiveClipName(std::int64_t entityId);
    static std::int64_t animGetClipDurationMillis(std::int64_t entityId, const char* clipName);
    static bool animIsBlending(std::int64_t entityId);
    // Input Binding System plan -- host-extern nodes backing
    // Domain::Input, delegating to this world's InputActionSystem (no
    // entity dimension, matching engine::GameplayInput's own shape).
    static bool inputIsActionActive(const char* actionName);
    static bool inputWasActionPressed(const char* actionName);
    static bool inputWasActionReleased(const char* actionName);
    static std::int64_t inputGetActionValuePerMille(const char* actionName);
    // Jolt vendoring plan (Decision 5) -- RigidBody/ColliderShape are pure
    // config-node setters (emplace/update the two PhysicsComponents.h
    // structs; PhysicsWorld's own reconciliation pass in Advance() creates
    // the real Jolt body once both are present, not these functions). The
    // rest call straight into PhysicsWorld, which already does its own
    // RegistryMutex() locking -- these must NOT also lock (non-recursive
    // mutex; PhysicsWorld's lock would deadlock against a lock already
    // held here).
    static std::int64_t physicsSetRigidBody(std::int64_t entityId, std::int64_t motionType, double mass,
                                            double friction, double restitution,
                                            double linearDamping, double angularDamping);
    static std::int64_t physicsSetColliderShape(std::int64_t entityId, std::int64_t shapeKind,
                                                double halfExtentX, double halfExtentY, double halfExtentZ,
                                                double radius, double halfHeight, std::int64_t collisionLayer,
                                                bool isSensor);
    static std::int64_t physicsApplyForce(std::int64_t entityId, double x, double y, double z);
    static std::int64_t physicsApplyImpulse(std::int64_t entityId, double x, double y, double z);
    static std::int64_t physicsSetLinearVelocity(std::int64_t entityId, double x, double y, double z);
    static double physicsGetLinearVelocityX(std::int64_t entityId);
    static double physicsGetLinearVelocityY(std::int64_t entityId);
    static double physicsGetLinearVelocityZ(std::int64_t entityId);
    // Raycast is a single cached query (Decision 5's note: one FFI call can
    // only return one scalar) -- physicsRaycast() performs the query and
    // caches lastRaycastHit_; the getters below just read that cache, so a
    // Schematic node with several output pins reads them via separate
    // stateless calls that all reflect the one query.
    static bool physicsRaycast(double originX, double originY, double originZ,
                              double dirX, double dirY, double dirZ, double maxDistance);
    static std::int64_t physicsRaycastHitEntity();
    static double physicsRaycastHitDistance();
    static double physicsRaycastNormalX();
    static double physicsRaycastNormalY();
    static double physicsRaycastNormalZ();
    // Runtime objects and physical interaction (Order 005, Phase 1).
    static const char* spawnObject(const char* definition, double x, double y, double z);
    static const char* entityInstanceId(std::int64_t entity);
    static std::int64_t objectDefinitionCount();
    static const char* objectDefinitionId(std::int64_t index);
    static std::int64_t playerCount();
    static const char* playerId(std::int64_t index);
    static std::int64_t playerEntity(const char* player);
    static bool playerOnline(const char* player);
    static bool playerPlace(const char* player, double x, double y, double z);
    static std::int64_t playerPermissions(const char* player);
    static bool playerFlag(const char* player, const char* kind, std::int64_t weight, const char* detail);
    static std::int64_t playerSuspicion(const char* player);
    static bool playerRemove(const char* player, const char* reason);
    // Act as this player ("" for the world) for the rest of the request: keyed and integer state then reads and writes theirs.
    static bool scopePlayer(const char* player);
    // Lists entities: writes up to `capacity` handles starting at `offset` and returns how many entities exist in all.
    static std::int64_t entityList(std::int64_t offset, void* destination, std::int64_t capacity);
    // Whole transform in the entity's own frame: position, euler rotation (radians), scale. Component index 0..8 reads one value.
    static bool entitySetTransform(std::int64_t entity, double px, double py, double pz, double rx, double ry, double rz,
                                   double sx, double sy, double sz);
    static double entityTransform(std::int64_t entity, std::int64_t component);
    // Overlap query. shape: 0 sphere (a = radius), 1 box (a, b, c = half extents, yaw turns it about +Y), 2 capsule (a = radius,
    // b = half height of the straight part). Writes up to `capacity` entity handles into `destination` and returns how many.
    static std::int64_t physicsOverlap(std::int64_t shape, double cx, double cy, double cz, double a, double b, double c, double yaw,
                                       std::int64_t zone, bool includeSensors, void* destination, std::int64_t capacity);
    // What is inside a volume (a sensor or any collider): every other body overlapping it now.
    static std::int64_t physicsContents(std::int64_t volume, bool includeSensors, void* destination, std::int64_t capacity);
    static bool physicsContains(std::int64_t container, std::int64_t inner);
    static bool entityAttach(std::int64_t child, std::int64_t parent, double x, double y, double z, double rx, double ry, double rz);
    static bool entityDetach(std::int64_t child);
    // kind: 0 fixed, 1 hinge, 2 slider, 3 distance, 4 point. Returns the joint id (> 0) or -1.
    static std::int64_t jointCreate(std::int64_t a, std::int64_t b, std::int64_t kind, double ax, double ay, double az, double dx,
                                    double dy, double dz, double limitMin, double limitMax);
    static bool jointDestroy(std::int64_t a, std::int64_t id);
    // mode: 0 off, 1 velocity, 2 position.
    static bool jointMotor(std::int64_t a, std::int64_t id, std::int64_t mode, double target, double force);
    static bool jointServo(std::int64_t a, std::int64_t id, double goal, double speed, double force);
    static bool jointAtGoal(std::int64_t a, std::int64_t id, double tolerance);
    static double jointPosition(std::int64_t a, std::int64_t id);
    static bool jointLive(std::int64_t a, std::int64_t id);
    // The runtime key a module's current build is loaded under: its logical key ("object-behavior:<pod>", "game-plugin:<name>")
    // until a live patch loads a new build as "<logical>#<generation>".
    [[nodiscard]] std::string runtimeKey(const std::string& logical) const;
    [[nodiscard]] std::string behaviorKey(const std::string& podId) const;
    // What a module was built from: its source, and every sibling module the compiler read for it, as read.
    struct ModuleBuild {
        std::string source;
        std::map<std::string, std::string> siblings;
    };
    PatchOutcome patchModule(const std::string& logical, const std::string& source, ::frust::CompileRequest request,
                             const std::shared_ptr<std::map<std::string, std::string>>& record, std::string& error);
    [[nodiscard]] bool isBehaviorPaused(std::int64_t entityId) const;
    [[nodiscard]] std::vector<std::pair<std::int64_t, std::string>> attachedObjectBehaviors() const;
    void ensureObjectLifecycle(std::int64_t entityId, const std::string& podId, std::int64_t tick);
    void invokeObjectHook(std::int64_t entityId, const std::string& podId, const char* hookName,
                          EngineFrustEvent fallbackEvent, std::int64_t tick);
    bool registerNodeLibraries(const std::string& key, std::string& error);

    struct ObjectLifecycle
    {
        std::set<std::string> spawnedPods;
        std::set<std::string> playingPods;
    };

    class CallbackScope;
    static EngineFrustHost* callbackHost() noexcept;
    static std::int64_t controlParticles(std::int64_t entityId, int action, int count, std::array<float, 3> position, double value);

    engine::World& world;
    creation::frust::PluginRuntime runtime { "creation-engine" };
    std::map<std::string, std::string> activeKeys_;    // logical key -> runtime key, for patched modules only
    std::map<std::string, ModuleBuild> moduleBuilds_;  // logical key -> what its running build was compiled from
    std::uint64_t patchGeneration_ = 0;
    std::uint64_t patchCount_ = 0;
    diagnostics::Profiler* profiler_ = nullptr;
    navigation::NavigationMesh navigation_;
    navigation::AgentSettings navigationAgent_;
    std::unordered_map<std::string, int> profileSections_;   // runtime key -> profiler section
    int profileSection(const std::string& key);
    static constexpr std::size_t kTracedEffects = 512;
    mutable std::mutex traceMutex_;
    std::deque<TracedEffect> traced_;
    std::atomic<std::uint64_t> effectSequence_{ 0 };
    std::map<std::string, std::map<std::string, std::vector<std::pair<std::int64_t, std::string>>>> moduleNodes_;   // pod id -> function -> nodes
    node_system::NodeLibraryRegistry nodeLibraries_;
    bool playActive = false;
    std::function<void(const std::string&)> sceneTransitionRequestHandler;
    std::function<std::string()> activeGameIdProvider;
    std::function<std::string()> activeSceneIdProvider;
    std::function<bool(const std::string&)> assetExistsProvider;
    std::function<bool(const std::string&, std::string&)> contentTextProvider;
    std::function<bool(const std::string&, const std::string&, std::string&)> textLookupProvider;
    std::string sessionParameters_ = "{}";
    std::unordered_map<std::string, std::string> sessionParameterValues_;
    input::InputActionSystem* inputActionSystem_ = nullptr;
    physics::PhysicsWorld* physicsWorld_ = nullptr;
    // See physicsRaycast()/physicsRaycastHit*() above -- the cached result
    // of the last raycast query this Pod-visible boundary performed.
    struct
    {
        bool hit = false;
        std::int64_t hitEntity = -1;
        double distance = 0.0;
        double normalX = 0.0, normalY = 0.0, normalZ = 0.0;
    } lastRaycastHit_;

    // The contact an on_collision* or on_impact hook is answering (engine_contact_*): valid only during that hook.
    struct ContactInfo {
        bool valid = false;
        std::int64_t entityA = -1, entityB = -1;
        std::array<float, 3> point{}, normal{ 0.0f, 1.0f, 0.0f };   // normal out of B, towards A
        float speed = 0.0f, impulse = 0.0f;
        std::string materialA, materialB;
    } currentContact_;
    struct ImpactMark {
        std::int64_t id = 0;
        std::string decal;
        std::array<float, 3> point{}, normal{};
        float size = 1.0f;
        double expires = 0.0;   // Time::getMillisecondCounterHiRes seconds; 0 = until replaced
    };
    std::deque<ImpactMark> impactMarks_;
    std::int64_t nextImpactMark_ = 1;
    std::map<std::pair<std::int64_t, std::int64_t>, std::int64_t> impactCooldown_;   // entity pair -> tick of its last response
    static constexpr std::size_t impactMarkLimit = 128;
    void respondToImpacts(const std::vector<ContactInfo>& contacts, std::int64_t tick);
    void sendImpactMarks(const std::string& audience);
    bool serverMode = false;
    std::unordered_map<std::int64_t, ObjectLifecycle> objectLifecycles;
    std::vector<std::string> moduleFaults_;
    std::vector<std::string> gamePlugins_; // names, in load order
    void callPluginHook(const char* hook, std::int64_t recipient, std::int64_t tick);
    void disableFaultedModule(const std::string& key, const creation::frust::InvocationFault& fault);

    struct GameJob {
        std::int64_t id = 0, tag = 0, recipient = -1, status = 0;
        std::string module;
        std::int64_t (*function)(std::int64_t) = nullptr;
        std::vector<double> input;
        std::vector<float> floats;
        std::vector<std::int64_t> ints;
        std::atomic<int> phase{0}; // 0 waiting, 1 running, 2 finished
        std::atomic<bool> cancelled{false};
        std::optional<creation::frust::InvocationFault> fault;
    };
    void finishJob(const std::shared_ptr<GameJob>& job);
    // Cancels the jobs of one module (every module for an empty key) and waits for any of them still running: the module's
    // code must not be unloaded under a worker.
    void releaseModuleJobs(const std::string& key);
    void unloadModule(const std::string& key);
    JobBindings jobs_;
    JobLimits jobLimits_;
    JobStats jobCounts_;
    std::map<std::int64_t, std::shared_ptr<GameJob>> gameJobs_;
    std::int64_t nextJobId_ = 1;
    std::shared_ptr<GameJob> doneJob_; // the job on_job_done is reporting
};
} // namespace ce::frust
