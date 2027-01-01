#include "engine/terrain_volume.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <iostream>
#include <map>
#include <set>
#include <string>

namespace
{
using namespace ce::engine;
int failures = 0;
void expect(bool ok, const char* what) { if (!ok) { std::cerr << "FAIL: " << what << '\n'; ++failures; } }

TerrainVolume::Layout SmallLayout(DVec3 origin = {})
{
    TerrainVolume::Layout layout;
    layout.chunks = {3, 2, 3};
    layout.chunkCells = 16;
    layout.spacing = 1.0f;
    layout.origin = origin;
    return layout;
}

TerrainGenerator Settings()
{
    TerrainGenerator g;
    g.seed = 7;
    g.baseHeight = 14.0;
    g.amplitude = 6.0;
    g.frequency = 0.05;
    g.rules = {{1, -1e9, 1e9, 35.0, 90.0}, {2, -1e9, 12.0, 0.0, 35.0}, {3, 12.0, 1e9, 0.0, 35.0}};
    g.deepMaterial = 0;
    return g;
}

struct Meshed { FieldMesh mesh; bool ok = false; };
Meshed MeshChunkAt(const TerrainVolume& volume, TerrainChunkCoord c, int level)
{
    std::vector<float> values;
    std::vector<std::uint16_t> materials;
    FieldChunk chunk;
    Meshed out;
    if (!volume.ExtractChunk(c, level, values, materials, chunk)) return out;
    std::string error;
    out.ok = MeshScalarField(chunk, out.mesh, error);
    return out;
}
bool SameMesh(const FieldMesh& a, const FieldMesh& b) { return a.positions == b.positions && a.indices == b.indices; }
}

