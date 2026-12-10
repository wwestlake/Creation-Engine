#include "Terrain/TerrainVerification.h"

#include "Render/ViewportComponent.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <vector>

namespace ce::terrain
{
namespace
{
double Now() { return juce::Time::getMillisecondCounterHiRes() * 0.001; }
constexpr double stepTimeoutSeconds = 150.0;

struct ViewSpec { const char* name; render::TerrainDebugMode mode; bool bounds; bool collision; };
const ViewSpec views[] = {
    {"02_wireframe", render::TerrainDebugMode::wireframe, false, false},
    {"03_normals", render::TerrainDebugMode::normals, false, false},
    {"04_geological_materials", render::TerrainDebugMode::materials, false, false},
    {"05_chunks_with_bounds", render::TerrainDebugMode::chunks, true, false},
    {"06_level_of_detail", render::TerrainDebugMode::levelOfDetail, true, false},
    {"07_collision_geometry", render::TerrainDebugMode::collision, false, true},
};
}

TerrainVerification::TerrainVerification(Context context) : c_(std::move(context))
{
    c_.output.createDirectory();
    BuildSteps();
    stepStarted_ = Now();
    startTimerHz(20);
}

TerrainVerification::~TerrainVerification() { stopTimer(); }

void TerrainVerification::Check(bool ok, const juce::String& what, const juce::String& detail)
{
    auto* object = new juce::DynamicObject();
    object->setProperty("check", what);
    object->setProperty("ok", ok);
    if (detail.isNotEmpty()) object->setProperty("detail", detail);
    checks_.add(juce::var(object));
    if (!ok) { allOk_ = false; juce::Logger::writeToLog("Terrain verification FAILED: " + what + (detail.isNotEmpty() ? " (" + detail + ")" : juce::String())); }
}

bool TerrainVerification::WaitFrames(int frames)
{
    if (++waited_ < frames) return false;
    waited_ = 0;
    return true;
}

bool TerrainVerification::Capture(const juce::String& name)
{
    if (!capturePending_) {
        capturePending_ = true;
        captureDone_ = false;
        const auto file = c_.output.getChildFile(name + ".png");
        c_.viewport.CaptureFrame([this, file](juce::Image image) {
            file.deleteFile();
            juce::FileOutputStream stream(file);
            if (stream.openedOk()) juce::PNGImageFormat().writeImageToStream(image, stream);
            captureDone_ = true;
        });
        return false;
    }
    if (!captureDone_) return false;
    capturePending_ = false;
    captures_.add(name + ".png");
    return true;
}

std::size_t TerrainVerification::Level0Triangles() const
{
    const auto* volume = c_.editor.Volume();
    if (volume == nullptr) return 0;
    const double size = volume->ChunkSize();
    std::vector<float> values;
    std::vector<std::uint16_t> materials;
    engine::FieldChunk chunk;
    if (!volume->ExtractChunk({static_cast<int>(aim_.x / size), 0, static_cast<int>(aim_.z / size)}, 0, values, materials, chunk)) return 0;
    engine::FieldMesh mesh;
    std::string error;
    return engine::MeshScalarField(chunk, mesh, error) ? mesh.indices.size() / 3 : 0;
}

juce::var TerrainVerification::Recount() const
{
    std::size_t entities = 0, surfaceTriangles = 0, colliderTriangles = 0, missing = 0;
    {
        std::lock_guard lock(c_.world.RegistryMutex());
        auto& registry = c_.world.Registry();
        for (const auto entity : registry.view<scene::TerrainChunk>()) {
            ++entities;
            const auto* surface = registry.try_get<scene::GeneratedSurface>(entity);
            const auto* collider = registry.try_get<scene::GeneratedCollider>(entity);
            if (surface == nullptr || !surface->data) ++missing; else surfaceTriangles += surface->data->indices.size() / 3;
            if (collider != nullptr && collider->data) colliderTriangles += collider->data->indices.size() / 3;
        }
    }
    auto* object = new juce::DynamicObject();
    object->setProperty("entities", static_cast<juce::int64>(entities));
    object->setProperty("surfaceTriangles", static_cast<juce::int64>(surfaceTriangles));
    object->setProperty("colliderTriangles", static_cast<juce::int64>(colliderTriangles));
    object->setProperty("entitiesWithoutSurface", static_cast<juce::int64>(missing));
    return juce::var(object);
}

void TerrainVerification::Finish()
{
    if (finishedCalled_) return;
    finishedCalled_ = true;
    stopTimer();
    auto* report = new juce::DynamicObject();
    report->setProperty("ok", allOk_);
    report->setProperty("checks", checks_);
    juce::Array<juce::var> files;
    for (const auto& name : captures_) files.add(name);
    report->setProperty("captures", files);
    report->setProperty("facts", juce::var(facts_.get()));
    report->setProperty("terrain", c_.editor.Inspect());
    report->setProperty("recount", Recount());
    report->setProperty("panelStats", c_.panel.StatsText());
    c_.output.getChildFile("report.json").replaceWithText(juce::JSON::toString(juce::var(report)));
    if (c_.finished) juce::MessageManager::callAsync([done = c_.finished, ok = allOk_] { done(ok); });
}

void TerrainVerification::timerCallback()
{
    if (step_ >= steps_.size()) { Finish(); return; }
    if (Now() - stepStarted_ > stepTimeoutSeconds) {
        Check(false, "step timed out: " + steps_[step_].first);
        Finish();
        return;
    }
    if (steps_[step_].second()) {
        ++step_;
        waited_ = 0;
        stepStarted_ = Now();
    }
}

void TerrainVerification::BuildSteps()
{
    auto& s = steps_;
    const auto idle = [this] { return c_.editor.PendingBuilds() == 0 && static_cast<int>(c_.editor.Inspect().getProperty("queuedChunks", 0)) == 0; };
    const auto counts = [this] { return c_.editor.Inspect().getProperty("counts", {}); };
    const auto chunkOf = [this](double x, double z) {
        const double size = c_.editor.Volume()->ChunkSize();
        return engine::TerrainChunkCoord{static_cast<int>(std::floor(x / size)), 0, static_cast<int>(std::floor(z / size))};
    };

    s.push_back({"wait for the GL viewport", [this] { return c_.viewport.IsGlReady() && WaitFrames(10); }});

    s.push_back({"generate terrain", [this] {
        juce::String error;
        const bool ok = c_.panel.Generate(error);
        Check(ok, "terrain generates from the panel's settings", error);
        if (!ok) { Finish(); return true; }
        c_.viewport.SetDirectedCameraPose({96.0f, 120.0f, -30.0f}, {96.0f, 5.0f, 110.0f});
        return true;
    }});

    s.push_back({"mesh every chunk", [this, idle] { return idle() && WaitFrames(6); }});

    s.push_back({"inspect what was built", [this, counts, chunkOf] {
        const auto info = c_.editor.Inspect();
        const auto c = counts();
        const int chunks = c["chunks"], meshed = c["meshed"];
        const auto recount = Recount();
        Check(chunks == 72 && meshed > 0 && meshed + static_cast<int>(c["empty"]) == chunks, "every chunk of the 6 x 2 x 6 terrain is built (meshed or empty)",
              "chunks " + juce::String(chunks) + ", meshed " + juce::String(meshed) + ", empty " + juce::String(static_cast<int>(c["empty"])));
        Check(static_cast<int>(recount["entities"]) == meshed && static_cast<int>(recount["entitiesWithoutSurface"]) == 0, "one entity with a surface per meshed chunk, counted from the world",
              "entities " + recount["entities"].toString() + ", meshed " + juce::String(meshed));
        Check(static_cast<juce::int64>(recount["surfaceTriangles"]) == static_cast<juce::int64>(c["surfaceTriangles"]),
              "the surface triangles the panel reports match the world's", recount["surfaceTriangles"].toString() + " vs " + c["surfaceTriangles"].toString());
        Check(static_cast<juce::int64>(recount["colliderTriangles"]) == static_cast<juce::int64>(c["collisionTriangles"]), "the collision triangles the panel reports match the world's",
              recount["colliderTriangles"].toString() + " vs " + c["collisionTriangles"].toString());
        Check(static_cast<juce::int64>(c["collisionTriangles"]) == static_cast<juce::int64>(c["surfaceTriangles"]), "collision is the visible surface: its triangle count equals the surface's");
        int levelsUsed = 0;
        if (const auto* perLevel = c["chunksPerLevel"].getArray()) for (const auto& n : *perLevel) if (static_cast<int>(n) > 0) ++levelsUsed;
        Check(levelsUsed >= 2, "the camera's distance gives chunks different levels of detail", juce::String(levelsUsed) + " levels in use");
        facts_->setProperty("levelsInUse", levelsUsed);

        // Seams: the chunks' meshes, welded by world position, leave no open edge inside the volume, across chunks of different
        // levels too. An edge used by one triangle only is a crack, unless it lies on the volume's outer boundary.
        int seamPairs = 0;
        const int offsets[6][3] = {{-1, 0, 0}, {1, 0, 0}, {0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}};
        std::map<std::array<std::int64_t, 3>, std::uint32_t> welded;
        std::map<std::pair<std::uint32_t, std::uint32_t>, int> edgeUses;
        std::vector<std::array<double, 3>> points;
        const auto* volume = c_.editor.Volume();
        const auto& layout = volume->GetLayout();
        const double extent[3] = {layout.chunks[0] * layout.chunkCells * static_cast<double>(layout.spacing),
                                  layout.chunks[1] * layout.chunkCells * static_cast<double>(layout.spacing),
                                  layout.chunks[2] * layout.chunkCells * static_cast<double>(layout.spacing)};
        for (int z = 0; z < 6; ++z) for (int y = 0; y < 2; ++y) for (int x = 0; x < 6; ++x) {
            const auto self = c_.editor.ChunkAt({x, y, z});
            if (!self) continue;
            for (int face = 0; face < 6; ++face) {
                const auto other = c_.editor.ChunkAt({x + offsets[face][0], y + offsets[face][1], z + offsets[face][2]});
                if (other && other->level != self->level) ++seamPairs;
            }
            const auto origin = volume->ChunkOrigin({x, y, z});
            std::vector<std::uint32_t> ids;
            for (const auto& v : self->surface->vertices) {
                const std::array<double, 3> p{origin.x + v.position[0], origin.y + v.position[1], origin.z + v.position[2]};
                const std::array<std::int64_t, 3> key{std::llround(p[0] * 1000.0), std::llround(p[1] * 1000.0), std::llround(p[2] * 1000.0)};
                const auto [it, added] = welded.try_emplace(key, static_cast<std::uint32_t>(points.size()));
                if (added) points.push_back(p);
                ids.push_back(it->second);
            }
            const auto& indices = self->surface->indices;
            for (std::size_t i = 0; i + 2 < indices.size(); i += 3)
                for (int e = 0; e < 3; ++e) {
                    const auto a = ids[indices[i + e]], b = ids[indices[i + (e + 1) % 3]];
                    ++edgeUses[{std::min(a, b), std::max(a, b)}];
                }
        }
        const auto onBoundary = [&](const std::array<double, 3>& p) {
            const double local[3] = {p[0] - layout.origin.x, p[1] - layout.origin.y, p[2] - layout.origin.z};
            for (int axis = 0; axis < 3; ++axis)
                if (std::fabs(local[axis]) < 1.0e-3 || std::fabs(local[axis] - extent[axis]) < 1.0e-3) return true;
            return false;
        };
        int cracks = 0;
        for (const auto& [edge, uses] : edgeUses)
            if (uses == 1 && !(onBoundary(points[edge.first]) && onBoundary(points[edge.second]))) ++cracks;
        Check(seamPairs > 0 && cracks == 0, "chunks of different levels meet watertight: no open edge inside the terrain",
              juce::String(seamPairs) + " seam faces, " + juce::String(cracks) + " open edges");

        // Materials: every vertex's blend is a valid weighting of layers 0..7.
        int badBlend = 0;
        std::set<int> layers;
        for (int z = 0; z < 6; ++z) for (int x = 0; x < 6; ++x) {
            const auto chunk = c_.editor.ChunkAt({x, 0, z});
            if (!chunk) continue;
            for (const auto& v : chunk->surface->vertices) {
                float total = 0.0f;
                for (int i = 0; i < 4; ++i) { total += v.materialWeights[i]; if (v.materialWeights[i] > 0.0f) { layers.insert(static_cast<int>(v.materialIds[i] + 0.5f)); if (v.materialIds[i] < -0.01f || v.materialIds[i] > 7.01f) ++badBlend; } }
                if (std::fabs(total - 1.0f) > 0.01f) ++badBlend;
            }
        }
        Check(badBlend == 0 && layers.size() >= 2, "vertex material blends are valid weightings of layers 0 to 7", juce::String(static_cast<int>(layers.size())) + " layers present, " + juce::String(badBlend) + " bad vertices");
        (void)info; (void)chunkOf;
        return true;
    }});

    s.push_back({"capture the shaded view", [this] { return Capture("01_shaded"); }});

    for (const auto& view : views) {
        s.push_back({juce::String("view ") + view.name, [this, view, step = 0]() mutable {
            if (step == 0) { c_.panel.SetDebugView(view.mode, view.bounds, view.collision); step = 1; waited_ = 0; return false; }
            if (step == 1) { if (!WaitFrames(10)) return false; step = 2; return false; }
            if (!Capture(view.name)) return false;
            const auto debug = c_.editor.Inspect().getProperty("debug", {});
            Check(static_cast<int>(debug["mode"]) == static_cast<int>(view.mode) && static_cast<bool>(debug["chunkBounds"]) == view.bounds,
                  juce::String("the editor reports the ") + view.name + " view it was asked for");
            step = 0;
            return true;
        }});
    }
    s.push_back({"back to the shaded view", [this] { c_.panel.SetDebugView(render::TerrainDebugMode::shaded, false, false); return WaitFrames(4); }});

    // ---- Sculpt through the viewport's pointer path.
    s.push_back({"aim at the ground", [this] {
        const double h = c_.editor.HeightAt(96.0, 96.0).value_or(20.0);
        aim_ = {96.0, h, 96.0};
        c_.viewport.SetDirectedCameraPose({96.0f, static_cast<float>(h + 38.0), 40.0f}, {96.0f, static_cast<float>(h), 96.0f});
        for (const auto& c : c_.editor.Volume()->AllChunks()) {
            const auto info = c_.editor.ChunkAt(c);
            surfaceBefore_[c] = info ? info->surface.get() : nullptr;
            trianglesBefore_[c] = info ? info->surface->indices.size() : 0;
        }
        heightBefore_ = h;
        return WaitFrames(12);
    }});
    s.push_back({"raise the ground with the brush", [this, idle, counts, step = 0]() mutable {
        const auto centre = c_.viewport.getLocalBounds().getCentre().toFloat();
        if (step == 0) {
            c_.panel.SetBrushTool(true, engine::TerrainBrushOp::raise, 8.0, 4.0, 0);
            c_.viewport.SimulatePointer(centre, true);
            step = 1;
            waited_ = 0;
            return false;
        }
        if (step == 1) {
            if (!WaitFrames(20)) return false;   // about a second held down
            c_.viewport.SimulatePointer(centre, false);
            c_.panel.SetBrushTool(false, engine::TerrainBrushOp::raise, 8.0, 4.0, 0);
            step = 2;
            return false;
        }
        if (!idle() || !WaitFrames(8)) return false;
        const double after = c_.editor.HeightAt(aim_.x, aim_.z).value_or(0.0);
        const double rise = after - heightBefore_;
        facts_->setProperty("brushRiseMetres", rise);
        Check(rise > 1.5 && rise < 6.0, "holding the brush for a second raised the ground under the pointer by metres", "rise " + juce::String(rise, 2) + " m");
        int changed = 0, unchangedFar = 0, farTotal = 0;
        for (const auto& c : c_.editor.Volume()->AllChunks()) {
            const auto info = c_.editor.ChunkAt(c);
            const void* now = info ? info->surface.get() : nullptr;
            const bool differs = now != surfaceBefore_[c];
            if (differs) ++changed;
            const double dx = (c.x + 0.5) * 32.0 - aim_.x, dz = (c.z + 0.5) * 32.0 - aim_.z;
            if (std::sqrt(dx * dx + dz * dz) > 80.0) { ++farTotal; if (!differs) ++unchangedFar; }
        }
        Check(changed >= 1 && changed <= 9, "only the chunks the brush touched were rebuilt", juce::String(changed) + " rebuilt");
        Check(farTotal > 0 && unchangedFar == farTotal, "chunks far from the brush kept their meshes", juce::String(unchangedFar) + " of " + juce::String(farTotal));
        const auto c = counts();
        Check(static_cast<juce::int64>(c["collisionTriangles"]) == static_cast<juce::int64>(c["surfaceTriangles"]) && static_cast<juce::int64>(Recount()["colliderTriangles"]) == static_cast<juce::int64>(c["collisionTriangles"]),
              "collision was rebuilt with the surface after the edit");
        return true;
    }});
    s.push_back({"capture after the brush", [this] { return Capture("08_after_raise"); }});

    s.push_back({"paint a material and smooth the ground", [this, idle, chunkOf, step = 0]() mutable {
        if (step == 0) {
            std::string error;
            const bool painted = c_.editor.Edit({engine::TerrainBrushOp::paint, aim_, 7.0, 1.0, 5}, error);
            Check(painted, "a paint edit is accepted", juce::String(error));
            const bool smoothed = c_.editor.Edit({engine::TerrainBrushOp::smooth, aim_, 9.0, 1.0, 0}, error);
            Check(smoothed, "a smooth edit is accepted", juce::String(error));
            std::string refusal;
            const bool refused = !c_.editor.Edit({engine::TerrainBrushOp::raise, aim_, 4.0, 999.0, 0}, refusal) && !refusal.empty();
            Check(refused, "an out-of-range edit is refused with a reason", juce::String(refusal));
            step = 1;
            return false;
        }
        if (!idle() || !WaitFrames(6)) return false;
        bool found = false;
        const auto chunk = c_.editor.ChunkAt(chunkOf(aim_.x, aim_.z));
        if (chunk) for (const auto& v : chunk->surface->vertices) for (int i = 0; i < 4; ++i) if (v.materialWeights[i] > 0.0f && static_cast<int>(v.materialIds[i] + 0.5f) == 5) found = true;
        Check(found, "painted layer 5 reached the rebuilt chunk's vertex blends");
        c_.panel.SetDebugView(render::TerrainDebugMode::materials, false, false);
        return true;
    }});
    s.push_back({"capture the painted ground in the materials view", [this] { return WaitFrames(8) && Capture("09_painted_materials"); }});

    // ---- Collision agrees with the field.
    s.push_back({"cast rays into physics", [this, chunkOf] {
        c_.physics.Advance(c_.world, 1.0f / 60.0f);
        c_.physics.Advance(c_.world, 1.0f / 60.0f);
        const double points[][2] = {{96.0, 96.0}, {80.0, 110.0}, {110.0, 70.0}, {60.0, 60.0}, {130.0, 90.0}, {40.0, 120.0}};
        int tested = 0, agreed = 0;
        juce::String detail;
        for (const auto& p : points) {
            const auto top = c_.editor.HeightAt(p[0], p[1]);
            const auto chunk = c_.editor.ChunkAt(chunkOf(p[0], p[1]));
            if (!top || !chunk) continue;
            const auto hit = c_.physics.CastRay(static_cast<float>(p[0]), static_cast<float>(*top + 12.0), static_cast<float>(p[1]), 0.0f, -1.0f, 0.0f, 100.0f, &c_.world);
            ++tested;
            const double tolerance = 0.45 * std::pow(2.0, chunk->level) + 0.3;   // a mesh follows its level's lattice
            const double y = *top + 12.0 - hit.distance;
            if (hit.hit && std::fabs(y - *top) <= tolerance) ++agreed;
            detail += juce::String::formatted("(%.0f,%.0f) L%d field %.2f physics %.2f; ", p[0], p[1], chunk->level, *top, hit.hit ? y : -999.0);
        }
        facts_->setProperty("physicsRays", detail);
        Check(tested >= 4 && agreed == tested, "physics rays meet the ground where the field puts it", juce::String(agreed) + " of " + juce::String(tested) + ": " + detail);
        return true;
    }});

    // ---- Save and reload the terrain.
    s.push_back({"serialize and reload", [this, idle, counts, step = 0]() mutable {
        if (step == 0) {
            savedBytes_ = c_.editor.Serialize();
            heightBefore_ = c_.editor.HeightAt(96.0, 96.0).value_or(0.0);
            trianglesBefore_.clear();
            trianglesBefore_[{0, 0, 0}] = Level0Triangles();
            juce::String error;
            const bool loaded = c_.editor.Load(savedBytes_.data(), savedBytes_.size(), error);
            Check(loaded, "a serialized terrain loads back", error);
            step = 1;
            return !loaded;
        }
        if (!idle() || !WaitFrames(8)) return false;
        const double after = c_.editor.HeightAt(96.0, 96.0).value_or(0.0);
        Check(std::fabs(after - heightBefore_) < 0.03, "the reloaded terrain has the same ground", "before " + juce::String(heightBefore_, 3) + ", after " + juce::String(after, 3));
        // Chunk levels depend on where the camera has been, so compare the same thing both times: the level-0 mesh of the chunk
        // under the brush, built straight from the volume.
        const auto before = static_cast<double>(trianglesBefore_[{0, 0, 0}]);
        const double now = static_cast<double>(Level0Triangles());
        Check(before > 100.0 && std::fabs(now - before) / before < 0.03, "and the same mesh for the chunk under the brush", juce::String(before, 0) + " vs " + juce::String(now, 0) + " triangles");
        return true;
    }});

    s.push_back({"capture the reloaded terrain from a new angle", [this, step = 0]() mutable {
        if (step == 0) { c_.panel.SetDebugView(render::TerrainDebugMode::levelOfDetail, true, false); c_.viewport.SetDirectedCameraPose({20.0f, 90.0f, 10.0f}, {110.0f, 5.0f, 110.0f}); step = 1; waited_ = 0; return false; }
        return WaitFrames(30) && Capture("10_reloaded_level_of_detail_new_view");
    }});

    s.push_back({"finish", [this] { c_.viewport.ClearDirectedCameraPose(); Finish(); return true; }});
}
} // namespace ce::terrain
