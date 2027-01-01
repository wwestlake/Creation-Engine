#pragma once

#include "GameplayStore.h"
#include "Integrity.h"
#include "ServerAccess.h"
#include "GameplayTransport.h"
#include "VrProtocol.h"
#include "VegetationWorld.h"
#include "Physics/PhysicsWorld.h"
#include "Runtime/RuntimeWorldRunner.h"
#include "Economy/TokenLedger.h"
#include "Items/Equipment.h"
#include "Scene/ObjectDefinitions.h"
#include "Scene/SceneWriteMode.h"
#include "engine/job_scheduler.h"
#include "engine/math.h"
#include "engine/terrain_volume.h"

#include <array>
#include <chrono>
#include <deque>
#include <map>
#include <set>

namespace ce::gameplay
{
struct Identity {
    juce::String playerId;
    bool mayMove = true;
    bool mayRequest = true;
    int permissions = 0; // permissionArchitect | permissionAdmin | permissionModerator; only a named account has any
};

// An authority consumes verified identities. The development provider below
// verifies a challenge response using credentials provisioned by the operator.
using Authenticate = std::function<std::optional<Identity>(const juce::String& challenge,
    const juce::String& world, const juce::String& claim, const juce::String& response)>;
// Named accounts from `file`. With `access`, players it bans are refused, and a server that admits by password or openly also
// accepts names that have no account (docs/AUTHORITATIVE_GAMEPLAY.md, "Server access"); the file may then be absent.
Authenticate DevelopmentIdentities(const juce::File& file, juce::String& error, std::shared_ptr<ServerAccess> access = {});

// Players of one world run, admitted by the ticket the server coordinator gave them (ServerAccess.h, WorldTicket).
Authenticate TicketIdentities(juce::String key, std::shared_ptr<ServerAccess> access);

struct SessionPolicy {
    int capacity = 8;
    float movementSpeed = 4.0f;
    float jumpSpeed = 5.0f;
    // Optional hooks for a host that renders characters (the standalone client); a headless server leaves them empty.
    // spawnCharacters runs once the scene is loaded, before players are bound to their slots, and builds any runtime
    // character a Player Start asks for. presentCharacter runs after each character physics step with the velocity that
    // was requested.
    std::function<void()> spawnCharacters;
    // For a host without rendered characters: adds a character for one more player slot when a joining player finds none
    // free (a scene with one Player Start still admits every player up to the capacity). Returns false when it cannot.
    std::function<bool(const juce::String& slotId)> provisionSlot;
    std::function<void(std::int64_t entity, float velocityX, float velocityZ, float dt)> presentCharacter;
    float requestDistance = 8.0f;
    Authenticate authenticate;
    // True removes a connected remote player.
    std::function<bool(const juce::String& player)> banned;
    std::function<bool(const juce::String& player, const juce::String& entity)> relevant;
    std::function<bool(const juce::String& key, std::int64_t value)> persistentValue;
    SpatialSettings spatial;
    Compatibility game;
    // Resource limits for the typed arguments of a client request, and the largest request message (JSON text) accepted;
    // it cannot exceed the transport's packet limit. Any other message stays within 2 KiB.
    ArgumentLimits arguments;
    std::size_t maximumRequestBytes = 48 * 1024;
    // Reconstructible generated geometry (engine_runtime_entity_set_reconstructible): how many entities a tick may ask their
    // game to rebuild (nearest players first), after how many ticks an unanswered request is asked again, and how near a
    // player (meters) an entity still waiting for its geometry holds that player's character still.
    int geometryRequestsPerTick = 8;
    int geometryRetryTicks = 120;
    double geometryHoldRadius = 32.0;
    // Implausible-behaviour hook (docs/AUTHORITATIVE_GAMEPLAY.md, "Implausible behaviour"): the suspicion score limit and decay.
    IntegrityPolicy integrity;
    // Vegetation collision (docs/VEGETATION.md): at most this many copies have a body at once (the nearest to any player, within
    // `vegetationRange` metres); the pool is bounded however large the forest is. 0 disables collision.
    std::size_t vegetationBodies = 1024;
    double vegetationRange = 40.0;
};

// Store row keys: a prefix plus a name with every byte outside [A-Za-z0-9.-] written "_xx" (store identifiers allow at most
// 160 characters, so a longer result is the caller's to refuse). StoreRowName is the inverse.
[[nodiscard]] juce::String StoreRowKey(const juce::String& prefix, const juce::String& name);
[[nodiscard]] juce::String StoreRowName(const juce::String& prefix, const juce::String& key);

struct Input {
    int x = 0;
    int z = 0;
    bool jump = false;
};

struct Pose {
    engine::Vec3 position, rotation, velocity;
    bool operator==(const Pose& other) const noexcept;
};
using Poses = std::map<juce::String, Pose>;

Message EncodePoses(const Poses& poses);
bool DecodePoses(const Message& message, Poses& poses);
// A client's frame: the absolute (double) position its poses and documents are relative to. Whole metres, so it is exact.
Message EncodeOrigin(const engine::DVec3& origin);
bool DecodeOrigin(const Message& message, engine::DVec3& origin);

class WorldSession final
{
public:
    WorldSession(engine::World& world, physics::PhysicsWorld& physics, frust::EngineFrustHost& frust,
                 runtime::RuntimeWorldRunner& runner, GameplayStore& store, SessionPolicy policy = {});
    ~WorldSession();

