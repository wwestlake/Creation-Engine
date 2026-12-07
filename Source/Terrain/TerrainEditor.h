#pragma once

#include <JuceHeader.h>

#include "Physics/PhysicsWorld.h"
#include "Render/TerrainDebug.h"
#include "Scene/FieldGeometry.h"
#include "Scene/GeneratedGeometry.h"
#include "engine/job_scheduler.h"
#include "engine/terrain_lod.h"
#include "engine/terrain_volume.h"
#include "engine/world.h"

#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <set>

namespace ce { class ViewportComponent; }

namespace ce::terrain
{
// The editor's terrain tool: one authored terrain (a TerrainVolume) shown in the scene viewport, edited with brushes, inspected
// through debug views, and saved as a project asset.
//
// Everything it shows is built by existing engine pieces: chunks are meshed by MeshScalarField on the job scheduler, through
// scene::BuildFieldGeometry (the function the authoritative field path uses), carry the project's material by name (a material
// graph asset, Step 11), level of detail comes from the shared TerrainLodPlanner with flanges at seams, and collision is cooked
// from the surface alone and installed on the chunk entity, ready for the physics world when the scene plays. Every change to
// the terrain, from a brush or from a FRust script, goes through Edit(): one validated path that updates the volume, marks the
// chunks it touched and rebuilds exactly those (geometry, material blend and collision together), installing results in
// submission order.
//
// Chunk entities are editor tooling state (scene::TerrainChunk): scene saves skip them, and a Play start or stop that rebuilds
// the world does not lose them, because this class re-installs what it holds on its next tick.
//
// Message thread only.
struct Brush
{
    engine::TerrainBrushOp op = engine::TerrainBrushOp::raise;
    double radius = 6.0;
    double strengthPerSecond = 6.0;       // raise/lower: metres per second at the centre; smooth/flatten: blend per second
    std::uint16_t material = 0;
};

struct Config
{
    engine::TerrainVolume::Layout layout;
    engine::TerrainGenerator generator;
    engine::LodPolicy lod{64.0, 4, 0.15};
    juce::String material;                // name of a material (graph asset) for the surface; empty for the default
};

class TerrainEditor final : private juce::Timer
{
public:
    TerrainEditor(engine::World& world, physics::PhysicsWorld& physics, ViewportComponent& viewport);
    ~TerrainEditor() override;

    // Generates a new terrain, replacing any current one. Returns false and sets `error` for an invalid configuration.
    bool Create(const Config& config, juce::String& error);
    // Replaces the terrain with a saved volume (Serialize), keeping the current level-of-detail and material settings.
    bool Load(const std::uint8_t* data, std::size_t size, juce::String& error);
    [[nodiscard]] std::vector<std::uint8_t> Serialize() const;
    void Clear();
    [[nodiscard]] bool HasTerrain() const noexcept { return volume_ != nullptr; }

    // The one edit path. Validates, applies, marks and queues the affected chunks. Returns false and sets `error` on a refusal.
    bool Edit(const engine::TerrainEdit& edit, std::string& error);
    [[nodiscard]] std::optional<double> Raycast(const engine::DVec3& origin, const engine::DVec3& direction, double maxDistance) const;
    // Surface height (metres, absolute) of the terrain above (x, z), or nullopt where there is none.
    [[nodiscard]] std::optional<double> HeightAt(double x, double z) const;

    // Brush tool: the pointer is the viewport's mouse ray. While the button is down the brush applies every tick.
    void SetBrush(const Brush& brush) { brush_ = brush; }
    [[nodiscard]] const Brush& GetBrush() const noexcept { return brush_; }
    void SetBrushActive(bool active);
    [[nodiscard]] bool BrushActive() const noexcept { return brushActive_; }
    // Returns true when the tool consumed the event (so the viewport does not select).
    bool Pointer(const engine::DVec3& origin, const engine::DVec3& direction, bool down);
    void Hover(const engine::DVec3& origin, const engine::DVec3& direction);

