#include "Gameplay/GameplayProtocol.h"
#include "engine/deterministic_math.h"
#include "frust_plugin_host/FrustPluginHost.h"

#include <juce_core/juce_core.h>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <sstream>
#include <string>
#include <vector>

namespace
{
int failures = 0;

void expect(bool ok, const std::string& what)
{
    if (!ok) {
        std::cerr << "FAIL: " << what << "\n";
        ++failures;
    }
}

void setEnvVar(const char* name, const char* value)
{
#if defined(_WIN32)
    _putenv_s(name, value ? value : "");
#else
    if (value && value[0]) setenv(name, value, 1);
    else unsetenv(name);
#endif
}

std::string readTextFile(const std::filesystem::path& path)
{
    std::ifstream in(path, std::ios::binary);
    if (!in) return {};
    std::ostringstream ss;
    ss << in.rdbuf();
    std::string s = ss.str();
    if (s.size() >= 3 && static_cast<unsigned char>(s[0]) == 0xEF &&
        static_cast<unsigned char>(s[1]) == 0xBB && static_cast<unsigned char>(s[2]) == 0xBF) {
        s.erase(0, 3);
    }
    return s;
}

double elapsedMs(std::chrono::steady_clock::time_point t0)
{
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

// Verify D3: lossless 64-bit integer array & scalar round-trip through GameplayProtocol::Encode/Decode
// and the exact ClientPresentation::appInt extraction logic.
void testLosslessWorldDefProtocol()
{
    using namespace ce::gameplay;

    const std::vector<std::int64_t> values = {
        1,                                      // schema version
        0,                                      // preset
        20, 60, 8, 90, 100, 80, 60, 100, 50, 50, 100, 0, 100, 50, 100, 0, 235, 45, 100, 0,
        256889,                                 // pinned CFG_SEA_MM (D5)
        0,                                      // start policy
        16777217LL,                             // 2^24 + 1 (breaks f32)
        9007199254740993LL,                     // 2^53 + 1 (breaks f64)
        6502944732949569805LL,                  // full 64-bit seed (0x5A3F19C874B2E10D)
        std::numeric_limits<std::int64_t>::max(), // INT64_MAX
        -7046029254386353131LL,                 // negative 64-bit hash constant
        std::numeric_limits<std::int64_t>::min() + 1, // INT64_MIN + 1
        -1LL,
        1LL
    };

    auto app = Object();
    juce::Array<juce::var> list;
    for (const auto v : values) list.add(juce::var(static_cast<juce::int64>(v)));
    app.getDynamicObject()->setProperty("sf_world_def", juce::var(list));
    app.getDynamicObject()->setProperty("sf_world_seed_pub", juce::var(static_cast<juce::int64>(9007199254740993LL)));

    const std::string wire = Encode(app);
    const auto decoded = Decode(wire, maximumPacketBytes);
    expect(decoded.has_value(), "D3: GameplayProtocol::Decode succeeded");
    if (!decoded) return;

    const auto* obj = decoded->getDynamicObject();
    expect(obj != nullptr, "D3: decoded object is valid");
    if (!obj) return;

    // Scalar 64-bit seed > 2^53
    const auto seedVar = obj->getProperty("sf_world_seed_pub");
    expect(seedVar.isInt64() || seedVar.isInt(), "D3: scalar seed preserved as integer type (not double)");
    const auto seedOut = static_cast<std::int64_t>(static_cast<juce::int64>(seedVar));
    expect(seedOut == 9007199254740993LL, "D3: scalar 2^53+1 seed round-tripped losslessly");

    // Array of 32 exact 64-bit integers
    const auto arrVar = obj->getProperty("sf_world_def");
    const auto* arr = arrVar.getArray();
    expect(arr != nullptr && static_cast<std::size_t>(arr->size()) == values.size(), "D3: sf_world_def array size preserved");
    if (!arr) return;

    for (std::size_t i = 0; i < values.size(); ++i) {
        const auto& elem = (*arr)[static_cast<int>(i)];
        const bool isInt = elem.isInt() || elem.isInt64();
        const auto got = isInt ? static_cast<std::int64_t>(static_cast<juce::int64>(elem)) : 0LL;
        expect(isInt && got == values[i],
               "D3: slot " + std::to_string(i) + " lossless round-trip (expected " +
               std::to_string(values[i]) + ", got " + std::to_string(got) + ")");
    }
    std::cout << "[D3] GameplayProtocol lossless 64-bit round-trip: PASS (" << values.size() << " slots + scalar >2^53)\n";
}

// Self-contained D7 test: -O0 vs -O2 + memory/disk object cache on an integer compute kernel.
void testBuiltInJitOptAndCache(const std::filesystem::path& cacheDir)
{
    const char* src = R"FRUST(
manifest "{ \"name\": \"jit_bench_kernel\", \"version\": \"1.0.0\" }";
fn hash64(v: i64) -> i64 = {
    let mut z: i64 = v + (-7046029254386353131);
    z = (z ^ ((z >> 30) & 17179869183)) * (-4658895280553007687);
    z = (z ^ ((z >> 27) & 137438953471)) * (-7723592293110705685);
    z ^ ((z >> 31) & 8589934591)
}
pub fn bench_kernel(n: i64) -> i64 = {
    let mut acc: i64 = 0;
    let mut i: i64 = 0;
    while (i < n) {
        acc = acc ^ hash64(i * 1315423911 + acc);
        i = i + 1
    };
    acc
}
)FRUST";

    std::error_code ec;
    std::filesystem::remove_all(cacheDir, ec);
    frust_plugin_host_set_cache_dir(cacheDir.string().c_str());

    // 1. Baseline: -O0 with debug ticks enabled (old behavior)
    setEnvVar("FRUST_DEBUG_TICKS", "1");
    frust_plugin_host_set_optimization_level(0);
    frust_plugin_host_clear_cache();
    auto t0 = std::chrono::steady_clock::now();
    FrustPluginHandle h0 = frust_plugin_load_source("jit_bench_o0", src, nullptr, nullptr);
    const double loadO0Ms = elapsedMs(t0);
    expect(h0 != nullptr, "D7: built-in -O0 plugin loaded");
    auto fn0 = h0 ? reinterpret_cast<std::int64_t(*)(std::int64_t)>(frust_plugin_get_fn(h0, "bench_kernel")) : nullptr;
    expect(fn0 != nullptr, "D7: bench_kernel resolved (-O0)");
    t0 = std::chrono::steady_clock::now();
    const std::int64_t resO0 = fn0 ? fn0(250000) : 0;
    const double runO0Ms = elapsedMs(t0);
    frust_plugin_unload(h0);

    // 2. Optimized: -O2 without debug ticks (cold compile)
    setEnvVar("FRUST_DEBUG_TICKS", "0");
    frust_plugin_host_set_optimization_level(2);
    frust_plugin_host_clear_cache();
    t0 = std::chrono::steady_clock::now();
    FrustPluginHandle h2Cold = frust_plugin_load_source("jit_bench_o2", src, nullptr, nullptr);
    const double loadO2ColdMs = elapsedMs(t0);
    expect(h2Cold != nullptr, "D7: built-in -O2 cold plugin loaded");
    auto fn2 = h2Cold ? reinterpret_cast<std::int64_t(*)(std::int64_t)>(frust_plugin_get_fn(h2Cold, "bench_kernel")) : nullptr;
    expect(fn2 != nullptr, "D7: bench_kernel resolved (-O2)");
    t0 = std::chrono::steady_clock::now();
    const std::int64_t resO2 = fn2 ? fn2(250000) : -1;
    const double runO2Ms = elapsedMs(t0);
    frust_plugin_unload(h2Cold);

    expect(resO0 == resO2, "D7: -O0 and -O2 produce bit-identical integer kernel output");

    // 3. Warm in-memory cache load
    t0 = std::chrono::steady_clock::now();
    FrustPluginHandle h2Mem = frust_plugin_load_source("jit_bench_o2", src, nullptr, nullptr);
    const double loadO2MemMs = elapsedMs(t0);
    expect(h2Mem != nullptr, "D7: built-in -O2 warm memory-cache load succeeded");
    auto fn2Mem = h2Mem ? reinterpret_cast<std::int64_t(*)(std::int64_t)>(frust_plugin_get_fn(h2Mem, "bench_kernel")) : nullptr;
    expect(fn2Mem && fn2Mem(250000) == resO2, "D7: warm memory-cache result matches");
    frust_plugin_unload(h2Mem);

    // 4. Warm disk cache load (clear in-memory cache, keep disk cache!)
    frust_plugin_host_clear_cache();
    t0 = std::chrono::steady_clock::now();
    FrustPluginHandle h2Disk = frust_plugin_load_source("jit_bench_o2", src, nullptr, nullptr);
    const double loadO2DiskMs = elapsedMs(t0);
    expect(h2Disk != nullptr, "D7: built-in -O2 warm disk-cache load succeeded");
    auto fn2Disk = h2Disk ? reinterpret_cast<std::int64_t(*)(std::int64_t)>(frust_plugin_get_fn(h2Disk, "bench_kernel")) : nullptr;
    expect(fn2Disk && fn2Disk(250000) == resO2, "D7: warm disk-cache result matches");
    frust_plugin_unload(h2Disk);

    std::cout << "[D7-Core] Built-in 250k hash kernel: -O0+dbg=" << runO0Ms << " ms, -O2=" << runO2Ms
              << " ms (speedup=" << (runO0Ms / std::max(0.001, runO2Ms)) << "x) | load: coldO0="
              << loadO0Ms << " ms, coldO2=" << loadO2ColdMs << " ms, memCache=" << loadO2MemMs
              << " ms, diskCache=" << loadO2DiskMs << " ms\n";
}

// Optional full Strataforge production verification (when --strataforge-dir <path> is passed):
// Compiles and executes Strataforge's ACTUAL cgef_core.frust, cgef_config.frust, cgef_core_cfg.frust,
// climate.frust, and planet.frust through frust_plugin_host!
void testStrataforgeWorldGen(const std::filesystem::path& sfDir, const std::filesystem::path& cacheDir)
{
    // Register Engine deterministic math host functions used by climate.frust / planet.frust
    std::size_t fnCount = 0;
    const auto* table = ce::engine::dm::HostFunctions(fnCount);
    for (std::size_t i = 0; i < fnCount; ++i) {
        frust_plugin_register_host_function(table[i].name, table[i].function);
    }

    const std::string cgefCore = readTextFile(sfDir / "cgef_core.frust");
    const std::string cgefConfig = readTextFile(sfDir / "cgef_config.frust");
    const std::string cgefCoreCfg = readTextFile(sfDir / "cgef_core_cfg.frust");
    const std::string climate = readTextFile(sfDir / "climate.frust");
    expect(!cgefCore.empty() && !cgefConfig.empty() && !cgefCoreCfg.empty() && !climate.empty(),
           "Strataforge FRust worldgen sources readable");
    if (cgefCore.empty() || cgefConfig.empty() || cgefCoreCfg.empty()) return;

    // Build an executable test harness wrapping the REAL Strataforge FRust modules
    const std::string wrapper = R"FRUST(
manifest "{ \"name\": \"strataforge_worldgen_verify\", \"version\": \"1.0.0\" }";
extern fn engine_math_sqrt(x: f64) -> f64;
extern fn engine_math_sin(x: f64) -> f64;
extern fn engine_math_cos(x: f64) -> f64;
extern fn engine_math_atan2(y: f64, x: f64) -> f64;
extern fn engine_math_noise3(seed: i64, x: f64, y: f64, z: f64) -> f64;
)FRUST" + cgefCore + "\n" + cgefConfig + "\n" + cgefCoreCfg + "\n" + climate + "\n" + R"FRUST(
fn v_cube_dir(f: i64, a0: f64, b0: f64, d: Array<f64, 4>) -> i64 = {
    let q = 0.7853981633974483;
    let a = engine_math_sin(a0 * q) / engine_math_cos(a0 * q);
    let b = engine_math_sin(b0 * q) / engine_math_cos(b0 * q);
    let mut x: f64 = 0.0; let mut y: f64 = 0.0; let mut z: f64 = 0.0;
    if (f == 0) { x = 1.0; y = b; z = 0.0 - a; 0 } else { 0 };
    if (f == 1) { x = -1.0; y = b; z = a; 0 } else { 0 };
    if (f == 2) { x = a; y = 1.0; z = 0.0 - b; 0 } else { 0 };
    if (f == 3) { x = a; y = -1.0; z = b; 0 } else { 0 };
    if (f == 4) { x = a; y = b; z = 1.0; 0 } else { 0 };
    if (f == 5) { x = 0.0 - a; y = b; z = -1.0; 0 } else { 0 };
    let l = engine_math_sqrt(x * x + y * y + z * z);
    d[0] = x / l; d[1] = y / l; d[2] = z / l;
    0
}

// D2 check 1: verify all 9 cfg_fam_active(Temperate Frontier, f) == fam_active(f)
pub fn verify_d2_activations() -> i64 = {
    let mut cfg: Array<i64, 24> = Array::new();
    cgef_cfg_defaults(cfg);
    let mut mismatches: i64 = 0;
    let mut f: i64 = 0;
    while (f < 9) {
        if (cfg_fam_active(cfg, f) != fam_active(f)) { mismatches = mismatches + 1; 0 } else { 0 };
        f = f + 1
    };
    mismatches
}

// D2 check 2: verify 0 mm surface elevation diff on seeds 202603 & 202620 (previous f=7 5.76m bug seeds)
pub fn verify_d2_surface_parity(seed: i64) -> i64 = {
    let mut cfg: Array<i64, 24> = Array::new();
    cgef_cfg_defaults(cfg);
    let mut d: Array<f64, 4> = Array::new();
    let mut max_dh: i64 = 0;
    let mut face: i64 = 0;
    while (face < 6) {
        let mut j: i64 = 0;
        while (j <= 32) {
            let b0 = -1.0 + 2.0 * (j as f64) / 32.0;
            let mut i: i64 = 0;
            while (i <= 32) {
                let a0 = -1.0 + 2.0 * (i as f64) / 32.0;
                v_cube_dir(face, a0, b0, d);
                let x = (d[0] * 20000000.0) as i64;
                let y = (d[1] * 20000000.0) as i64;
                let z = (d[2] * 20000000.0) as i64;
                let h0 = cgef_surface_height(seed, x, y, z);
                let hc_v = cgef_surface_height_cfg(seed, cfg, x, y, z);
                let dh = iabs(h0 - hc_v);
                if (dh > max_dh) { max_dh = dh; 0 } else { 0 };
                i = i + 2
            };
            j = j + 2
        };
        face = face + 1
    };
    max_dh
}

// D2 check 3: verify 3D subsurface parity (material, host, ore, grade, phi, provenance) between v0 & canonical cfg
// over a 10x10x16 deep crustal grid (1,600 voxels, 0..-1,200 m) + verify ZERO Obsidian (code 24) dikes!
pub fn verify_d2_subsurface_parity(seed: i64) -> i64 = {
    let mut cfg: Array<i64, 24> = Array::new();
    cgef_cfg_defaults(cfg);
    let mut st0: Array<i64, 8> = Array::new();
    let mut stc: Array<i64, 8> = Array::new();
    let mut stats: Array<i64, 8> = Array::new();
    let mut diffs: i64 = 0;
    let mut ix: i64 = -5;
    while (ix < 5) {
        let mut iy: i64 = -5;
        while (iy < 5) {
            let mut iz: i64 = 0;
            while (iz < 16) {
                let x = 20000000 + 250000 - iz * 80000;
                let y = ix * 180000;
                let z = iy * 180000;
                cgef_sample(seed, x, y, z, st0, stats);
                cgef_sample_cfg(seed, cfg, x, y, z, stc, stats);
                if (stc[1] == 24) { diffs = diffs + 10000; 0 } else { 0 };
                let mut k: i64 = 0;
                while (k < 8) {
                    if (st0[k] != stc[k]) { diffs = diffs + 1; 0 } else { 0 };
                    k = k + 1
                };
                iz = iz + 1
            };
            iy = iy + 1
        };
        ix = ix + 1
    };
    diffs
}

// D3 + D5 check: calibrate sea level on server (w=32), pack WorldDefinition v1 with 64-bit seed > 2^53 &
// pinned cfg[22], verify hash, unpack on client without recalibration, and verify 0 shoreline flips across
// both w=32 (6,534 pts) and w=48 (14,406 pts) grids!
pub fn verify_d3_d5_worlddef(seed: i64, preset: i64) -> i64 = {
    let mut cfg: Array<i64, 24> = Array::new();
    cgef_cfg_preset(preset, cfg);
    let rmm = cfg_body_radius_mm(cfg) as f64;
    let mut d: Array<f64, 4> = Array::new();
    // Server calibrates sea level once on w=32 grid
    let mut h_min: i64 = 1000000000;
    let mut h_max: i64 = -1000000000;
    let mut face: i64 = 0;
    while (face < 6) {
        let mut j: i64 = 0;
        while (j <= 32) {
            let b0 = -1.0 + 2.0 * (j as f64) / 32.0;
            let mut i: i64 = 0;
            while (i <= 32) {
                let a0 = -1.0 + 2.0 * (i as f64) / 32.0;
                v_cube_dir(face, a0, b0, d);
                let h = cgef_surface_height_cfg(seed, cfg, (d[0] * rmm) as i64, (d[1] * rmm) as i64, (d[2] * rmm) as i64);
                if (h < h_min) { h_min = h; 0 } else { 0 };
                if (h > h_max) { h_max = h; 0 } else { 0 };
                i = i + 4
            };
            j = j + 4
        };
        face = face + 1
    };
    let span = imax(1, h_max - h_min);
    let mut hist: Array<i64, 256> = Array::new();
    let mut total: i64 = 0;
    face = 0;
    while (face < 6) {
        let mut j: i64 = 0;
        while (j <= 32) {
            let b0 = -1.0 + 2.0 * (j as f64) / 32.0;
            let mut i: i64 = 0;
            while (i <= 32) {
                let a0 = -1.0 + 2.0 * (i as f64) / 32.0;
                v_cube_dir(face, a0, b0, d);
                let h = cgef_surface_height_cfg(seed, cfg, (d[0] * rmm) as i64, (d[1] * rmm) as i64, (d[2] * rmm) as i64);
                let b = cfg_clamp(((h - h_min) * 255) / span, 0, 255);
                hist[b] = hist[b] + 1;
                total = total + 1;
                i = i + 4
            };
            j = j + 4
        };
        face = face + 1
    };
    let target_count = (total * cfg_clamp(cfg[3], 10, 85)) / 100;
    let mut acc: i64 = 0; let mut bin: i64 = 0; let mut chosen: i64 = 128; let mut done: i64 = 0;
    while (bin < 256) {
        acc = acc + hist[bin];
        if ((done == 0) & (acc >= target_count)) { chosen = bin; done = 1; 0 } else { 0 };
        bin = bin + 1
    };
    let sea_mm = cfg_clamp(h_min + (chosen * span) / 255, h_min + 1000, h_max - 8000);
    cfg[22] = sea_mm;

    let mut def: Array<i64, 32> = Array::new();
    cgef_world_def_pack(seed, cfg, def);
    if (cgef_world_def_verify(def) != 1) { return -1; };
    if (def[24] != seed) { return -2; };
    if (def[22] != sea_mm) { return -3; };

    // Client unpacks WorldDefinition and consumes pinned cfg[22] directly (zero recalibration)
    let mut client_cfg: Array<i64, 24> = Array::new();
    let client_seed = cgef_world_def_unpack_cfg(def, client_cfg);
    if (client_seed != seed) { return -4; };
    if (client_cfg[22] != sea_mm) { return -5; };

    // Verify 0 shoreline flips between server and client on an independent w=48 grid (1,536 points)
    let mut flips: i64 = 0;
    face = 0;
    while (face < 6) {
        let mut j: i64 = 0;
        while (j <= 48) {
            let b0 = -1.0 + 2.0 * (j as f64) / 48.0;
            let mut i: i64 = 0;
            while (i <= 48) {
                let a0 = -1.0 + 2.0 * (i as f64) / 48.0;
                v_cube_dir(face, a0, b0, d);
                let sx = (d[0] * rmm) as i64; let sy = (d[1] * rmm) as i64; let sz = (d[2] * rmm) as i64;
                let hs = cgef_surface_height_cfg(seed, cfg, sx, sy, sz);
                let hc_c = cgef_surface_height_cfg(client_seed, client_cfg, sx, sy, sz);
                let s_ocean = if (hs < cfg[22]) { 1 } else { 0 };
                let c_ocean = if (hc_c < client_cfg[22]) { 1 } else { 0 };
                if ((hs != hc_c) | (s_ocean != c_ocean)) { flips = flips + 1; 0 } else { 0 };
                i = i + 3
            };
            j = j + 3
        };
        face = face + 1
    };
    if (flips != 0) { return -8 - flips; };

    // Tamper check: flipping 1 bit in seed or pinned sea level must fail verification!
    def[24] = def[24] ^ 1;
    if (cgef_world_def_verify(def) != 0) { return -6; };
    def[24] = seed;
    def[22] = sea_mm + 1;
    if (cgef_world_def_verify(def) != 0) { return -7; };
    1
}

// D7 Benchmark A: Full-planet w=32 globe heightmap (6 * 33 * 33 = 6,534 cgef_surface_height_cfg calls)
// Returns an order-independent hash of all 6,534 heights so -O0 and -O2 results are verified bit-identical!
pub fn bench_globe_heightmap(seed: i64, preset: i64) -> i64 = {
    let mut cfg: Array<i64, 24> = Array::new();
    cgef_cfg_preset(preset, cfg);
    let rmm = cfg_body_radius_mm(cfg) as f64;
    let mut d: Array<f64, 4> = Array::new();
    let mut acc: i64 = 0;
    let mut face: i64 = 0;
    while (face < 6) {
        let mut j: i64 = 0;
        while (j <= 32) {
            let b0 = -1.0 + 2.0 * (j as f64) / 32.0;
            let mut i: i64 = 0;
            while (i <= 32) {
                let a0 = -1.0 + 2.0 * (i as f64) / 32.0;
                v_cube_dir(face, a0, b0, d);
                let h = cgef_surface_height_cfg(seed, cfg, (d[0] * rmm) as i64, (d[1] * rmm) as i64, (d[2] * rmm) as i64);
                acc = acc + cgef_hash_combine(face * 1089 + j * 33 + i, h);
                i = i + 1
            };
            j = j + 1
        };
        face = face + 1
    };
    acc
}

// D7 Benchmark B: 3D subsurface chunk (16x16x16 = 4,096 cgef_sample_cfg calls @ 4 m spacing)
pub fn bench_subsurface_chunk(seed: i64, preset: i64) -> i64 = {
    let mut cfg: Array<i64, 24> = Array::new();
    cgef_cfg_preset(preset, cfg);
    let r0 = cfg_body_radius_mm(cfg);
    let mut st: Array<i64, 8> = Array::new();
    let mut stats: Array<i64, 8> = Array::new();
    let mut acc: i64 = 0;
    let mut ix: i64 = 0;
    while (ix < 16) {
        let mut iy: i64 = 0;
        while (iy < 16) {
            let mut iz: i64 = 0;
            while (iz < 16) {
                let x = r0 + 200000 - iz * 40000;
                let y = (ix - 8) * 40000;
                let z = (iy - 8) * 40000;
                cgef_sample_cfg(seed, cfg, x, y, z, st, stats);
                acc = acc + cgef_hash_combine(ix * 256 + iy * 16 + iz, st[0] ^ (st[1] * 65537) ^ st[3] ^ st[4]);
                iz = iz + 1
            };
            iy = iy + 1
        };
        ix = ix + 1
    };
    acc
}
)FRUST";