    bool Start(runtime::RuntimeGameSource source, project::SceneDocumentInfo scene, juce::ValueTree state = {},
               const std::function<bool(juce::String&)>& prepareHost = {});
    bool Stop();
    bool CheckpointNow();
    void PlaceRestoredEntities();
    void PublishRenderView();

    bool Listen(const juce::String& address, int port, juce::String& error);
    void Pump();
    void Tick(const runtime::RuntimeWorldRunner::Hooks& hooks = {});
    bool AdmitLocal();
    bool SubmitLocal(Input input);
    Message PublishedApplication() const;
    // Transient events addressed to the in-process (local) player since the last call, oldest first.
    std::vector<TransientEvent> TakeLocalEvents();
    bool SubmitLocalTracking(const engine::vr::Tracking&);
    bool SubmitLocalVrRequest(engine::vr::Command,int hand,const juce::String& name={});
    Message LocalVrResult() const;
    // The fresh tracking of every connected player but the local one: their entity and their tracking, relative to their
    // feet (what other peers receive as vr_players). Empty unless the game replicates tracking.
    std::vector<std::pair<juce::String, engine::vr::Tracking>> RemoteTracking() const;
    bool SubmitLocalRequest(const juce::String& name, const juce::String& entity, Arguments arguments = {});
    juce::String LocalEntity() const;
    std::int64_t LocalHandle() const;
    // Where an entity of this world is, by instance id, in the absolute frame.
    [[nodiscard]] std::optional<engine::DVec3> InstancePosition(const juce::String& id) const { return PlayerAbsolute(id); }
    [[nodiscard]] int Port() const { return transport_.Port(); }
    [[nodiscard]] int Capacity() const noexcept { return policy_.capacity; }
    [[nodiscard]] juce::StringArray ActivePlayerNames() const
    {
        juce::StringArray names;
        for (const auto& [connection, client] : clients_)
            if (client.identity.playerId.isNotEmpty()) names.add(client.identity.playerId);
        return names;
    }
    [[nodiscard]] int ActivePlayers() const
    {
        return static_cast<int>(std::count_if(clients_.begin(), clients_.end(), [](const auto& entry) { return entry.second.identity.playerId.isNotEmpty(); }));
    }
    [[nodiscard]] const juce::String& Error() const noexcept { return error_.isNotEmpty() ? error_ : spatialDiagnostic_; }
    [[nodiscard]] const juce::String& SpatialDiagnostic() const noexcept { return spatialDiagnostic_; }
    [[nodiscard]] Message Diagnostics() const;
    [[nodiscard]] Message InspectLocal() const;
    // The authoritative items and inventories of this world (docs/ITEMS_AND_INVENTORY.md). Persisted with each checkpoint;
    // each player is sent the containers they own (their character's, and everything inside it) and those opened for them.
    // Vegetation copies' identity and authoritative state (docs/VEGETATION.md). Persisted with each checkpoint, replicated to clients.
    [[nodiscard]] VegetationWorld& Vegetation() noexcept { return vegetation_; }
    [[nodiscard]] const VegetationWorld& Vegetation() const noexcept { return vegetation_; }
    [[nodiscard]] Message VegetationDiagnostics() const;
    [[nodiscard]] items::ItemWorld& Items() noexcept { return items_; }
    [[nodiscard]] const items::ItemWorld& Items() const noexcept { return items_; }
    bool SetContainerAccess(const juce::String& player, const juce::String& container, bool open);
    // The authoritative integer token ledger and the game's currencies (docs/TOKEN_LEDGER.md). Persisted with each
    // checkpoint; each player is sent the accounts they own and those opened for them. Clients never change it: the
    // game's server rules do, through engine_ledger_*.
    [[nodiscard]] economy::TokenLedger& Ledger() noexcept { return ledger_; }
    [[nodiscard]] const economy::TokenLedger& Ledger() const noexcept { return ledger_; }
    [[nodiscard]] economy::CurrencyBook& Currencies() noexcept { return currencies_; }
    bool SetLedgerAccess(const juce::String& player, const juce::String& account, bool open);
    // Equipment and item requests (docs/EQUIPMENT.md): the in-process player's request, applied next tick like a remote
    // player's, and the result of its last one.
    bool SubmitLocalItemRequest(const items::ItemRequest& request);
    Message LocalItemResult() const;

private:
    using Clock = std::chrono::steady_clock;
    struct Request { juce::String name, target; std::int64_t sequence; Arguments arguments; bool fromClient = false; };
    struct CharacterInput { std::int64_t handle; float x, z, jump; };
    struct ItemRequestEntry { bool drop = false; items::ItemId item = 0; int quantity = 0; juce::String container, slot; int hand = -1; std::int64_t sequence = 0; };
    // How long a silent client is kept: the default, and across a full world resynchronization, which a client restores on
    // its message thread (a large scene takes seconds) without servicing the transport.
    static constexpr std::uint32_t defaultSilenceLimitMs = 6000, loadSilenceLimitMs = 90000;