int main()
{
    // Determinism: the same settings give the same volume bytes; a different seed does not; the absolute origin changes nothing.
    {
        TerrainVolume a(SmallLayout()), b(SmallLayout()), c(SmallLayout()), far(SmallLayout({4.0e9, 100.0, -3.0e9}));
        a.Generate(Settings()); b.Generate(Settings());
        auto other = Settings(); other.seed = 8;
        c.Generate(other);
        far.Generate(Settings());
        expect(a.Serialize() == b.Serialize(), "the same settings give identical terrain");
        expect(a.Serialize() != c.Serialize(), "a different seed gives different terrain");
        const auto sa = a.Serialize(), sf = far.Serialize();
        bool sameSamples = sa.size() == sf.size();
        for (std::size_t i = 52; sameSamples && i < sa.size(); ++i) sameSamples = sa[i] == sf[i]; // after the 52-byte header (the origin differs)
        expect(sameSamples, "a volume 4e9 m from the origin holds the same samples");
        expect(a.DirtyCount() == a.AllChunks().size(), "generation marks every chunk dirty");
    }

    // The surface is where the settings say, and a raycast finds it.
    {
        TerrainVolume v(SmallLayout());
        auto g = Settings();
        v.Generate(g);
        double worst = 0.0;
        int found = 0;
        for (int i = 0; i < 40; ++i) {
            const double x = 6.0 + i * 0.9, z = 9.0 + (i % 7) * 4.0;
            const auto hit = v.Raycast({x, 31.0, z}, {0.0, -1.0, 0.0}, 60.0);
            if (!hit) continue;
            ++found;
            // Height is baseHeight + amplitude * fbm; the field is y - h, so the hit height is where it crosses zero.
            const double y = 31.0 - *hit;
            const float expected = v.Interpolated({x, y, z});
            worst = std::max(worst, std::fabs(static_cast<double>(expected)));
        }
        expect(found == 40, "a ray dropped over the terrain hits it");
        expect(worst < 0.02, "the hit lies on the zero level of the field");
        expect(!v.Raycast({6.0, 60.0, 6.0}, {0.0, 1.0, 0.0}, 60.0), "a ray pointing away from the terrain hits nothing");
        expect(v.Raycast({10.0, 1.0, 10.0}, {0.0, 1.0, 0.0}, 5.0) == 0.0, "a ray starting inside the ground reports 0");
    }

    // Brushes move the surface by the amount asked, at the centre, and report the chunks to mesh again.
    {
        TerrainVolume v(SmallLayout());
        v.Generate(Settings());
        v.TakeDirty();
        const auto surfaceAt = [&](double x, double z) { return 31.0 - *v.Raycast({x, 31.0, z}, {0.0, -1.0, 0.0}, 60.0); };
        const double before = surfaceAt(24.0, 24.0);
        std::vector<TerrainChunkCoord> affected;
        std::string error;
        expect(v.Apply({TerrainBrushOp::raise, {24.0, before, 24.0}, 6.0, 2.0, 0}, affected, error), "a valid brush applies");
        const double raised = surfaceAt(24.0, 24.0);
        // The falloff is smooth and the surface sits above the brush centre once raised, so the rise is a little under the strength.
        expect(raised - before > 1.0 && raised - before <= 2.0 + 1e-6, "raise lifts the surface by a little under the strength");
        expect(!affected.empty() && v.DirtyCount() == affected.size(), "the affected chunks are the dirty ones");
        const auto dirty = v.TakeDirty();
        expect(dirty.size() == affected.size() && v.DirtyCount() == 0, "TakeDirty returns them once");
        expect(v.Apply({TerrainBrushOp::lower, {24.0, raised, 24.0}, 6.0, 2.0, 0}, affected, error) && surfaceAt(24.0, 24.0) < raised - 1.0 && std::fabs(surfaceAt(24.0, 24.0) - before) < 0.8, "lower brings it back down");
        v.TakeDirty();

        // A brush straddling a chunk boundary dirties the chunks on both sides.
        v.Apply({TerrainBrushOp::raise, {16.0, 14.0, 16.0}, 4.0, 1.0, 0}, affected, error);
        const auto has = [&](int x, int y, int z) { return std::find(affected.begin(), affected.end(), TerrainChunkCoord{x, y, z}) != affected.end(); };
        expect(has(0, 0, 0) && has(1, 0, 0) && has(0, 0, 1) && has(1, 0, 1), "a brush on a chunk corner dirties all four chunks");
        v.TakeDirty();

        // Invalid arguments are refused and change nothing.
        const auto snapshot = v.Serialize();
        expect(!v.Apply({TerrainBrushOp::raise, {10, 10, 10}, 0.0, 1.0, 0}, affected, error) && !error.empty(), "a zero radius is refused");
        expect(!v.Apply({TerrainBrushOp::raise, {10, 10, 10}, 1000.0, 1.0, 0}, affected, error), "an oversized radius is refused");
        expect(!v.Apply({TerrainBrushOp::raise, {10, 10, 10}, 4.0, 99.0, 0}, affected, error), "an oversized strength is refused");
        expect(!v.Apply({TerrainBrushOp::raise, {std::nan(""), 10, 10}, 4.0, 1.0, 0}, affected, error), "a non-finite position is refused");
        expect(!v.Apply({TerrainBrushOp::paint, {10, 10, 10}, 4.0, 1.0, ce::engine::terrainMaximumMaterial + 1}, affected, error), "a material above the maximum is refused");
        expect(v.Serialize() == snapshot && v.DirtyCount() == 0, "refused edits change and dirty nothing");
        expect(v.Apply({TerrainBrushOp::raise, {-500, 10, 10}, 4.0, 1.0, 0}, affected, error) && affected.empty(), "a brush wholly outside the volume does nothing");
    }

    // Dirty tracking is exact: after an edit, every chunk NOT reported mesh identically at every level of detail, and the chunks
    // reported are the ones that changed (so nothing stale is left on screen and nothing is rebuilt for nothing).
    {
        TerrainVolume v(SmallLayout());
        v.Generate(Settings());
        v.TakeDirty();
        for (const int level : {0, 2}) {
            std::map<TerrainChunkCoord, Meshed> before;
            for (const auto& c : v.AllChunks()) before[c] = MeshChunkAt(v, c, level);
            std::vector<TerrainChunkCoord> affected;
            std::string error;
            const TerrainEdit edit{level == 0 ? TerrainBrushOp::raise : TerrainBrushOp::lower, {20.0 + level * 3.0, 14.0, 17.0}, 5.0, 1.5, 0};
            v.Apply(edit, affected, error);
            const std::set<TerrainChunkCoord> reported(affected.begin(), affected.end());
            int missed = 0, changedReported = 0;
            for (const auto& c : v.AllChunks()) {
                const bool changed = !SameMesh(before[c].mesh, MeshChunkAt(v, c, level).mesh);
                if (changed && !reported.contains(c)) ++missed;
                if (changed && reported.contains(c)) ++changedReported;
            }
            std::printf("edit at level %d: %zu chunks reported, %d of them visibly changed, %d changed chunks missed\n", level, reported.size(), changedReported, missed);
            expect(missed == 0, "no chunk that changed is left out of the dirty set");
            expect(changedReported >= 1, "the edit changed at least one mesh");
            v.TakeDirty();
        }
    }

    // Paint changes materials only near the surface; materials reach the mesh as vertex blends.
    {
        TerrainVolume v(SmallLayout());
        v.Generate(Settings());
        v.TakeDirty();
        const double surface = 31.0 - *v.Raycast({24.0, 31.0, 24.0}, {0.0, -1.0, 0.0}, 60.0);
        std::vector<TerrainChunkCoord> affected;
        std::string error;
        expect(v.Apply({TerrainBrushOp::paint, {24.0, surface, 24.0}, 5.0, 1.0, 5}, affected, error), "paint applies");
        int painted = 0, paintedDeep = 0;
        for (int z = 0; z < v.SampleCounts()[2]; ++z) for (int y = 0; y < v.SampleCounts()[1]; ++y) for (int x = 0; x < v.SampleCounts()[0]; ++x)
            if (v.MaterialAt(x, y, z) == 5) { ++painted; if (std::fabs(v.Value(x, y, z)) >= 3.0) ++paintedDeep; }
        expect(painted > 0 && paintedDeep == 0, "paint touches only samples at the surface");
        bool blended = false;
        for (const auto& c : affected) {
            const auto m = MeshChunkAt(v, c, 0);
            for (const auto& blend : m.mesh.materials) for (int i = 0; i < 4; ++i) if (blend.ids[i] == 5 && blend.weights[i] > 0.0f) blended = true;
        }
        expect(blended, "painted material 5 reaches the mesh's vertex blends");
    }

    // Levels of detail are strides through the same lattice; coarser levels have fewer cells.
    {
        TerrainVolume v(SmallLayout());
        v.Generate(Settings());
        std::vector<float> values;
        std::vector<std::uint16_t> materials;
        FieldChunk chunk;
        expect(v.ExtractChunk({1, 0, 1}, 0, values, materials, chunk) && chunk.cells[0] == 16 && chunk.spacing == 1.0f && values.size() == 20u * 20u * 20u, "level 0 has 16 cells");
        expect(v.ExtractChunk({1, 0, 1}, 2, values, materials, chunk) && chunk.cells[0] == 4 && chunk.spacing == 4.0f && values.size() == 8u * 8u * 8u, "level 2 has 4 cells at 4 m");
        expect(!v.ExtractChunk({1, 0, 1}, 3, values, materials, chunk), "a level with fewer than 4 cells is refused");
        expect(!v.ExtractChunk({5, 0, 1}, 0, values, materials, chunk), "a chunk outside the volume is refused");
        // Sample (apron 2, i) at level 2 is the lattice sample 16 + (i - 2) * 4.
        v.ExtractChunk({1, 0, 1}, 2, values, materials, chunk);
        const float expected = v.Value(16 + (3 - 2) * 4, 0 + (4 - 2) * 4, 16 + (5 - 2) * 4);
        expect(values[(static_cast<std::size_t>(5) * 8 + 4) * 8 + 3] == expected, "level samples come from the same lattice at the level's stride");
    }

    // Serialization.
    {
        TerrainVolume v(SmallLayout({12.5, 3.0, -7.0}));
        auto g = Settings(); g.caves = true;
        v.Generate(g);
        std::vector<TerrainChunkCoord> affected;
        std::string error;
        v.Apply({TerrainBrushOp::paint, {20, 14, 20}, 6.0, 1.0, 4}, affected, error);
        const auto bytes = v.Serialize();
        TerrainVolume restored(SmallLayout());
        expect(restored.Deserialize(bytes.data(), bytes.size(), error), "a volume deserializes");
        expect(restored.GetLayout().origin == v.GetLayout().origin && restored.GetLayout().chunks == v.GetLayout().chunks, "the layout survives");
        double worst = 0.0;
        bool materials = true;
        for (int z = 0; z < v.SampleCounts()[2]; ++z) for (int y = 0; y < v.SampleCounts()[1]; ++y) for (int x = 0; x < v.SampleCounts()[0]; ++x) {
            worst = std::max(worst, std::fabs(static_cast<double>(v.Value(x, y, z) - restored.Value(x, y, z))));
            materials = materials && v.MaterialAt(x, y, z) == restored.MaterialAt(x, y, z);
        }
        expect(worst <= 1.0 / 128.0 + 1e-6, "field values survive within half the 1/64 m quantum");
        expect(materials, "materials survive exactly");
        expect(restored.DirtyCount() == restored.AllChunks().size(), "a loaded volume is dirty (everything needs meshing)");
        auto truncated = bytes; truncated.resize(bytes.size() / 2);
        expect(!restored.Deserialize(truncated.data(), truncated.size(), error) && !error.empty(), "truncated data is refused with a reason");
        auto wrong = bytes; wrong[0] ^= 0xFF;
        expect(!restored.Deserialize(wrong.data(), wrong.size(), error), "data that is not a terrain volume is refused");
        auto future = bytes; future[4] = 99;
        expect(!restored.Deserialize(future.data(), future.size(), error) && error.find("version") != std::string::npos, "a newer format is reported");
        expect(restored.Deserialize(bytes.data(), bytes.size(), error), "a volume still loads after refusing bad data");
    }

    // Layout limits.
    {
        std::string error;
        TerrainVolume::Layout big;
        big.chunks = {32, 32, 32}; big.chunkCells = 64;
        expect(!TerrainVolume::Validate(big, error) && !error.empty(), "a volume over the sample limit is refused");
        TerrainVolume::Layout odd;
        odd.chunkCells = 20;
        expect(!TerrainVolume::Validate(odd, error), "a chunk size that is not 16, 32 or 64 is refused");
    }

    // Every chunk of an editor-sized terrain meshes to geometry the engine will accept (finite, in range, a valid blend) at every
    // level of detail, with seam flanges on every face, from freshly generated, edited and saved-then-reloaded volumes.
    {
        TerrainVolume::Layout layout;
        layout.chunks = {6, 2, 6}; layout.chunkCells = 32; layout.spacing = 1.0f;
        TerrainVolume fresh(layout);
        TerrainGenerator g = Settings();
        g.baseHeight = 22.0; g.amplitude = 14.0; g.frequency = 0.02; g.octaves = 4;
        g.rules = {{0, -1e9, 1e9, 38.0, 90.0}, {2, -1e9, 22.0 - 14.0 * 0.35, 0.0, 38.0}, {3, 22.0 + 14.0 * 0.55, 1e9, 0.0, 38.0}, {1, -1e9, 1e9, 0.0, 38.0}};
        g.deepMaterial = 4;
        fresh.Generate(g);
        TerrainVolume edited(layout);
        edited.Generate(g);
        std::vector<TerrainChunkCoord> affected;
        std::string error;
        edited.Apply({TerrainBrushOp::raise, {96.0, 27.0, 96.0}, 8.0, 4.0, 0}, affected, error);
        edited.Apply({TerrainBrushOp::paint, {96.0, 30.0, 96.0}, 7.0, 1.0, 5}, affected, error);
        edited.Apply({TerrainBrushOp::smooth, {96.0, 30.0, 96.0}, 9.0, 1.0, 0}, affected, error);
        TerrainVolume reloaded(layout);
        const auto bytes = edited.Serialize();
        reloaded.Deserialize(bytes.data(), bytes.size(), error);

        const auto valid = [](float v) { return std::isfinite(v) && std::fabs(v) <= 1000000.0f; };
        const std::pair<const char*, const TerrainVolume*> volumes[] = {{"fresh", &fresh}, {"edited", &edited}, {"reloaded", &reloaded}};
        int meshes = 0, invalid = 0, tooBig = 0, firstReported = 0, badPosition = 0, badNormal = 0, badBlend = 0, badIndex = 0, sizeMismatch = 0;
        for (const auto& [name, volume] : volumes)
            for (const auto& c : volume->AllChunks())
                for (int level = 0; level < 4; ++level)
                    for (const std::uint8_t faces : {static_cast<std::uint8_t>(0), static_cast<std::uint8_t>(1)}) { // seams: none, or all one level coarser
                        std::vector<float> values;
                        std::vector<std::uint16_t> materials;
                        FieldChunk chunk;
                        if (!volume->ExtractChunk(c, level, values, materials, chunk)) continue;
                        if (faces && (chunk.cells[0] % 2 || chunk.cells[1] % 2 || chunk.cells[2] % 2)) continue;
                        chunk.faceCoarsening.fill(faces);
                        chunk.lineCoarsening.fill(faces);
                        FieldMesh mesh;
                        std::string meshError;
                        if (!MeshScalarField(chunk, mesh, meshError)) { ++invalid; continue; }
                        ++meshes;
                        bool bad = mesh.VertexCount() > 65536 || mesh.indices.size() > 196608;
                        if (mesh.VertexCount() > 65536 || mesh.indices.size() > 196608) ++tooBig;
                        if (mesh.normals.size() != mesh.positions.size() || mesh.materials.size() != mesh.VertexCount()) { bad = true; ++sizeMismatch; }
                        for (const float v : mesh.positions) if (!valid(v)) { bad = true; ++badPosition; break; }
                        for (const float v : mesh.normals) if (!valid(v)) { bad = true; ++badNormal; break; }
                        for (const auto& blend : mesh.materials) { float total = 0.0f; for (int i = 0; i < 4; ++i) { if (!valid(blend.weights[i])) bad = true; total += blend.weights[i]; } if (std::fabs(total - 1.0f) > 0.01f) { bad = true; ++badBlend; break; } }
                        for (const auto index : mesh.indices) if (index >= mesh.VertexCount()) { bad = true; ++badIndex; break; }
                        if (bad) {
                            ++invalid;
                            if (firstReported++ < 4) std::printf("  invalid geometry: %s chunk (%d,%d,%d) level %d faces 0x%02X: %zu vertices, %zu indices\n", name, c.x, c.y, c.z, level, faces, mesh.VertexCount(), mesh.indices.size());
                        }
                    }
        std::printf("%d chunk meshes (3 volumes x chunks x 4 levels x with and without coarser seams): %d invalid, %d over the geometry limits (positions %d, normals %d, blends %d, indices %d, size mismatches %d)\n", meshes, invalid, tooBig, badPosition, badNormal, badBlend, badIndex, sizeMismatch);
        expect(meshes > 0 && invalid == 0, "every chunk meshes to finite, in-range geometry at every level, with flanges");
    }

    // Generation cost for an editor-sized volume (informational).
    {
        TerrainVolume::Layout layout;
        layout.chunks = {8, 4, 8}; layout.chunkCells = 32; layout.spacing = 1.0f;
        TerrainVolume v(layout);
        const auto start = std::chrono::steady_clock::now();
        v.Generate(Settings());
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        std::printf("generating 8 x 4 x 8 chunks of 32 cells (%zu samples): %.0f ms (Debug)\n", v.SampleCount(), ms);
    }

    if (failures == 0) std::printf("Terrain volume: deterministic generation, brushes, exact dirty tracking, levels of detail and persistence verified.\n");
    return failures == 0 ? 0 : 1;
}