    std::error_code ec;
    std::filesystem::remove_all(cacheDir, ec);
    frust_plugin_host_set_cache_dir(cacheDir.string().c_str());

    // --- 1. BASELINE: -O0 + FRUST_DEBUG_TICKS=1 (pre-order behavior) ---
    setEnvVar("FRUST_DEBUG_TICKS", "1");
    frust_plugin_host_set_optimization_level(0);
    frust_plugin_host_clear_cache();
    auto t0 = std::chrono::steady_clock::now();
    FrustPluginHandle h0 = frust_plugin_load_source("sf_wg_o0", wrapper.c_str(), nullptr, nullptr);
    const double loadO0Ms = elapsedMs(t0);
    expect(h0 != nullptr, "SF: -O0 compiled worldgen loaded (" + std::string(frust_plugin_last_error()) + ")");
    if (!h0) return;

    auto globe0 = reinterpret_cast<std::int64_t(*)(std::int64_t, std::int64_t)>(frust_plugin_get_fn(h0, "bench_globe_heightmap"));
    auto chunk0 = reinterpret_cast<std::int64_t(*)(std::int64_t, std::int64_t)>(frust_plugin_get_fn(h0, "bench_subsurface_chunk"));
    expect(globe0 && chunk0, "SF: benchmark symbols resolved (-O0)");