    struct Client {
        juce::String challenge;
        engine::Vec3 loggedPosition{};
        bool positionLogged = false;
        bool awaitingLoad = false; // a scene change was sent: the client may be loading it with the transport unserviced
        std::int64_t loadBaseline = 0; // the newest such state; an input naming it (or later) shows the client has loaded it
        Clock::time_point lastMoveLog{};
        Clock::time_point admissionDeadline{}, lastInput{}, lastBudgetReset{}, lastResync{};
        Identity identity;
        Input input;
        std::int64_t inputSequence = 0, requestSequence = 0, baseline = 0;
        std::uint64_t baselineTick = 0;
        int budget = 0;
        std::int64_t character = -1;
        bool jumping = false;
        bool closeRequested = false, synchronize = true;
        Poses baselinePoses;
        std::vector<Request> requests;
        engine::vr::Tracking tracking;
        Clock::time_point trackingAt{}, lastVrAction{};
        std::int64_t trackingSeq{}, vrSequence{};
        std::vector<VrRequest> vrRequests;
        std::array<juce::String,2> held,selected;
        std::array<engine::Vec3,2> gripOffset{};
        // The held body's orientation relative to the gripping hand, taken at grab time (x, y, z, w), so it turns with the hand.
        std::array<std::array<float,4>,2> gripRotation{{{0,0,0,1},{0,0,0,1}}};
        // Two-handed hold: both hands grip the same body. The primary (first) hand carries it; the hand-to-hand vector turns
        // it. At the moment the second hand grips we keep the object's pose and the vector between the hands.
        bool twoHanded{};
        std::size_t primaryHand{};
        engine::Vec3 twoHandVector{}, twoHandOffset{};   // hand-to-hand vector, and object minus primary hand, both world-frame
        std::array<float,4> twoHandRotation{0,0,0,1};   // the object's world orientation when the second hand gripped
        bool sentTracking{};
        std::uint64_t eventTick = 0;   // the tick eventsThisTick counts
        int eventsThisTick = 0;
        Message vrResult;
        std::deque<std::string> spatialOutput;
        // The region cells (content hash) of the last synchronization queued for this client: a later one sends only the
        // cells that changed and tells the client to keep the rest.
        std::map<juce::String, std::uint64_t> sentCells;
        std::size_t lastCellsSent = 0, lastCellsKept = 0;
        Clock::time_point spatialDeadline{};
        std::uint64_t spatialGeneration = 0;
        // The frame this client's poses are relative to; moved (with a full resynchronization) when the player has walked far from it.
        engine::DVec3 frameOrigin{};
        bool frameSet = false;
        // Items replication: the revision of each container last sent, the definitions sent, and containers opened for this player.
        std::map<juce::String, std::uint64_t> sentContainers;
        std::map<juce::String, std::uint64_t> sentVegetation;   // vegetation entity -> the revision last sent
        std::set<juce::String> sentDefinitions;
        std::uint64_t sentSockets = 0;
        // Item requests (move, equip, hold, drop) waiting for the next tick, and the result of the last one.
        std::vector<ItemRequestEntry> itemRequests;
        std::int64_t itemSequence = 0;
        Message itemResult;
        // Ledger replication: the revision of each account last sent.
        std::map<std::string, std::uint64_t> sentAccounts;
    };
    // Vegetation: identity, state (rows "engine.vegetation.<entity>"), replication and the bounded collision pool.
    struct VegetationSource {
        juce::String id;
        entt::entity entity = entt::null;
        render::VegetationSettings settings;
        render::Matrix world{};
        float radius = 0.0f, height = 0.0f;
        std::uint32_t zone = 0;
    };
    struct VegetationScatterCache { std::uint64_t fingerprint = 0, used = 0; std::vector<render::VegetationInstance> instances; };
    void BindVegetation();
    void RestoreVegetation();
    void StoreVegetation();
    void PublishVegetation();
    void ReleaseVegetationBodies();
    [[nodiscard]] std::vector<VegetationSource> CollectVegetation() const;
    // Declares the scene's scatters to vegetation_ (state under a changed scatter is dropped) every so often.
    void DeclareVegetation(bool force = false);
    const std::vector<render::VegetationInstance>* VegetationInstances(const VegetationSource& source);
    void UpdateVegetationCollision();
    VegetationWorld vegetation_;
    std::map<juce::String, VegetationScatterCache> vegetationScatter_;
    std::uint64_t vegetationUse_ = 0, vegetationDeclaredTick_ = 0, vegetationCollisionTick_ = 0;
    std::map<std::pair<juce::String, std::uint32_t>, physics::PhysicsWorld::StaticCylinderHandle> vegetationBodies_;
    std::uint64_t vegetationBodiesAdded_ = 0, vegetationBodiesRemoved_ = 0, vegetationBodiesRefused_ = 0, vegetationBodiesPeak_ = 0;
    bool vegetationRebuild_ = false;
    static constexpr std::size_t maximumVegetationScatters = 32;