    void SetLod(const engine::LodPolicy& policy, bool frozen);
    [[nodiscard]] engine::LodPolicy GetLod() const noexcept { return lod_; }
    [[nodiscard]] bool LodFrozen() const noexcept { return lodFrozen_; }
    void SetMaterial(const juce::String& name);
    [[nodiscard]] const juce::String& Material() const noexcept { return material_; }
    // Where the level of detail is measured from; defaults to the middle of the volume.
    void SetViewer(std::function<engine::DVec3()> viewer) { viewer_ = std::move(viewer); }

    // Debug views.
    void SetDebug(render::TerrainDebugMode mode, bool collisionOverlay, bool chunkBounds);
    [[nodiscard]] render::TerrainDebugMode DebugMode() const noexcept { return mode_; }

    // Waits for every queued chunk to be built and installed. For automation and tests.
    void WaitForIdle();
    // Everything the panel and automation read: layout, counts, triangle totals, timings, queue, debug and brush state.
    [[nodiscard]] juce::var Inspect() const;
    [[nodiscard]] const engine::TerrainVolume* Volume() const noexcept { return volume_.get(); }
    // A chunk's installed state, for verification: nullptr when it has no mesh.
    struct ChunkInfo { scene::Geometry surface, collision; int level = -1; engine::LodSeams seams; entt::entity entity = entt::null; };
    [[nodiscard]] std::optional<ChunkInfo> ChunkAt(const engine::TerrainChunkCoord& c) const;
    [[nodiscard]] std::size_t PendingBuilds() const noexcept { return pending_; }

private:
    struct Record
    {
        engine::TerrainChunkCoord coord;
        entt::entity entity = entt::null;
        int level = -1;
        engine::LodSeams seams;
        scene::Geometry surface, collision;
        physics::PhysicsWorld::CookedCollisionPtr cooked;
        scene::TerrainChunk info;
        std::uint64_t requested = 0;
        double meshMicros = 0.0, cookMicros = 0.0;
    };
    struct BuildInput
    {
        std::vector<float> values;
        std::vector<std::uint16_t> materials;
        engine::FieldChunk chunk;
    };

    void timerCallback() override;
    void Tick();
    void UpdateLod();
    void Begin(std::unique_ptr<engine::TerrainVolume> volume, const engine::LodPolicy& lod, const juce::String& material);
    void Dispatch(const engine::TerrainChunkCoord& coord);
    void Install(Record& record, std::uint64_t serial, int level, const engine::LodSeams& seams, scene::FieldGeometry&& built);
    void Reinstall(Record& record);
    void PlaceEntity(Record& record);
    void RemoveEntities();
    void PublishDebug();
    void ApplyBrush(double seconds);
    engine::DVec3 Viewer() const;

    engine::World& world_;
    physics::PhysicsWorld& physics_;
    ViewportComponent& viewport_;
    std::unique_ptr<engine::TerrainVolume> volume_;
    std::map<engine::TerrainChunkCoord, Record> chunks_;
    std::unique_ptr<engine::TerrainLodPlanner> planner_;
    engine::JobScheduler jobs_{2};
    std::set<engine::TerrainChunkCoord> needs_;
    std::size_t pending_ = 0;
    std::uint64_t epoch_ = 0;
    engine::LodPolicy lod_{64.0, 4, 0.15};
    bool lodFrozen_ = false;
    juce::String material_;
    std::function<engine::DVec3()> viewer_;
    render::TerrainDebugMode mode_ = render::TerrainDebugMode::shaded;
    bool collisionOverlay_ = false, chunkBounds_ = false, debugDirty_ = true;
    Brush brush_;
    bool brushActive_ = false, brushDown_ = false;
    std::optional<engine::DVec3> hover_;
    double lastTick_ = 0.0;
    int tickCount_ = 0;
    // Statistics.
    std::uint64_t edits_ = 0, rejectedEdits_ = 0, builds_ = 0, failures_ = 0;
    double lastMeshMicros_ = 0.0, maxMeshMicros_ = 0.0, totalMeshMicros_ = 0.0, lastCookMicros_ = 0.0, lastEditMicros_ = 0.0;
    juce::String lastError_;
    std::deque<double> recentMeshMicros_;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(TerrainEditor)
};
} // namespace ce::terrain