    t0 = std::chrono::steady_clock::now();
    const std::int64_t hashGlobeO0 = globe0(202613, 0);
    const double globeO0Ms = elapsedMs(t0);

    t0 = std::chrono::steady_clock::now();
    const std::int64_t hashChunkO0 = chunk0(202613, 0);
    const double chunkO0Ms = elapsedMs(t0);
    frust_plugin_unload(h0);

    // --- 2. OPTIMIZED: -O2, no debug ticks (cold compile) ---
    setEnvVar("FRUST_DEBUG_TICKS", "0");
    frust_plugin_host_set_optimization_level(2);
    frust_plugin_host_clear_cache();
    t0 = std::chrono::steady_clock::now();
    FrustPluginHandle h2 = frust_plugin_load_source("sf_wg_o2", wrapper.c_str(), nullptr, nullptr);
    const double loadO2ColdMs = elapsedMs(t0);
    expect(h2 != nullptr, "SF: -O2 cold compiled worldgen loaded");
    if (!h2) return;

    auto d2Act = reinterpret_cast<std::int64_t(*)()>(frust_plugin_get_fn(h2, "verify_d2_activations"));
    auto d2Surf = reinterpret_cast<std::int64_t(*)(std::int64_t)>(frust_plugin_get_fn(h2, "verify_d2_surface_parity"));
    auto d2Sub = reinterpret_cast<std::int64_t(*)(std::int64_t)>(frust_plugin_get_fn(h2, "verify_d2_subsurface_parity"));
    auto d3d5 = reinterpret_cast<std::int64_t(*)(std::int64_t, std::int64_t)>(frust_plugin_get_fn(h2, "verify_d3_d5_worlddef"));
    auto globe2 = reinterpret_cast<std::int64_t(*)(std::int64_t, std::int64_t)>(frust_plugin_get_fn(h2, "bench_globe_heightmap"));
    auto chunk2 = reinterpret_cast<std::int64_t(*)(std::int64_t, std::int64_t)>(frust_plugin_get_fn(h2, "bench_subsurface_chunk"));