    // Item persistence (rows "engine.items.<container>" beside the keyed arrays) and replication.
    bool LoadItemContent(const runtime::RuntimeGameSource& source);
    void RestoreItems();
    void StoreItems();
    void PublishItems();
    bool ReadItemRequest(ConnectionId, Client&, Lane, const Message&);
    void ApplyItemRequests();
    bool ApplyItemRequest(Client&, const ItemRequestEntry&, juce::String& error);
    [[nodiscard]] bool PlayerMayUse(const juce::String& player, const juce::String& container) const;
    [[nodiscard]] std::optional<engine::Vec3> HandPoint(const Client&, int hand) const;
    items::ItemId PickUpWorldItem(const Client&, const juce::String& entity, const items::Location& to, juce::String& error);
    // Shows worn and held items on their characters (spawned objects attached at their sockets).
    void ReconcileEquipment();
    std::uint64_t equipmentRevision_ = 0;
    bool equipmentDirty_ = true;
    std::map<juce::String, std::set<juce::String>> openContainers_; // player -> containers opened for them
    items::ItemWorld items_;
    // Ledger persistence (rows "engine.ledger.meta" and "engine.ledger.s.<shard>" beside the keyed arrays) and replication.
    void RestoreLedger();
    void StoreLedger();
    void PublishLedger();
    economy::TokenLedger ledger_;
    economy::CurrencyBook currencies_;
    std::map<juce::String, std::set<std::string>> openAccounts_; // player -> accounts opened for them

