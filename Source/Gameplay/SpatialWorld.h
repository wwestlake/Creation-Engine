#pragma once

#include "GameplayProtocol.h"
#include "Scene/GeneratedGeometry.h"
#include "engine/spatial_address.h"
#include "engine/world.h"
#include "engine/zones.h"
#include <chrono>
#include <future>
#include <map>
#include <set>
#include <juce_data_structures/juce_data_structures.h>

#include "Physics/PhysicsWorld.h"

namespace ce::scene { class ObjectDefinitionCatalog; }

namespace ce::gameplay
{
class GameplayStore;

struct SpatialSettings {
    double edgeMeters = 0.0;
    int radius = 1;
    engine::RegionNeighborhood neighborhood = engine::RegionNeighborhood::cube;
};

struct SpatialConfigStrings {
    juce::String regionSize;
    juce::String streamRadius;
    juce::String neighborhood;
};

// Resolves effective spatial configuration strings from game-level config (engine/games.xml <Spatial>),
// an optional deployment profile (packaged games), and optional environment variable overrides (editor/dev).
// Precedence:
//   - Packaged game (profile != nullptr): profile (when regionSize is non-empty) -> game-level <Spatial>.
//   - Editor-hosted game (profile == nullptr): environment overrides -> game-level <Spatial>.
// Setting envOverride.regionSize to "none" or "off" disables spatial streaming explicitly for diagnostics.
SpatialConfigStrings ResolveSpatialConfig(const SpatialConfigStrings& gameConfig,
                                          const SpatialConfigStrings* profileConfig,
                                          const SpatialConfigStrings* envOverride);

bool ConfigureSpatialSettings(SpatialSettings& settings, const juce::String& edge,
                              const juce::String& radius, const juce::String& shape);

using Region = engine::RegionAddress;
using RegionDocuments = std::map<Region, juce::ValueTree>;
using RegionSet = std::set<Region>;

juce::String RegionName(Region region);
std::optional<Region> ParseRegion(const juce::String& value);

class SpatialWorld final
{
public:
    using Clock = std::chrono::steady_clock;
    struct Hooks {
        std::function<juce::ValueTree()> snapshot;
        std::function<void(const juce::ValueTree&)> added;
        std::function<void(std::int64_t)> removing;
        // A region became resident / stopped being resident (once per region, after its entities came or went).
        std::function<void(Region)> regionLoaded;
        std::function<void(Region)> regionUnloaded;
    };

    SpatialWorld(engine::World& world, physics::PhysicsWorld& physics, engine::ZoneManager& zones, const GameplayStore& store, SpatialSettings settings);
    ~SpatialWorld();

    bool PrepareScene(const juce::String& scene, juce::ValueTree& source, juce::String& error);
    void Update(const std::vector<engine::DVec3>& anchors, const Hooks& hooks, bool waitForPreparation = false);
    bool PrepareCheckpoint(juce::ValueTree& state, RegionDocuments& records, juce::String& error);
    void CheckpointCommitted(const RegionDocuments& documents);
    void Reset();
    [[nodiscard]] RegionSet Interest(const std::optional<engine::DVec3>& anchor) const;
    [[nodiscard]] std::optional<Region> Locate(engine::DVec3 position) const noexcept { return grid_.Locate(position.x, position.y, position.z); }
    [[nodiscard]] std::optional<Region> Locate(double x, double y, double z) const noexcept { return grid_.Locate(x, y, z); }
    [[nodiscard]] std::optional<Region> EntityRegion(const juce::String& id) const;
    [[nodiscard]] std::map<juce::String, Region> ResidentMembership() const;
    [[nodiscard]] Message Inspect() const;
    [[nodiscard]] std::uint64_t Generation() const noexcept { return generation_; }

    // Creates a runtime entity. `id` empty: the engine makes a unique one. Otherwise that id is used, and refused when an
    // entity with it is resident; an id held by an entity in an unloaded region is the caller's to avoid (its own table).
    juce::String Create(const juce::String& name, engine::DVec3 position, const juce::String& behavior, const juce::String& id = {});
    // Creates a runtime object from an authored definition (model, material, collider, behaviors and every child part) at an
    // absolute position. Returns the root's instance id, or empty when the definition is unknown or a limit is reached.
    juce::String Spawn(const scene::ObjectDefinitionCatalog& catalog, const juce::String& definitionId, engine::DVec3 position,
                       juce::String& error);
    // Destroys a runtime-created object and everything parented under it.
    bool QueueDestroy(const juce::String& entity);
    bool Transform(const juce::String& entity, engine::DVec3 position);
    bool SubmitSurface(const juce::String& entity, scene::GeometryData* data);
    // Marks a runtime entity's generated geometry as rebuildable by its game (scene::ReconstructibleGeometry), or not.
    bool SetReconstructible(const juce::String& entity, bool reconstructible);
    // Marks a runtime entity's visual surface as deterministically reconstructed by clients (omitted from replication packets).
    bool SetClientReconstructed(const juce::String& entity, bool clientReconstructed);
    // `cooked` (optional) is collision a worker already cooked for exactly this geometry; it saves cooking on this thread.
    bool SubmitCollider(const juce::String& entity, scene::GeometryData* data, scene::GeneratedCollisionKind kind,
                        physics::PhysicsWorld::CookedCollisionPtr cooked = {});

private:
    struct Cell {
        juce::ValueTree cached;
        bool durable = false, resident = false, dirty = false;
    };
    struct Prepared {
        juce::ValueTree document;
        juce::String error;
    };
    struct Load {
        std::future<Prepared> result;
        Clock::time_point start;
    };
    struct Grouped {
        juce::ValueTree pinned;
        RegionDocuments cells;
    };

    bool Partition(const juce::ValueTree& document, Grouped& output, juce::String& error) const;
    bool Capture(juce::ValueTree& document, juce::String& error);
    void Activate(Region region, const juce::ValueTree& document, Clock::time_point start, const Hooks& hooks);
    void Unload(const RegionSet& scope, const Hooks& hooks);
    [[nodiscard]] entt::entity Find(const juce::String& id) const;
    void DestroyQueued(const Hooks& hooks);

    engine::World& world_;
    physics::PhysicsWorld& physics_;
    engine::ZoneManager& zones_;
    const GameplayStore& store_;
    const engine::RegionGrid grid_;
    const int radius_;
    const engine::RegionNeighborhood neighborhood_;
    juce::String scene_, error_;
    std::map<Region, Cell> cells_;
    std::map<Region, Load> pending_;
    std::set<juce::String> destruction_, managed_;
    std::uint64_t generation_ = 0, loads_ = 0, unloads_ = 0, created_ = 0, destroyed_ = 0;
    std::uint64_t loadMicros_ = 0, unloadMicros_ = 0, createMicros_ = 0, geometryMicros_ = 0, submissions_ = 0;
};
} // namespace ce::gameplay