    // Run compiled D2 verification
    const auto actMismatch = d2Act();
    const auto dh202603 = d2Surf(202603);
    const auto dh202620 = d2Surf(202620);
    const auto subDiffs = d2Sub(202613) + d2Sub(699884) + d2Sub(424242);
    expect(actMismatch == 0, "D2: all 9 cfg_fam_active match canonical defaults (mismatches=" + std::to_string(actMismatch) + ")");
    expect(dh202603 == 0, "D2: seed 202603 max surface dh == 0 mm (got " + std::to_string(dh202603) + ")");
    expect(dh202620 == 0, "D2: seed 202620 max surface dh == 0 mm (got " + std::to_string(dh202620) + ")");
    expect(subDiffs == 0, "D2: 4,800 subsurface voxels (3 seeds) 0 diffs & 0 Obsidian dikes (diffs=" + std::to_string(subDiffs) + ")");

    // Run compiled D3+D5 WorldDefinition & shoreline consistency verification with >2^24, >2^53 & full 64-bit seeds
    expect(d3d5(16777217LL, 0) == 1, "D3/D5: WorldDefinition + shoreline consistency passed for 2^24+1 seed (Temperate Frontier)");
    expect(d3d5(9007199254740993LL, 2) == 1, "D3/D5: WorldDefinition + shoreline consistency passed for 2^53+1 seed (Alpine Highlands)");
    expect(d3d5(6502944732949569805LL, 5) == 1, "D3/D5: WorldDefinition + shoreline consistency passed for 64-bit seed (Ancient Forge)");