    void Event(const Transport::Event& event);
    void Receive(ConnectionId id, Client& client, Lane lane, const Message& message);
    void Deny(ConnectionId id, Client& client, const char* reason);
    // Records an implausible action of a connected player (an incident with a weight, see Integrity.h). The game hears of it
    // (on_implausible) during the next tick; a remote player whose score reaches the limit is removed then.
    void Flag(const Client& client, const char* kind, int weight, const juce::String& detail = {});
    bool FlagPlayer(const juce::String& player, const juce::String& kind, int weight, const juce::String& detail);
    bool RemovePlayer(const juce::String& player, const juce::String& reason);
    void ProcessIntegrity();
    [[nodiscard]] double Seconds() const;
    // `admitted` runs once the player is in, before on_player_joined: a remote client's welcome goes there, so anything
    // the game sends a joining player (events, impact marks) reaches it after the welcome.
    bool Admit(Client& client, Identity identity, const std::function<void()>& admitted = {});
    void Leave(Client& client);
    void ApplyInputs();
    void LogPlayerMovement(Clock::time_point now);
    void ApplyRequests();
    bool ReadVrInput(ConnectionId,Client&,Lane,const Message&);
    void ApplyVrRequests();
    bool ApplyVrRequest(Client&,const VrRequest&,juce::String& target);
    void RebaseHold(Client&,std::size_t hand,const juce::String& target);
    void ThrowReleased(Client&,std::size_t hand,const juce::String& target,const engine::vr::Tracking& request);
    void PublishTracking(ConnectionId,const Poses&);
    void CreateController(Client& client);
    // False with `reason` set when the request is refused (out of reach, out of interest, unknown target, not permitted).
    bool ApplyRequest(const Client& client, const Request& request, const char*& reason);
    void Publish(bool initialOnly = false);
    bool Send(ConnectionId id, Lane lane, const Message& message);
    void DrainSpatialReplication();
    bool QueueSpatialBaseline(Client& client, std::int64_t base, engine::Tick tick,
                              const juce::String& controlled, const juce::ValueTree& document,
                              const Poses& poses, const Message& application,
                              const std::map<juce::String, Region>& membership);
    void Dispatch(const char* event, const juce::String& player, const juce::String& entity,
                  const juce::String& request = {}, const juce::String& target = {}, const Arguments* arguments = nullptr);
    const Argument* CurrentArgument(std::int64_t index) const;
    bool SetApplication(const juce::String& key, std::int64_t value, bool replicate);
    std::int64_t GetApplication(const juce::String& key) const;
    juce::String ApplicationKey(const juce::String& key) const;
    juce::String ApplicationKeyFor(const juce::String& player, const juce::String& key) const;
    bool WriteKeyed(const juce::String& key, std::int64_t kind, std::vector<std::uint8_t>&& bytes, bool publish);
    std::int64_t ReadKeyed(const juce::String& key, std::int64_t kind, std::uint8_t* out, std::int64_t capacity) const;
    std::int64_t KeyedLength(const juce::String& key) const;
    bool EraseKeyed(const juce::String& key);
    // Takes the keyed arrays a checkpoint should write now (those changed, within its row and byte budget) and erasures.
    void TakeKeyedForCheckpoint(Checkpoint& checkpoint);
    void BindPlayers();
    // Transient events (engine_gameplay_event_*): the draft a plugin is building, and delivery to the chosen clients.
    void BindEvents();
    bool SendEvent(const std::function<bool(const Client&)>& addressed);
    // The application object sent to one player: what is published to everyone, plus that player's own "my_" keyed arrays.
    [[nodiscard]] Message WithPrivateState(const Message& shared, const juce::String& player) const;
    void BindSpatial();
    void BindTerrain();
    // The authored terrain this world edits (engine_terrain_load): its volume, the log of authoritative edits that persists it,
    // and the chunks whose rebuilt geometry could not be installed because their region is not resident.
    void RebuildTerrain(const std::vector<engine::TerrainChunkCoord>& chunks);
    void TerrainRegionLoaded(const juce::ValueTree& document);
    bool PersistTerrainEdits();
    void UpdateSpatial(bool waitForPreparation = false);
    void DispatchRegion(const char* event, Region region);
    // A player's position in the frame they simulate in (for physics), and in absolute coordinates (for regions and interest).
    std::optional<engine::Vec3> PlayerAnchor(const juce::String& id) const;
    std::optional<engine::DVec3> PlayerAbsolute(const juce::String& id) const;
    [[nodiscard]] std::optional<engine::DVec3> ToAbsolute(const juce::String& id, engine::Vec3 local) const;
    void AssignIdentities();
    // persistent: for a checkpoint or a region capture. replication: what clients are sent (see scene::SceneWriteMode).
    juce::ValueTree Snapshot(scene::SceneWriteMode mode = scene::SceneWriteMode::full) const;
    // Asks games to rebuild reconstructible geometry that is missing (on_geometry_needed), within the policy budget, and
    // returns the characters to hold still because such geometry near them is not installed yet.
    std::set<std::int64_t> RequestGeometry();
    void RestoreBodyMotion(const juce::ValueTree& document);
    // Poses in the authoritative coordinates narrowed to float; `absolutes` receives each entity's exact absolute position.
    Poses CapturePoses(std::map<juce::String, engine::DVec3>* absolutes = nullptr) const;

