#include "Terrain/TerrainEditor.h"

#include "Render/ViewportComponent.h"
#include "Scene/FieldGeometry.h"
#include "engine/core_components.h"

#include <algorithm>
#include <chrono>
#include <cmath>

namespace ce::terrain
{
namespace
{
double NowSeconds() { return juce::Time::getMillisecondCounterHiRes() * 0.001; }
std::int64_t Handle(entt::entity entity) { return static_cast<std::int64_t>(entt::to_integral(entity)); }
constexpr std::size_t buildsPerTick = 6;       // chunks extracted and queued per timer tick, nearest first
constexpr int lodEveryTicks = 3;               // the level-of-detail planner runs at a third of the timer rate

engine::TerrainLodPlanner::Coord ToPlanner(const engine::TerrainChunkCoord& c) { return {c.x, c.y, c.z}; }
engine::TerrainChunkCoord FromPlanner(const engine::TerrainLodPlanner::Coord& c)
{
    return {static_cast<int>(std::get<0>(c)), static_cast<int>(std::get<1>(c)), static_cast<int>(std::get<2>(c))};
}

int MaximumLevels(int chunkCells)
{
    int levels = 1;
    while ((chunkCells >> levels) >= 4) ++levels;
    return levels;
}

std::array<float, 3> LevelColour(int level)
{
    static const std::array<std::array<float, 3>, 5> colours{{{0.20f, 0.80f, 0.30f}, {0.90f, 0.85f, 0.20f}, {0.95f, 0.50f, 0.15f}, {0.85f, 0.20f, 0.20f}, {0.70f, 0.30f, 0.85f}}};
    return colours[static_cast<std::size_t>(std::clamp(level, 0, 4))];
}
} // namespace

TerrainEditor::TerrainEditor(engine::World& world, physics::PhysicsWorld& physics, ViewportComponent& viewport)
    : world_(world), physics_(physics), viewport_(viewport)
{
    startTimerHz(30);
}

TerrainEditor::~TerrainEditor()
{
    stopTimer();
    jobs_.Drain();
    RemoveEntities();
}

engine::DVec3 TerrainEditor::Viewer() const
{
    if (viewer_) return viewer_();
    if (volume_) {
        const auto& layout = volume_->GetLayout();
        const double size = volume_->ChunkSize();
        return {layout.origin.x + layout.chunks[0] * size * 0.5, layout.origin.y + layout.chunks[1] * size * 0.5, layout.origin.z + layout.chunks[2] * size * 0.5};
    }
    return {};
}

void TerrainEditor::RemoveEntities()
{
    for (auto& [coord, record] : chunks_) {
        if (record.entity == entt::null) continue;
        bool valid = false;
        {
            std::lock_guard lock(world_.RegistryMutex());
            valid = world_.Registry().valid(record.entity);
        }
        if (valid) {
            physics_.ReplaceGeneratedCollision(world_, Handle(record.entity), nullptr);
            std::lock_guard lock(world_.RegistryMutex());
            if (world_.Registry().valid(record.entity)) world_.Registry().destroy(record.entity);
        }
        record.entity = entt::null;
    }
}

void TerrainEditor::Clear()
{
    ++epoch_;        // anything still running delivers into a stale epoch and is dropped
    jobs_.Drain();
    RemoveEntities();
    chunks_.clear();
    needs_.clear();
    planner_.reset();
    volume_.reset();
    pending_ = 0;
    debugDirty_ = true;
    viewport_.SetFarPlane(100.0f);
    PublishDebug();
    viewport_.MarkFrameSnapshotDirty();
}

bool TerrainEditor::Create(const Config& config, juce::String& error)
{
    std::string message;
    if (!engine::TerrainVolume::Validate(config.layout, message)) { error = juce::String(message); return false; }
    auto volume = std::make_unique<engine::TerrainVolume>(config.layout);
    volume->Generate(config.generator);
    Begin(std::move(volume), config.lod, config.material);
    return true;
}

void TerrainEditor::Begin(std::unique_ptr<engine::TerrainVolume> volume, const engine::LodPolicy& lod, const juce::String& material)
{
    Clear();
    volume_ = std::move(volume);
    const auto& layout = volume_->GetLayout();
    lod_ = lod;
    lod_.levels = std::clamp(lod_.levels, 1, MaximumLevels(layout.chunkCells));
    material_ = material;
    planner_ = std::make_unique<engine::TerrainLodPlanner>(lod_, layout.spacing, layout.chunkCells, layout.origin);
    // The camera must see the whole terrain from outside it: the volume's diagonal, with room to stand back.
    const double sx = (volume_->SampleCounts()[0] - 1) * static_cast<double>(layout.spacing), sy = (volume_->SampleCounts()[1] - 1) * static_cast<double>(layout.spacing),
                 sz = (volume_->SampleCounts()[2] - 1) * static_cast<double>(layout.spacing);
    viewport_.SetFarPlane(static_cast<float>(std::clamp(std::sqrt(sx * sx + sy * sy + sz * sz) * 2.5, 100.0, 50000.0)));
    for (const auto& c : volume_->AllChunks()) { chunks_[c].coord = c; chunks_[c].info = {c.x, c.y, c.z, 0, 0, 0, 0, 0}; }
    edits_ = rejectedEdits_ = builds_ = failures_ = 0;
    lastMeshMicros_ = maxMeshMicros_ = totalMeshMicros_ = lastCookMicros_ = 0.0;
    recentMeshMicros_.clear();
    lastError_.clear();
    debugDirty_ = true;
}

bool TerrainEditor::Load(const std::uint8_t* data, std::size_t size, juce::String& error)
{
    engine::TerrainVolume loaded{engine::TerrainVolume::Layout{}};
    std::string message;
    if (!loaded.Deserialize(data, size, message)) { error = juce::String(message); return false; }
    Begin(std::make_unique<engine::TerrainVolume>(std::move(loaded)), lod_, material_);
    return true;
}

std::vector<std::uint8_t> TerrainEditor::Serialize() const
{
    return volume_ ? volume_->Serialize() : std::vector<std::uint8_t>{};
}

bool TerrainEditor::Edit(const engine::TerrainEdit& edit, std::string& error)
{
    if (!volume_) { error = "There is no terrain to edit."; ++rejectedEdits_; return false; }
    const auto start = std::chrono::steady_clock::now();
    std::vector<engine::TerrainChunkCoord> affected;
    if (!volume_->Apply(edit, affected, error)) { ++rejectedEdits_; lastError_ = juce::String(error); return false; }
    for (const auto& c : affected) needs_.insert(c);
    ++edits_;
    lastEditMicros_ = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count();
    return true;
}

std::optional<double> TerrainEditor::Raycast(const engine::DVec3& origin, const engine::DVec3& direction, double maxDistance) const
{
    return volume_ ? volume_->Raycast(origin, direction, maxDistance) : std::nullopt;
}

std::optional<double> TerrainEditor::HeightAt(double x, double z) const
{
    if (!volume_) return std::nullopt;
    const auto& layout = volume_->GetLayout();
    const double top = layout.origin.y + (volume_->SampleCounts()[1] - 1) * static_cast<double>(layout.spacing);
    const auto hit = volume_->Raycast({x, top, z}, {0.0, -1.0, 0.0}, top - layout.origin.y);
    return hit ? std::optional<double>(top - *hit) : std::nullopt;
}

void TerrainEditor::SetBrushActive(bool active)
{
    brushActive_ = active;
    if (!active) { brushDown_ = false; hover_.reset(); debugDirty_ = true; }
}

bool TerrainEditor::Pointer(const engine::DVec3& origin, const engine::DVec3& direction, bool down)
{
    if (!brushActive_ || !volume_) return false;
    const auto hit = volume_->Raycast(origin, direction, 4000.0);
    if (hit) hover_ = engine::DVec3{origin.x + direction.x * *hit, origin.y + direction.y * *hit, origin.z + direction.z * *hit};
    brushDown_ = down;
    debugDirty_ = true;
    return true;
}

void TerrainEditor::Hover(const engine::DVec3& origin, const engine::DVec3& direction)
{
    if (!brushActive_ || !volume_) return;
    const auto hit = volume_->Raycast(origin, direction, 4000.0);
    if (hit) hover_ = engine::DVec3{origin.x + direction.x * *hit, origin.y + direction.y * *hit, origin.z + direction.z * *hit};
    else hover_.reset();
    debugDirty_ = true;
}

void TerrainEditor::ApplyBrush(double seconds)
{
    if (!brushDown_ || !hover_ || !volume_) return;
    engine::TerrainEdit edit;
    edit.op = brush_.op;
    edit.centre = *hover_;
    edit.radius = brush_.radius;
    edit.material = brush_.material;
    edit.strength = std::min(brush_.strengthPerSecond * seconds, engine::terrainMaximumStrength);
    std::string error;
    Edit(edit, error);
}

void TerrainEditor::SetLod(const engine::LodPolicy& policy, bool frozen)
{
    lod_ = policy;
    if (volume_) lod_.levels = std::clamp(lod_.levels, 1, MaximumLevels(volume_->GetLayout().chunkCells));
    lodFrozen_ = frozen;
    if (volume_) {
        // A new policy replaces the planner, so every chunk is measured afresh and rebuilt where its level changes.
        planner_ = std::make_unique<engine::TerrainLodPlanner>(lod_, volume_->GetLayout().spacing, volume_->GetLayout().chunkCells, volume_->GetLayout().origin);
        for (const auto& c : volume_->AllChunks()) needs_.insert(c);
    }
}

void TerrainEditor::SetMaterial(const juce::String& name)
{
    if (material_ == name) return;
    material_ = name;
    if (volume_) for (const auto& c : volume_->AllChunks()) needs_.insert(c);   // the name is part of the geometry
}

void TerrainEditor::SetDebug(render::TerrainDebugMode mode, bool collisionOverlay, bool chunkBounds)
{
    mode_ = mode;
    collisionOverlay_ = collisionOverlay;
    chunkBounds_ = chunkBounds;
    debugDirty_ = true;
}

void TerrainEditor::timerCallback() { Tick(); }

void TerrainEditor::UpdateLod()
{
    if (!planner_ || !volume_) return;
    std::vector<engine::TerrainLodPlanner::Coord> resident;
    for (const auto& c : volume_->AllChunks()) resident.push_back(ToPlanner(c));
    // A frozen level of detail keeps the levels already chosen: the planner is not run again, so nothing is re-measured.
    if (lodFrozen_ && planner_->Size() > 0) return;
    const auto viewer = Viewer();
    for (const auto& change : planner_->Update(viewer, resident)) needs_.insert(FromPlanner(change.coord));
}

void TerrainEditor::Dispatch(const engine::TerrainChunkCoord& coord)
{
    auto found = chunks_.find(coord);
    if (found == chunks_.end() || !volume_ || !planner_) return;
    auto& record = found->second;
    const int level = std::max(0, planner_->LevelOf(ToPlanner(coord)));
    const auto neighbours = planner_->NeighboursOfCurrent(ToPlanner(coord));
    const auto faces = engine::LodSkirtFaces(level, neighbours);
    const double depth = engine::LodSkirtDepth(volume_->GetLayout().spacing, level, neighbours);
    auto input = std::make_shared<BuildInput>();
    if (!volume_->ExtractChunk(coord, level, input->values, input->materials, input->chunk)) {
        ++failures_;
        lastError_ = "A chunk could not be sampled at level " + juce::String(level) + ".";
        return;
    }
    input->chunk.skirtFaces = faces;
    input->chunk.skirtDepth = static_cast<float>(depth);
    const auto serial = ++record.requested;
    const auto epoch = epoch_;
    ++pending_;
    jobs_.Submit<scene::FieldGeometry>(0,
        [input, material = material_.toStdString()](const engine::JobCancellation& cancel) -> scene::FieldGeometry {
            if (cancel.Requested()) return {};
            return scene::BuildFieldGeometry(input->chunk, material);
        },
        [this, coord, serial, level, faces, epoch](scene::FieldGeometry&& built) {
            if (pending_ > 0) --pending_;
            if (epoch != epoch_) return;
            const auto it = chunks_.find(coord);
            if (it == chunks_.end()) return;
            Install(it->second, serial, level, static_cast<int>(faces), std::move(built));
        },
        [this, epoch](const std::string& message) {
            if (pending_ > 0) --pending_;
            if (epoch != epoch_) return;
            ++failures_;
            lastError_ = juce::String(message);
        });
}

void TerrainEditor::Install(Record& record, std::uint64_t serial, int level, int skirtFaces, scene::FieldGeometry&& built)
{
    if (serial < record.requested) return;   // a newer build of this chunk is on its way
    record.level = level;
    record.skirtFaces = skirtFaces;
    record.surface = built.empty ? nullptr : built.surface;
    record.collision = built.empty ? nullptr : built.collision;
    record.cooked = std::move(built.cooked);
    record.meshMicros = built.meshMicros;
    record.cookMicros = built.cookMicros;
    record.info = {record.coord.x, record.coord.y, record.coord.z, level, skirtFaces,
                   static_cast<std::uint32_t>(built.surfaceTriangles), static_cast<std::uint32_t>(built.flangeTriangles),
                   record.collision ? static_cast<std::uint32_t>(record.collision->indices.size() / 3) : 0u};
    ++builds_;
    lastMeshMicros_ = built.meshMicros;
    lastCookMicros_ = built.cookMicros;
    maxMeshMicros_ = std::max(maxMeshMicros_, built.meshMicros);
    totalMeshMicros_ += built.meshMicros;
    recentMeshMicros_.push_back(built.meshMicros + built.cookMicros);
    if (recentMeshMicros_.size() > 64) recentMeshMicros_.pop_front();
    PlaceEntity(record);
    debugDirty_ = true;
    viewport_.MarkFrameSnapshotDirty();
}

void TerrainEditor::PlaceEntity(Record& record)
{
    // A chunk with no ground (all air or all solid) has no entity at all: nothing to draw, nothing for physics.
    if (!record.surface) {
        if (record.entity != entt::null) {
            bool valid = false;
            {
                std::lock_guard lock(world_.RegistryMutex());
                valid = world_.Registry().valid(record.entity);
            }
            if (valid) {
                physics_.ReplaceGeneratedCollision(world_, Handle(record.entity), nullptr);
                std::lock_guard lock(world_.RegistryMutex());
                if (world_.Registry().valid(record.entity)) world_.Registry().destroy(record.entity);
            }
            record.entity = entt::null;
        }
        return;
    }
    const auto origin = volume_ ? volume_->ChunkOrigin(record.coord) : engine::DVec3{};
    {
        std::lock_guard lock(world_.RegistryMutex());
        auto& registry = world_.Registry();
        if (!registry.valid(record.entity)) record.entity = registry.create();
        auto& transform = registry.get_or_emplace<engine::Transform>(record.entity);
        transform.position = {static_cast<float>(origin.x), static_cast<float>(origin.y), static_cast<float>(origin.z)};
        registry.emplace_or_replace<scene::TerrainChunk>(record.entity, record.info);
        if (record.surface) registry.emplace_or_replace<scene::GeneratedSurface>(record.entity, scene::GeneratedSurface{record.surface});
        else registry.remove<scene::GeneratedSurface>(record.entity);
    }
    scene::GeneratedCollider collider{record.collision, scene::GeneratedCollisionKind::staticTriangles};
    if (!physics_.ReplaceGeneratedCollision(world_, Handle(record.entity), record.collision ? &collider : nullptr, record.cooked)) {
        ++failures_;
        lastError_ = "Physics rejected the collision of chunk " + juce::String(record.coord.x) + "," + juce::String(record.coord.y) + "," + juce::String(record.coord.z) + ".";
    }
}

void TerrainEditor::Reinstall(Record& record) { PlaceEntity(record); }

void TerrainEditor::Tick()
{
    const double now = NowSeconds();
    const double seconds = lastTick_ > 0.0 ? std::min(now - lastTick_, 0.25) : 1.0 / 30.0;
    lastTick_ = now;
    ++tickCount_;
    jobs_.PumpCompletions();
    if (!volume_) { if (debugDirty_) PublishDebug(); return; }

    ApplyBrush(seconds);
    if (tickCount_ % lodEveryTicks == 0 || planner_->Size() == 0) UpdateLod();
    for (const auto& c : volume_->TakeDirty()) needs_.insert(c);

    // Nearest chunks first, so what is under the pointer or the camera updates before what is far away.
    if (!needs_.empty()) {
        const auto viewer = Viewer();
        std::vector<engine::TerrainChunkCoord> order(needs_.begin(), needs_.end());
        std::sort(order.begin(), order.end(), [&](const auto& a, const auto& b) {
            const auto da = volume_->ChunkCentre(a), db = volume_->ChunkCentre(b);
            return engine::Length(da - viewer) < engine::Length(db - viewer);
        });
        const std::size_t limit = std::min(order.size(), buildsPerTick);
        for (std::size_t i = 0; i < limit; ++i) { Dispatch(order[i]); needs_.erase(order[i]); }
    }

    // A Play start or stop rebuilds the world; chunk entities that were lost are put back from what is held.
    if (tickCount_ % 15 == 0) {
        for (auto& [coord, record] : chunks_) {
            if (!record.surface) continue;
            bool intact = false;
            {
                std::lock_guard lock(world_.RegistryMutex());
                intact = world_.Registry().valid(record.entity) && world_.Registry().all_of<scene::GeneratedSurface>(record.entity);
            }
            if (!intact) { record.entity = entt::null; Reinstall(record); viewport_.MarkFrameSnapshotDirty(); }
        }
    }
    if (debugDirty_) PublishDebug();
}

void TerrainEditor::PublishDebug()
{
    render::TerrainDebugState state;
    state.mode = mode_;
    state.collisionOverlay = collisionOverlay_ || mode_ == render::TerrainDebugMode::collision;
    if (volume_ && chunkBounds_) {
        const double size = volume_->ChunkSize();
        for (const auto& [coord, record] : chunks_) {
            if (!record.surface) continue;
            const auto o = volume_->ChunkOrigin(coord);
            const auto colour = mode_ == render::TerrainDebugMode::levelOfDetail || mode_ == render::TerrainDebugMode::wireframe ? LevelColour(record.level) : std::array<float, 3>{0.95f, 0.95f, 0.30f};
            const float x0 = static_cast<float>(o.x), y0 = static_cast<float>(o.y), z0 = static_cast<float>(o.z);
            const float x1 = x0 + static_cast<float>(size), y1 = y0 + static_cast<float>(size), z1 = z0 + static_cast<float>(size);
            const float corner[8][3] = {{x0, y0, z0}, {x1, y0, z0}, {x1, y0, z1}, {x0, y0, z1}, {x0, y1, z0}, {x1, y1, z0}, {x1, y1, z1}, {x0, y1, z1}};
            static const int edge[12][2] = {{0, 1}, {1, 2}, {2, 3}, {3, 0}, {4, 5}, {5, 6}, {6, 7}, {7, 4}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};
            for (const auto& e : edge)
                state.lines.push_back({{corner[e[0]][0], corner[e[0]][1], corner[e[0]][2]}, {corner[e[1]][0], corner[e[1]][1], corner[e[1]][2]}, {colour[0], colour[1], colour[2]}});
        }
    }
    if (brushActive_ && hover_) {
        const int segments = 40;
        const float cx = static_cast<float>(hover_->x), cy = static_cast<float>(hover_->y), cz = static_cast<float>(hover_->z), r = static_cast<float>(brush_.radius);
        for (int i = 0; i < segments; ++i) {
            const float a0 = 6.2831853f * i / segments, a1 = 6.2831853f * (i + 1) / segments;
            state.lines.push_back({{cx + r * std::cos(a0), cy + 0.1f, cz + r * std::sin(a0)}, {cx + r * std::cos(a1), cy + 0.1f, cz + r * std::sin(a1)}, {1.0f, 0.4f, 0.1f}});
        }
        state.lines.push_back({{cx, cy, cz}, {cx, cy + r * 0.5f, cz}, {1.0f, 0.4f, 0.1f}});
    }
    viewport_.SetTerrainDebug(std::move(state));
    debugDirty_ = false;
}

void TerrainEditor::WaitForIdle()
{
    for (int guard = 0; guard < 2000; ++guard) {
        jobs_.PumpCompletions();
        Tick();
        if (needs_.empty() && pending_ == 0 && volume_ && volume_->DirtyCount() == 0) {
            jobs_.Drain();
            Tick();
            if (needs_.empty() && pending_ == 0) return;
        }
        juce::Thread::sleep(2);
    }
}

std::optional<TerrainEditor::ChunkInfo> TerrainEditor::ChunkAt(const engine::TerrainChunkCoord& c) const
{
    const auto it = chunks_.find(c);
    if (it == chunks_.end() || !it->second.surface) return std::nullopt;
    return ChunkInfo{it->second.surface, it->second.collision, it->second.level, it->second.skirtFaces, it->second.entity};
}

juce::var TerrainEditor::Inspect() const
{
    auto* root = new juce::DynamicObject();
    root->setProperty("hasTerrain", volume_ != nullptr);
    root->setProperty("edits", static_cast<juce::int64>(edits_));
    root->setProperty("rejectedEdits", static_cast<juce::int64>(rejectedEdits_));
    root->setProperty("builds", static_cast<juce::int64>(builds_));
    root->setProperty("failures", static_cast<juce::int64>(failures_));
    root->setProperty("lastError", lastError_);
    root->setProperty("material", material_);
    root->setProperty("pendingBuilds", static_cast<int>(pending_));
    root->setProperty("queuedChunks", static_cast<int>(needs_.size()));
    if (!volume_) return juce::var(root);

    const auto& layout = volume_->GetLayout();
    auto* layoutObject = new juce::DynamicObject();
    layoutObject->setProperty("chunksX", layout.chunks[0]);
    layoutObject->setProperty("chunksY", layout.chunks[1]);
    layoutObject->setProperty("chunksZ", layout.chunks[2]);
    layoutObject->setProperty("chunkCells", layout.chunkCells);
    layoutObject->setProperty("spacing", static_cast<double>(layout.spacing));
    layoutObject->setProperty("samples", static_cast<juce::int64>(volume_->SampleCount()));
    layoutObject->setProperty("fieldBytes", static_cast<juce::int64>(volume_->SampleCount() * (sizeof(float) + sizeof(std::uint16_t))));
    root->setProperty("layout", juce::var(layoutObject));

    std::uint64_t surface = 0, flange = 0, collision = 0, vertices = 0;
    int meshed = 0, empty = 0;
    int perLevel[8] = {};
    for (const auto& [coord, record] : chunks_) {
        if (record.level < 0) continue;
        if (!record.surface) { ++empty; continue; }
        ++meshed;
        surface += record.info.surfaceTriangles;
        flange += record.info.flangeTriangles;
        collision += record.info.collisionTriangles;
        vertices += record.surface->vertices.size();
        ++perLevel[std::clamp(record.level, 0, 7)];
    }
    auto* counts = new juce::DynamicObject();
    counts->setProperty("chunks", static_cast<int>(chunks_.size()));
    counts->setProperty("meshed", meshed);
    counts->setProperty("empty", empty);
    counts->setProperty("surfaceTriangles", static_cast<juce::int64>(surface));
    counts->setProperty("flangeTriangles", static_cast<juce::int64>(flange));
    counts->setProperty("collisionTriangles", static_cast<juce::int64>(collision));
    counts->setProperty("vertices", static_cast<juce::int64>(vertices));
    juce::Array<juce::var> levels;
    for (int i = 0; i < std::min(lod_.levels, 8); ++i) levels.add(perLevel[i]);
    counts->setProperty("chunksPerLevel", levels);
    root->setProperty("counts", juce::var(counts));

    auto* timing = new juce::DynamicObject();
    timing->setProperty("lastMeshMicros", lastMeshMicros_);
    timing->setProperty("meanMeshMicros", builds_ > 0 ? totalMeshMicros_ / static_cast<double>(builds_) : 0.0);
    timing->setProperty("maxMeshMicros", maxMeshMicros_);
    timing->setProperty("lastCookMicros", lastCookMicros_);
    timing->setProperty("lastEditMicros", lastEditMicros_);
    juce::Array<juce::var> recent;
    for (const auto micros : recentMeshMicros_) recent.add(micros);
    timing->setProperty("recentBuildMicros", recent);
    const auto stats = jobs_.Stats();
    timing->setProperty("jobsSubmitted", static_cast<juce::int64>(stats.submitted));
    timing->setProperty("jobsQueued", static_cast<int>(stats.queued));
    timing->setProperty("jobsRunning", static_cast<int>(stats.running));
    root->setProperty("timing", juce::var(timing));

    auto* lod = new juce::DynamicObject();
    lod->setProperty("baseDistance", lod_.baseDistance);
    lod->setProperty("levels", lod_.levels);
    lod->setProperty("hysteresis", lod_.hysteresis);
    lod->setProperty("frozen", lodFrozen_);
    root->setProperty("lod", juce::var(lod));

    auto* debug = new juce::DynamicObject();
    debug->setProperty("mode", static_cast<int>(mode_));
    debug->setProperty("collisionOverlay", collisionOverlay_);
    debug->setProperty("chunkBounds", chunkBounds_);
    root->setProperty("debug", juce::var(debug));

    auto* brush = new juce::DynamicObject();
    brush->setProperty("active", brushActive_);
    brush->setProperty("op", static_cast<int>(brush_.op));
    brush->setProperty("radius", brush_.radius);
    brush->setProperty("strengthPerSecond", brush_.strengthPerSecond);
    brush->setProperty("material", static_cast<int>(brush_.material));
    root->setProperty("brush", juce::var(brush));
    return juce::var(root);
}
} // namespace ce::terrain