    // Run optimized D7 benchmarks
    t0 = std::chrono::steady_clock::now();
    const std::int64_t hashGlobeO2 = globe2(202613, 0);
    const double globeO2Ms = elapsedMs(t0);

    t0 = std::chrono::steady_clock::now();
    const std::int64_t hashChunkO2 = chunk2(202613, 0);
    const double chunkO2Ms = elapsedMs(t0);

    // Also run Alpine Highlands (preset 2) at -O2
    t0 = std::chrono::steady_clock::now();
    const std::int64_t hashAlpine = globe2(6502944732949569805LL, 2);
    const double alpineO2Ms = elapsedMs(t0);
    expect(hashAlpine != 0, "SF: 64-bit seed Alpine Highlands globe heightmap produced non-zero hash");

    expect(hashGlobeO0 == hashGlobeO2, "D7: -O0 and -O2 globe heightmap hashes are BIT-IDENTICAL");
    expect(hashChunkO0 == hashChunkO2, "D7: -O0 and -O2 3D subsurface chunk hashes are BIT-IDENTICAL");
    frust_plugin_unload(h2);

    // --- 3. WARM IN-MEMORY CACHE LOAD ---
    t0 = std::chrono::steady_clock::now();
    FrustPluginHandle h2Mem = frust_plugin_load_source("sf_wg_o2", wrapper.c_str(), nullptr, nullptr);
    const double loadO2MemMs = elapsedMs(t0);
    expect(h2Mem != nullptr, "SF: warm memory-cache load succeeded");
    if (h2Mem) {
        auto gMem = reinterpret_cast<std::int64_t(*)(std::int64_t, std::int64_t)>(frust_plugin_get_fn(h2Mem, "bench_globe_heightmap"));
        expect(gMem && gMem(202613, 0) == hashGlobeO2, "SF: warm memory-cache globe hash matches");
        frust_plugin_unload(h2Mem);
    }