    engine::World& world_;
    physics::PhysicsWorld& physics_;
    frust::EngineFrustHost& frust_;
    runtime::RuntimeWorldRunner& runner_;
    GameplayStore& store_;
    SessionPolicy policy_;
    engine::vr::GameplaySettings vr_;
    Transport transport_;
    engine::ZoneManager zones_;
    std::unique_ptr<SpatialWorld> spatial_;
    // Declared after spatial_ so it is destroyed first: queued work is dropped before the things its results would touch.
    engine::JobScheduler jobs_;
    std::uint64_t fieldFailures_ = 0;
    // The newest field job of each entity: a result from an older job, or for an entity with no job outstanding, is stale.
    std::map<juce::String, std::uint64_t> fieldJobs_;
    std::uint64_t fieldSequence_ = 0, staleFieldResults_ = 0, undeliveredFieldResults_ = 0;
    // When each entity's rebuild was last requested, and how many requests and held character-ticks there have been.
    std::map<juce::String, std::uint64_t> geometryRequested_;
    std::uint64_t geometryRequests_ = 0, heldTicks_ = 0;
    std::size_t geometryPending_ = 0;
    std::set<std::int64_t> held_;
    std::unique_ptr<engine::TerrainVolume> terrain_;
    std::string terrainName_, terrainMaterial_;
    std::vector<std::int64_t> terrainEdits_;       // 8 words per edit: op, centre xyz (double bits), radius, strength, material, reserved
    std::set<engine::TerrainChunkCoord> terrainStale_;
    std::uint64_t terrainApplied_ = 0, terrainRefused_ = 0, terrainBuilds_ = 0;
    juce::String fieldError_;
    struct GeometryDraft { juce::String entity; std::int64_t kind; scene::GeometryData data; };
    std::optional<GeometryDraft> draft_;
    bool addedRuntimeEntities_ = false;
    // The game's authored object definitions: what engine_object_spawn can create.
    scene::ObjectDefinitionCatalog objects_;
    std::map<ConnectionId, Client> clients_;
    std::vector<CharacterInput> characterInputs_;
    std::map<juce::String, PlayerState> players_;
    std::map<juce::String, std::int64_t> persistent_, published_;
    // Keyed typed arrays: stored (and persisted at checkpoints), or published to clients. `dirtyKeyed_` and `erasedKeyed_`
    // are what the next checkpoint still owes the store.
    std::map<juce::String, StoredArray> keyed_;
    std::set<juce::String> dirtyKeyed_, erasedKeyed_;
    std::size_t keyedBytes_ = 0;
    std::map<juce::String, std::vector<double>> publishedArrays_;
    std::map<juce::String, std::vector<std::int64_t>> publishedIntArrays_;
    std::map<juce::String, juce::String> publishedTexts_;
    [[nodiscard]] std::size_t PublishedKeyCount() const noexcept { return published_.size() + publishedArrays_.size() + publishedIntArrays_.size() + publishedTexts_.size(); }
    juce::String currentPlayer_, currentRequest_, currentTarget_, error_, spatialDiagnostic_;
    std::set<std::string> missingSpatialLogged_;
    void ReportMissingSpatial(const char* capability);
    const Arguments* currentArguments_ = nullptr;
    struct EventDraft { std::string name; Arguments arguments; };
    std::optional<EventDraft> eventDraft_;
    std::deque<TransientEvent> localEvents_;
    std::int64_t eventSequence_ = 0;
    std::uint64_t eventsSent_ = 0, eventsRefused_ = 0, eventsDropped_ = 0;
    IntegrityMonitor integrity_;
    std::map<juce::String, juce::String> removals_;   // player -> reason, carried out by the next ProcessIntegrity
    bool reportingIncidents_ = false;                 // on_implausible is running: its own flags are recorded, not re-dispatched
    Clock::time_point epoch_ = Clock::now();
    juce::ValueTree fetchedScene_;
    std::int64_t nextBaseline_ = 1;
    std::uint64_t lastCheckpointTick_ = 0, rejected_ = 0, syncFailures_ = 0, checkpoints_ = 0;
    // Where the last checkpoint's time went (milliseconds): taking the world snapshot, preparing spatial regions, committing.
    struct CheckpointTiming { double snapshot = 0.0, regions = 0.0, commit = 0.0, total = 0.0, slowest = 0.0; } checkpointTiming_;
    std::uint64_t maxTickMicros_ = 0, tickCount_ = 0, totalTickMicros_ = 0;
    std::uint64_t spatialSyncs_ = 0, spatialCellsSent_ = 0, spatialCellsKept_ = 0;
    // The replicated form of each region cell as last built: its fingerprint, wire, content hash and revision.
    struct CellWire { std::uint64_t fingerprint = 0, hash = 0, revision = 0; std::string wire; };
    std::map<juce::String, CellWire> cellWires_;
    std::uint64_t cellRevision_ = 0;
    std::uint64_t snapshotMaxMicros_ = 0, baselineMaxMicros_ = 0; // replication snapshot; one client's synchronization (with it)
    // Where tick time goes: inputs and geometry requests, the simulation step (physics, hooks, requests), spatial residency
    // and job deliveries, checkpoints, and publishing to clients. Maximum and total microseconds of each.
    enum TickPhase { phaseGeometry, phaseSimulate, phaseSpatial, phaseCheckpoint, phasePublish, tickPhases };
    std::array<std::uint64_t, tickPhases> phaseMaxMicros_{}, phaseTotalMicros_{};
    void TimePhase(TickPhase phase, Clock::time_point& from);
};
} // namespace ce::gameplay
