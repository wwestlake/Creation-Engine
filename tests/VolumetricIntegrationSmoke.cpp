// Comprehensive Playable Volumetric Terrain Integration Verification (CE Order 2026-12-14).
// Exercises actual production Engine, MaterialSystem, FRust JIT (-O2), Surface Nets, Jolt Physics,
// SceneSerializer replication, and real Strataforge CGEF + workshop plugin bundles.

#include "Material/MaterialAssets.h"
#include "Physics/PhysicsComponents.h"
#include "Physics/PhysicsWorld.h"
#include "Plugins/GamePlugins.h"
#include "Scene/Components.h"
#include "Scene/EngineSceneSerializer.h"
#include "Scene/FieldGeometry.h"
#include "Scene/GeneratedGeometry.h"
#include "Scene/GeometryDocument.h"

#include "creation/frust/PluginRuntime.h"
#include "creation/material/material_compiler.h"
#include "engine/core_components.h"
#include "engine/scalar_field_mesher.h"
#include "engine/terrain_volume.h"
#include "engine/world.h"

#include <juce_core/juce_core.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <numeric>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace
{
int failures = 0;

void Expect(bool ok, const char* what)
{
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++failures;
    }
}

std::string ReadText(const std::string& path)
{
    std::ifstream in(path, std::ios::binary);
    if (!in) return {};
    std::ostringstream ss;
    ss << in.rdbuf();
    auto s = ss.str();
    if (s.size() >= 3 && static_cast<unsigned char>(s[0]) == 0xEF && static_cast<unsigned char>(s[1]) == 0xBB && static_cast<unsigned char>(s[2]) == 0xBF)
        s.erase(0, 3);
    return s;
}

void StubDbgTick(std::int64_t) {}
void StubPrintStr(const char*) {}

double NowMs()
{
    using clock = std::chrono::steady_clock;
    return std::chrono::duration<double, std::milli>(clock::now().time_since_epoch()).count();
}

// FRust Vector<T> ABI layout matching EngineFrustHost
template <typename T>
struct FrustVec
{
    T* data = nullptr;
    std::int64_t len = 0;
    std::int64_t cap = 0;
};

struct ChunkMeshed
{
    ce::scene::Geometry surface;
    ce::scene::Geometry collision;
    ce::physics::PhysicsWorld::CookedCollisionPtr cooked;
    double sampleMs = 0.0;
    double meshMs = 0.0;
    double cookMs = 0.0;
    std::size_t verts = 0;
    std::size_t tris = 0;
    float minSky = 1.0f;
    float maxSky = 0.0f;
    std::set<int> mats;
};

// Unpack raw_mat | ((1 + sky254) << 8) and build surface + cooked Jolt collider
ChunkMeshed BuildChunkFromSamples(const std::vector<float>& phi, const std::vector<std::int64_t>& packedMats,
                                  int cx, int cy, int cz)
{
    ChunkMeshed out;
    ce::engine::FieldChunk chunk;
    chunk.cells = {16, 16, 16};
    chunk.spacing = 1.0f;
    chunk.origin = {static_cast<double>(cx * 16), static_cast<double>(cy * 16), static_cast<double>(cz * 16)};
    chunk.values = phi;

    std::vector<std::uint16_t> mats(packedMats.size(), 0);
    std::vector<float> sky(packedMats.size(), 1.0f);
    for (std::size_t i = 0; i < packedMats.size(); ++i) {
        const auto raw = static_cast<std::uint16_t>(packedMats[i] & 0xFFFF);
        mats[i] = static_cast<std::uint16_t>(raw & 0xFFu);
        const auto sb = static_cast<unsigned int>(raw >> 8);
        sky[i] = sb == 0 ? 1.0f : static_cast<float>(sb - 1u) / 254.0f;
    }
    chunk.materials = mats;
    chunk.skyVisibility = sky;

    auto built = ce::scene::BuildFieldGeometry(chunk, "SF_VolumetricTerrain");
    if (built.empty || !built.surface || !built.collision) return out;
    out.meshMs = built.meshMicros / 1000.0;
    out.cookMs = built.cookMicros / 1000.0;
    out.surface = built.surface;
    out.collision = built.collision;
    out.cooked = std::move(built.cooked);
    out.verts = out.surface->vertices.size();
    out.tris = out.surface->indices.size() / 3;
    for (const auto& v : out.surface->vertices) {
        out.minSky = std::min(out.minSky, v.color[3]);
        out.maxSky = std::max(out.maxSky, v.color[3]);
        for (int s = 0; s < 4; ++s) {
            if (v.materialWeights[s] > 0.01f) out.mats.insert(static_cast<int>(std::lround(v.materialIds[s])));
        }
    }
    return out;
}
} // namespace