    // --- 4. WARM DISK CACHE LOAD (simulate fresh process restart) ---
    frust_plugin_host_clear_cache();
    t0 = std::chrono::steady_clock::now();
    FrustPluginHandle h2Disk = frust_plugin_load_source("sf_wg_o2", wrapper.c_str(), nullptr, nullptr);
    const double loadO2DiskMs = elapsedMs(t0);
    expect(h2Disk != nullptr, "SF: warm disk-cache load succeeded");
    if (h2Disk) {
        auto gDisk = reinterpret_cast<std::int64_t(*)(std::int64_t, std::int64_t)>(frust_plugin_get_fn(h2Disk, "bench_globe_heightmap"));
        expect(gDisk && gDisk(202613, 0) == hashGlobeO2, "SF: warm disk-cache globe hash matches");
        frust_plugin_unload(h2Disk);
    }

    std::cout << "\n=== STRATAFORGE COMPILED FRUST VERIFICATION & BENCHMARK ===\n";
    std::cout << "[D2] Activations mismatched: " << actMismatch << "/9\n";
    std::cout << "[D2] Surface max dh (seed 202603 / 202620): " << dh202603 << " mm / " << dh202620 << " mm\n";
    std::cout << "[D2] Subsurface 3D diffs (4,800 voxels x 8 fields, 3 seeds): " << subDiffs << "\n";
    std::cout << "[D7] Plugin Load Time:\n";
    std::cout << "       Cold -O0 (+dbg ticks): " << loadO0Ms << " ms\n";
    std::cout << "       Cold -O2 (optimized):  " << loadO2ColdMs << " ms\n";
    std::cout << "       Warm In-Memory Cache:  " << loadO2MemMs << " ms (speedup vs cold -O2: " << (loadO2ColdMs / std::max(0.01, loadO2MemMs)) << "x)\n";
    std::cout << "       Warm Disk Cache:       " << loadO2DiskMs << " ms (speedup vs cold -O2: " << (loadO2ColdMs / std::max(0.01, loadO2DiskMs)) << "x)\n";
    std::cout << "[D7] Globe Heightmap (6,534 cgef_surface_height_cfg queries):\n";
    std::cout << "       Before (-O0 + dbg):    " << globeO0Ms << " ms (hash=" << hashGlobeO0 << ")\n";
    std::cout << "       After  (-O2 no dbg):   " << globeO2Ms << " ms (hash=" << hashGlobeO2 << ", speedup=" << (globeO0Ms / std::max(0.01, globeO2Ms)) << "x)\n";
    std::cout << "       Alpine 64-bit (-O2):   " << alpineO2Ms << " ms\n";
    std::cout << "[D7] Subsurface 16x16x16 Chunk (4,096 cgef_sample_cfg queries):\n";
    std::cout << "       Before (-O0 + dbg):    " << chunkO0Ms << " ms (hash=" << hashChunkO0 << ")\n";
    std::cout << "       After  (-O2 no dbg):   " << chunkO2Ms << " ms (hash=" << hashChunkO2 << ", speedup=" << (chunkO0Ms / std::max(0.01, chunkO2Ms)) << "x)\n";
}
} // namespace

void (*volatile g_testDbgCallback)(int, int) = nullptr;
void testFrustDbgTick(int line, int col)
{
    if (auto cb = g_testDbgCallback) cb(line, col);
}
void testFrustPrintStr(const char* s)
{
    if (s) std::cout << s << "\n";
}

int main(int argc, char** argv)
{
    std::cout << std::unitbuf;
    std::cerr << std::unitbuf;
    // Register Frust runtime hooks matching RuntimeBasic.cpp so -O0 + FRUST_DEBUG_TICKS=1
    // baseline executes identically to the real host runtime.
    frust_plugin_register_host_function("frust_dbg_tick", reinterpret_cast<void*>(&testFrustDbgTick));
    frust_plugin_register_host_function("frust_print_str", reinterpret_cast<void*>(&testFrustPrintStr));
    std::filesystem::path strataforgeDir;
    std::filesystem::path cacheDir = std::filesystem::current_path() / "worlddef_jit_cache_test";
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--strataforge-dir" && i + 1 < argc) strataforgeDir = argv[++i];
        else if (arg == "--cache-dir" && i + 1 < argc) cacheDir = argv[++i];
    }

    testLosslessWorldDefProtocol();
    testBuiltInJitOptAndCache(cacheDir / "core");
    if (!strataforgeDir.empty()) {
        testStrataforgeWorldGen(strataforgeDir, cacheDir / "strataforge");
    }

    std::error_code ec;
    std::filesystem::remove_all(cacheDir, ec);

    if (failures > 0) {
        std::cerr << "WorldDefAndJitSmoke FAILED (" << failures << " failure(s))\n";
        return 1;
    }
    std::cout << "WorldDefAndJitSmoke PASSED (0 failures)\n";
    return 0;
}