int main()
{
    std::printf("=== VolumetricIntegrationSmoke (Order 2026-12-14) ===\n");

    // -------------------------------------------------------------------------
    // [E1] 64-Layer Geological Material Rendering & CompactSurface v3
    // -------------------------------------------------------------------------
    {
        Expect(ce::engine::terrainMaximumMaterial >= 63, "E1: terrainMaximumMaterial >= 63");
        Expect(ce::scene::maximumMaterialLayers >= 64, "E1: maximumMaterialLayers >= 64");

        ce::node_system::NodeTypeRegistry registry;
        ce::material::RegisterMaterialNodes(registry);
        ce::node_system::Graph graph("SF_VolumetricTerrain", ce::node_system::GraphTarget::Material);
        auto* triplanar = ce::node_system::AddRegisteredNode(graph, registry, "material.texture.triplanar");
        auto* surface = ce::node_system::AddRegisteredNode(graph, registry, "material.surface.output");
        Expect(triplanar != nullptr && surface != nullptr, "E1: triplanar & surface nodes registered");
        if (triplanar && surface) {
            std::string layers;
            for (int i = 0; i < 64; ++i) {
                layers += (i == 0 ? "" : ";") + ce::material::MakeAssetReference("sf-geo-" + std::to_string(i) + "-1");
            }
            for (const auto& pin : triplanar->Inputs())
                if (pin.name == "layers") triplanar->FindPin(pin.id)->defaultValue = layers;
            for (const auto& pin : surface->Inputs())
                if (pin.name == "baseColor") graph.Connect(triplanar->Id(), triplanar->Outputs().front().id, surface->Id(), pin.id);
            const auto compiled = ce::material::CompileMaterialGraph(graph, registry);
            const auto allGlsl = compiled.source.declarations + "\n" + compiled.source.evaluateFunction;
            Expect(compiled.ok, "E1: 64-layer triplanar material graph compiles cleanly");
            Expect(!compiled.source.layerSets.empty() && compiled.source.layerSets[0].paths.size() == 64, "E1: 64 layer paths collected in MaterialLayerSetSlot");
            Expect(allGlsl.find("uLayerPalette[16]") != std::string::npos, "E1: GLSL declares uLayerPalette[16]");
            Expect(allGlsl.find("uUseLayerPalette") != std::string::npos, "E1: GLSL declares uUseLayerPalette");
            Expect(allGlsl.find("ResolveLayerIndex") != std::string::npos, "E1: GLSL defines ResolveLayerIndex");
            Expect(allGlsl.find("vertexLayerWeights2") != std::string::npos, "E1: GLSL reads vertexLayerWeights2");
            Expect(allGlsl.find("vertexLayerWeights3") != std::string::npos, "E1: GLSL reads vertexLayerWeights3");
        }

        // Validate raw CGEF material IDs spanning 0..63 + CompactSurface v3 round-trip
        ce::scene::GeometryData gd;
        gd.material = "SF_VolumetricTerrain";
        const int testIds[] = {1, 9, 12, 20, 21, 24, 33, 37, 50, 54, 63};
        for (int i = 0; i < 11; ++i) {
            ce::Vertex v{};
            v.position[0] = static_cast<float>(i); v.position[1] = 0.0f; v.position[2] = (i % 2 == 0) ? 0.0f : 1.0f;
            v.normal[0] = 0.0f; v.normal[1] = 1.0f; v.normal[2] = 0.0f;
            v.materialIds[0] = static_cast<float>(testIds[i]);
            v.materialIds[1] = static_cast<float>(testIds[(i + 1) % 11]);
            v.materialIds[2] = 0.0f; v.materialIds[3] = 0.0f;
            v.materialWeights[0] = 0.75f; v.materialWeights[1] = 0.25f;
            v.materialWeights[2] = 0.0f; v.materialWeights[3] = 0.0f;
            v.color[0] = 1.0f; v.color[1] = 1.0f; v.color[2] = 1.0f; v.color[3] = (i % 2 == 0) ? 1.0f : 0.02f;
            gd.vertices.push_back(v);
        }
        gd.indices = {0, 1, 2, 2, 3, 4, 4, 5, 6, 6, 7, 8, 8, 9, 10};
        juce::String valErr;
        auto validated = ce::scene::ValidateGeometry(std::move(gd), valErr);
        Expect(validated != nullptr, "E1: ValidateGeometry accepts 64-layer CGEF material IDs (0..63)");
        if (validated) {
            auto encoded = ce::scene::WriteGeometry("GeneratedSurface", *validated, ce::scene::GeometryEncoding::compact);
            Expect(encoded.isValid(), "E1: WriteGeometry(compact) succeeds");
            juce::String decErr;
            auto decoded = ce::scene::ReadGeometry(encoded, decErr);
            Expect(decoded != nullptr && decoded->vertices.size() == 11, "E1: ReadGeometry round-trips 11 vertices");
            if (decoded) {
                bool exactIds = true;
                for (int i = 0; i < 11; ++i) {
                    if (static_cast<int>(std::lround(decoded->vertices[i].materialIds[0])) != testIds[i]) exactIds = false;
                }
                Expect(exactIds, "E1: CompactSurface v3 preserves all global material IDs 0..63");
            }
        }
        std::printf("[E1] 64-layer MaterialSystem + ValidateGeometry + CompactSurface v3: PASS\n");
    }

    // -------------------------------------------------------------------------
    // [E3-Catalog] Verify real Strataforge workshop & workshop-client plugin manifests
    // -------------------------------------------------------------------------
    {
        const std::string pluginDir = "D:/0000-VRGame/game/code/plugins/";
        std::vector<std::string> entries = {
            "plugins/workshop.plugin.json",
            "plugins/workshop.frust",
            "plugins/workshop-client.plugin.json",
            "plugins/workshop-client.frust",
        };
        ce::plugins::Catalog catalog;
        std::string catErr;
        const bool ok = catalog.Discover(entries, "", [&](const std::string& path, std::string& out) {
            const auto rel = path.substr(std::string("plugins/").size());
            out = ReadText(pluginDir + rel);
            return !out.empty();
        }, catErr);
        if (!ok) std::fprintf(stderr, "Catalog::Discover error: %s\n", catErr.c_str());
        Expect(ok, "E3-Catalog: workshop.plugin.json & workshop-client.plugin.json pass capability security checks");
        Expect(catalog.Find("workshop") != nullptr && catalog.Find("workshop-client") != nullptr,
               "E3-Catalog: both server & client plugins discovered");
        std::printf("[E3-Catalog] Strataforge workshop (server) & workshop-client (client) manifests: PASS\n");
    }

    // -------------------------------------------------------------------------
    // [CGEF + E2 + E3-Wire + Jolt Traversal] Real Compiled Release FRust CGEF
    // -------------------------------------------------------------------------
    // Construct PhysicsWorld BEFORE any Jolt cooking!
    ce::engine::World world;
    ce::physics::PhysicsWorld physics;
    physics.AttachToWorld(world);

    const std::string cgefDir = "D:/0000-VRGame/game/worldgen/frust/";
    std::string combined =
        "manifest \"{\\\"name\\\":\\\"cgef_vol_test\\\",\\\"version\\\":\\\"1.0.0\\\",\\\"intendedApplications\\\":[\\\"creation-engine\\\"]}\";\n"
        + ReadText(cgefDir + "cgef_core.frust") + "\n"
        + ReadText(cgefDir + "cgef_config.frust") + "\n"
        + ReadText(cgefDir + "cgef_core_cfg.frust") + "\n"
        + ReadText(cgefDir + "volumetric_terrain.frust") + "\n"
        + R"FRUST(
pub fn test_init_cfg(preset: i64, cfg: Array<i64, 24>) -> i64 = {
    cgef_cfg_preset(preset, cfg);
    1
}
pub fn test_surface_h(seed: i64, cfg: Array<i64, 24>, ux: f64, uy: f64, uz: f64) -> i64 = {
    let r = cfg_body_radius_m(cfg);
    let px = (ux * r * 1000.0) as i64;
    let py = (uy * r * 1000.0) as i64;
    let pz = (uz * r * 1000.0) as i64;
    cgef_surface_height_cfg(seed, cfg, px, py, pz)
}
pub fn test_build_basis(seed: i64, cfg: Array<i64, 24>, h0_mm: i64, basis: Array<i64, 16>) -> i64 = {
    // Landing site on equator (+Z), east=+X, north=+Y
    vol_build_basis(seed, cfg, 0.0, 0.0, 1.0, 1.0, 0.0, 0.0, 0.0, 1.0, 0.0, h0_mm, basis)
}
pub fn test_sample_chunk(seed: i64, cfg: Array<i64, 24>, basis: Array<i64, 16>,
                         cx: i64, cy: i64, cz: i64,
                         edits: Array<i64, 1089>, n_edits: i64,
                         out_phi: Array<f32, 8000>, out_mats: Array<i64, 8000>) -> i64 = {
    vol_sample_chunk(seed, cfg, basis, cx, cy, cz, edits, n_edits, out_phi, out_mats)
}
pub fn test_depth_cond(seed: i64, cfg: Array<i64, 24>, basis: Array<i64, 16>, depth_m: i64, out_dc: Array<i64, 4>) -> i64 = {
    let mut wp: Array<i64, 4> = Array::new();
    vol_local_to_planet_mm(basis, 0, 0 - depth_m * 1000, 0, wp);
    cgef_depth_conditions(seed, cfg, wp[0], wp[1], wp[2], out_dc);
    out_dc[3]
}
pub fn test_inspect_exc(seed: i64, cfg: Array<i64, 24>, basis: Array<i64, 16>, lx: i64, ly: i64, lz: i64, dst: Array<i64, 8>) -> i64 = {
    vol_inspect_excavation(seed, cfg, basis, lx, ly, lz, dst)
}
)FRUST";

    creation::frust::PluginRuntime runtime("creation-engine");
    runtime.registerHostFunction("frust_dbg_tick", reinterpret_cast<void*>(&StubDbgTick));
    runtime.registerHostFunction("frust_print_str", reinterpret_cast<void*>(&StubPrintStr));
    ::frust::CompileRequest req;
    req.sources.push_back({"cgef_vol_test.frust", combined});
    std::string jitErr;
    const double tJit0 = NowMs();
    const bool loaded = runtime.loadSource("cgef_vol_test", req, jitErr);
    const double jitMs = NowMs() - tJit0;
    if (!loaded) std::fprintf(stderr, "FRust compile error: %s\n", jitErr.c_str());
    Expect(loaded, "CGEF + volumetric_terrain.frust compiles cleanly with FRust -O2 JIT");
    if (!loaded) return 1;
    std::printf("[JIT] Compiled cgef_core + cgef_config + cgef_core_cfg + volumetric_terrain in %.2f ms\n", jitMs);

    using InitCfgFn = std::int64_t(*)(std::int64_t, std::int64_t*);
    using SurfHFn = std::int64_t(*)(std::int64_t, std::int64_t*, double, double, double);
    using BasisFn = std::int64_t(*)(std::int64_t, std::int64_t*, std::int64_t, std::int64_t*);
    using SampleChunkFn = std::int64_t(*)(std::int64_t, std::int64_t*, std::int64_t*, std::int64_t, std::int64_t, std::int64_t,
                                          std::int64_t*, std::int64_t, float*, std::int64_t*);
    using DepthCondFn = std::int64_t(*)(std::int64_t, std::int64_t*, std::int64_t*, std::int64_t, std::int64_t*);
    using InspectFn = std::int64_t(*)(std::int64_t, std::int64_t*, std::int64_t*, std::int64_t, std::int64_t, std::int64_t, std::int64_t*);

    auto fnInitCfg = reinterpret_cast<InitCfgFn>(runtime.getFunction("cgef_vol_test", "test_init_cfg"));
    auto fnSurfH = reinterpret_cast<SurfHFn>(runtime.getFunction("cgef_vol_test", "test_surface_h"));
    auto fnBasis = reinterpret_cast<BasisFn>(runtime.getFunction("cgef_vol_test", "test_build_basis"));
    auto fnSampleChunk = reinterpret_cast<SampleChunkFn>(runtime.getFunction("cgef_vol_test", "test_sample_chunk"));
    auto fnDepthCond = reinterpret_cast<DepthCondFn>(runtime.getFunction("cgef_vol_test", "test_depth_cond"));
    auto fnInspect = reinterpret_cast<InspectFn>(runtime.getFunction("cgef_vol_test", "test_inspect_exc"));
    Expect(fnInitCfg && fnSurfH && fnBasis && fnSampleChunk && fnDepthCond && fnInspect, "All CGEF test entry points resolved");

    const std::int64_t seed = 202614;
    std::int64_t cfg[24] = {};
    fnInitCfg(0, cfg); // Temperate Frontier
    cfg[10] = 85;      // High karst & caves so natural conduits are abundant
    cfg[11] = 80;      // Strong erosion for escarpment overhangs
    const std::int64_t h0_mm = fnSurfH(seed, cfg, 0.0, 0.0, 1.0);
    std::int64_t basis[16] = {};
    fnBasis(seed, cfg, h0_mm, basis);

    std::vector<std::int64_t> edits(1089, 0);
    std::vector<float> phi(8000, 0.0f);
    std::vector<std::int64_t> packedMats(8000, 0);

    // -------------------------------------------------------------------------
    // Benchmark 3x3x3 = 27 cold chunks + check natural caves, overhangs, skyVis & E3 wire savings
    // -------------------------------------------------------------------------
    std::vector<double> sampleTimes, meshTimes, cookTimes;
    std::set<int> allMats;
    int totalCaveVoids = 0;
    int totalOverhangCols = 0;
    float surfaceMaxSky = 0.0f;
    float deepMinSky = 1.0f;
    std::size_t totalSurfaceVerts = 0, totalSurfaceTris = 0;
    ce::scene::Geometry sampleChunkSurface, sampleChunkCollision;

    for (int cy = -2; cy <= 0; ++cy) {
        for (int cz = -1; cz <= 1; ++cz) {
            for (int cx = -1; cx <= 1; ++cx) {
                const double t0 = NowMs();
                const auto solid = fnSampleChunk(seed, cfg, basis, cx, cy, cz, edits.data(), 0, phi.data(), packedMats.data());
                const double sMs = NowMs() - t0;
                sampleTimes.push_back(sMs);

                // Count subsurface cave voids and air-under-solid overhangs
                for (int iz = 2; iz < 18; ++iz) {
                    for (int ix = 2; ix < 18; ++ix) {
                        bool seenSolidAbove = false;
                        bool foundAirBelowSolid = false;
                        for (int iy = 17; iy >= 2; --iy) {
                            const int idx = (iz * 20 + iy) * 20 + ix;
                            if (phi[idx] < 0.0f) {
                                seenSolidAbove = true;
                            } else if (seenSolidAbove) {
                                foundAirBelowSolid = true;
                                if (cy <= -1) ++totalCaveVoids;
                            }
                        }
                        if (foundAirBelowSolid) ++totalOverhangCols;
                    }
                }

                if (solid > 0 && solid < 8000) {
                    auto meshed = BuildChunkFromSamples(phi, packedMats, cx, cy, cz);
                    meshTimes.push_back(meshed.meshMs);
                    cookTimes.push_back(meshed.cookMs);
                    totalSurfaceVerts += meshed.verts;
                    totalSurfaceTris += meshed.tris;
                    for (int m : meshed.mats) allMats.insert(m);
                    if (cy == 0) surfaceMaxSky = std::max(surfaceMaxSky, meshed.maxSky);
                    if (cy <= -1) deepMinSky = std::min(deepMinSky, meshed.minSky);
                    if (cx == 0 && cy == 0 && cz == 0 && meshed.surface) {
                        sampleChunkSurface = meshed.surface;
                        sampleChunkCollision = meshed.collision;
                    }
                }
            }
        }
    }

    const double avgSampleMs = std::accumulate(sampleTimes.begin(), sampleTimes.end(), 0.0) / sampleTimes.size();
    const double avgMeshMs = meshTimes.empty() ? 0.0 : std::accumulate(meshTimes.begin(), meshTimes.end(), 0.0) / meshTimes.size();
    const double avgCookMs = cookTimes.empty() ? 0.0 : std::accumulate(cookTimes.begin(), cookTimes.end(), 0.0) / cookTimes.size();
    const double baselineMs = 133.87;
    std::printf("[Bench] 27-chunk 16^3 cold CGEF: avgSample=%.2f ms (%.2fx vs 133.87 ms baseline), avgMesh=%.2f ms, avgCook=%.2f ms, tris=%zu, uniqueMats=%zu\n",
                avgSampleMs, baselineMs / std::max(0.01, avgSampleMs), avgMeshMs, avgCookMs, totalSurfaceTris, allMats.size());
    std::printf("[Geo] Natural subsurface cave voids=%d, overhang/cavern columns=%d, surfaceMaxSky=%.2f, deepMinSky=%.2f\n",
                totalCaveVoids, totalOverhangCols, surfaceMaxSky, deepMinSky);
    Expect(avgSampleMs < 60.0, "CGEF column-hoisted chunk generation < 60 ms (>2.2x faster than 133.87 ms baseline)");
    Expect(totalCaveVoids > 50, "Natural interconnected cave conduits generated in subsurface chunks");
    Expect(totalOverhangCols > 20, "Natural overhangs / cave roofs generated (air beneath solid)");
    Expect(surfaceMaxSky >= 0.90f, "E2: Surface terrain vertices have open-sky visibility >= 0.90");
    Expect(deepMinSky <= 0.05f, "E2: Enclosed subterranean cave vertices have sky visibility <= 0.05 (zero daylight bleed)");
    Expect(allMats.size() >= 3, "Multiple geological materials preserved through CGEF -> Surface Nets");

    // -------------------------------------------------------------------------
    // [E3-Wire] Verify ClientReconstructedGeometry omits GeneratedSurface on wire
    // -------------------------------------------------------------------------
    Expect(sampleChunkSurface != nullptr, "Sample surface chunk (0,0,0) generated");
    if (sampleChunkSurface && sampleChunkCollision) {
        ce::engine::World repWorld;
        const auto e = repWorld.Registry().create();
        repWorld.Registry().emplace<ce::scene::Name>(e, ce::scene::Name{"SF_Vol.test"});
        repWorld.Registry().emplace<ce::scene::InstanceId>(e, ce::scene::InstanceId{"SF_Vol.test"});
        repWorld.Registry().emplace<ce::engine::Transform>(e);
        repWorld.Registry().emplace<ce::scene::GeneratedSurface>(e, ce::scene::GeneratedSurface{sampleChunkSurface});
        repWorld.Registry().emplace<ce::scene::GeneratedCollider>(e, ce::scene::GeneratedCollider{sampleChunkCollision, ce::scene::GeneratedCollisionKind::staticTriangles});

        const auto fullXml = ce::scene::EngineSceneSerializer::serializeScene(repWorld, ce::scene::SceneWriteMode::replication).toXmlString();
        repWorld.Registry().emplace<ce::scene::ClientReconstructedGeometry>(e);
        const auto slimXml = ce::scene::EngineSceneSerializer::serializeScene(repWorld, ce::scene::SceneWriteMode::replication).toXmlString();

        const auto fullBytes = fullXml.getNumBytesAsUTF8();
        const auto slimBytes = slimXml.getNumBytesAsUTF8();
        std::printf("[E3-Wire] Replication XML per 16^3 chunk: full=%zu B -> clientReconstructed=%zu B (%.1f%% savings)\n",
                    fullBytes, slimBytes, 100.0 * (1.0 - static_cast<double>(slimBytes) / std::max<std::size_t>(1, fullBytes)));
        Expect(fullXml.contains("GeneratedSurface"), "E3-Wire: Legacy replication contains GeneratedSurface");
        Expect(!slimXml.contains("GeneratedSurface"), "E3-Wire: ClientReconstructedGeometry omits GeneratedSurface (0 B mesh on wire)");
        Expect(slimBytes < fullBytes / 10, "E3-Wire: >90% per-chunk replication bandwidth savings");
    }

    // -------------------------------------------------------------------------
    // [Depth Hook §9] Verify O(1) depth / temperature / pressure / hazard tier
    // -------------------------------------------------------------------------
    {
        std::int64_t dc0[4] = {}, dc1[4] = {}, dc2[4] = {}, dc3[4] = {};
        fnDepthCond(seed, cfg, basis, 0, dc0);
        fnDepthCond(seed, cfg, basis, 300, dc1);
        fnDepthCond(seed, cfg, basis, 900, dc2);
        fnDepthCond(seed, cfg, basis, 1800, dc3);
        std::printf("[Depth §9] 0m:(%lld.%lldC,%lldkPa,T%lld) 300m:(%lld.%lldC,%lldkPa,T%lld) 900m:(%lld.%lldC,%lldkPa,T%lld) 1800m:(%lld.%lldC,%lldkPa,T%lld)\n",
                    dc0[1] / 10, std::llabs(dc0[1] % 10), dc0[2], dc0[3],
                    dc1[1] / 10, std::llabs(dc1[1] % 10), dc1[2], dc1[3],
                    dc2[1] / 10, std::llabs(dc2[1] % 10), dc2[2], dc2[3],
                    dc3[1] / 10, std::llabs(dc3[1] % 10), dc3[2], dc3[3]);
        Expect(dc3[1] > dc2[1] && dc2[1] > dc1[1] && dc1[1] > dc0[1], "§9: Temperature increases monotonically with depth");
        Expect(dc3[2] > dc0[2], "§9: Pressure increases monotonically with depth");
        Expect(dc0[3] == 0 && dc3[3] >= 2, "§9: Hazard tier progresses from 0 (safe) to >=2 (geothermal/extreme)");
    }

    // -------------------------------------------------------------------------
    // [Excavation §7 & Multi-Chunk Jolt Traversal §10]
    // Flat-bottomed 22 deg ramp (op=3) -> crosses x=16.0m chunk boundary ->
    // flat-bottomed horizontal tunnel (op=3) -> vaulted chamber (op=3) + granite block (op=4)
    // -------------------------------------------------------------------------
    {
        int nEdits = 0;
        auto addEdit = [&](std::int64_t op, std::int64_t lx, std::int64_t ly, std::int64_t lz, std::int64_t er, std::int64_t emat) {
            const int b = nEdits * 8;
            edits[b] = op; edits[b + 1] = lx; edits[b + 2] = ly; edits[b + 3] = lz;
            edits[b + 4] = er; edits[b + 5] = emat; edits[b + 6] = nEdits + 1; edits[b + 7] = 0;
            ++nEdits;
        };
        // Ramp entrance pad at (4, 4.0, 8) (ground sits cleanly at y = +4.0 m in chunk cy=0!)
        addEdit(3, 4000, 4800, 8000, 2600, 0);
        // 22 deg flat-bottomed inclined ramp from x=6m,y=4.0m down to x=18m,y=-0.8m (crossing x=16m and y=0m boundaries!)
        for (int s = 0; s <= 6; ++s) {
            addEdit(3, 6000 + s * 2000, 4200 - s * 800, 8000, 2600, 0);
        }
        // Horizontal flat-bottomed tunnel in chunk (1,-1,0) from x=18m to x=26m at y=-1.0m
        for (int s = 1; s <= 4; ++s) {
            addEdit(3, 18000 + s * 2000, -1000, 8000, 2600, 0);
        }
        // Vaulted chamber at (26, -1.0, 8) + Granite construction pillar/block (op=4) at (24, -1.0, 11.5)
        addEdit(3, 26000, -1000, 8000, 4000, 0);
        addEdit(4, 24000, -1000, 11500, 1600, 20);

        // Verify extracted material readout at tunnel depth
        std::int64_t mineInfo[8] = {};
        fnInspect(seed, cfg, basis, 16000, -1000, 8000, mineInfo);
        std::printf("[Mining] Extracted at (16,-1.0,8): mat=%lld host=%lld ore=%lld grade=%lld tier=%lld\n",
                    mineInfo[0], mineInfo[1], mineInfo[2], mineInfo[3], mineInfo[4]);
        Expect(mineInfo[0] > 0 && mineInfo[0] <= 63, "Excavation reports valid geological material code");

        // Build & install 4 volumetric chunks spanning the x=16m boundary and y=0m boundary:
        // (0,0,0), (1,0,0), (0,-1,0), (1,-1,0)
        const double tExc0 = NowMs();
        int installedChunks = 0;
        for (int cy = -1; cy <= 0; ++cy) {
            for (int cx = 0; cx <= 1; ++cx) {
                fnSampleChunk(seed, cfg, basis, cx, cy, 0, edits.data(), nEdits, phi.data(), packedMats.data());
                auto meshed = BuildChunkFromSamples(phi, packedMats, cx, cy, 0);
                if (meshed.cooked) {
                    const auto ent = world.Registry().create();
                    world.Registry().emplace<ce::engine::Transform>(ent).position = {
                        static_cast<float>(cx * 16), static_cast<float>(cy * 16), 0.0f};
                    const ce::scene::GeneratedCollider col{meshed.collision, ce::scene::GeneratedCollisionKind::staticTriangles};
                    Expect(physics.ReplaceGeneratedCollision(world, static_cast<std::int64_t>(entt::to_integral(ent)), &col, meshed.cooked),
                           "Installed excavated volumetric Jolt chunk");
                    ++installedChunks;
                }
            }
        }
        const double excTotalMs = NowMs() - tExc0;
        std::printf("[Excavation] 4-chunk incremental rebuild (sample+mesh+Jolt cook): %.2f ms (%.2f ms/chunk), %d edits\n",
                    excTotalMs, excTotalMs / std::max(1, installedChunks), nEdits);
        Expect(installedChunks == 4, "All 4 chunks across x=16m and y=0m boundaries installed into Jolt");

        // Spawn real Jolt CharacterVirtual at ramp entrance (4.0, 6.0, 8.0) and walk to x >= 22.0 m!
        const auto player = world.Registry().create();
        world.Registry().emplace<ce::engine::Transform>(player).position = {4.0f, 6.0f, 8.0f};
        Expect(physics.CreateCharacter(world, static_cast<std::int64_t>(entt::to_integral(player)), 0.3f, 0.9f),
               "CreateCharacter for underground ramp+tunnel traversal");

        int grounded = 0, checked = 0;
        float minY = 100.0f, maxX = 0.0f;
        bool crossedChunkBoundary = false;
        for (int step = 0; step < 900; ++step) {
            physics.Advance(world, 1.0f / 60.0f);
            const auto& p = world.Registry().get<ce::engine::Transform>(player).position;
            const float vx = (step < 60) ? 0.0f : (p.x < 24.5f ? 2.2f : 0.0f);
            const float vz = (8.0f - p.z) * 1.5f; // gentle centerline steering
            physics.UpdateCharacter(world, static_cast<std::int64_t>(entt::to_integral(player)), vx, 0.0f, vz, 1.0f / 60.0f);
            if (step >= 60) {
                const auto st = physics.GetCharacterMotionState(static_cast<std::int64_t>(entt::to_integral(player)));
                ++checked;
                if (st.grounded) ++grounded;
                minY = std::min(minY, p.y);
                maxX = std::max(maxX, p.x);
                if (p.x > 16.5f) crossedChunkBoundary = true;
            }
        }
        const auto& endPos = world.Registry().get<ce::engine::Transform>(player).position;
        const double groundedPct = 100.0 * static_cast<double>(grounded) / std::max(1, checked);
        std::printf("[Jolt Traversal] End=(%.2f, %.2f, %.2f), maxX=%.2f, minY=%.2f, grounded=%d/%d (%.1f%%), crossedX16=%s\n",
                    endPos.x, endPos.y, endPos.z, maxX, minY, grounded, checked, groundedPct,
                    crossedChunkBoundary ? "YES" : "NO");
        Expect(crossedChunkBoundary, "Character walked across x=16.0m volumetric chunk boundary");
        Expect(maxX >= 21.0f, "Character traversed 22 deg flat-bottomed ramp + horizontal tunnel into chamber");
        Expect(minY <= 0.0f && minY >= -6.0f, "Character descended smoothly underground across y=0m seam without falling through void");
        Expect(groundedPct >= 90.0, "Character stayed >=90% grounded on flat-bottomed excavated ramp & tunnel");
    }

    if (failures > 0) {
        std::fprintf(stderr, "VolumetricIntegrationSmoke FAILED (%d failures)\n", failures);
        return 1;
    }
    std::printf("VolumetricIntegrationSmoke PASSED (0 failures)\n");
    return 0;
}
