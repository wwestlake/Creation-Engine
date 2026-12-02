#include "engine/terrain_volume.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace ce::engine
{
namespace
{
constexpr std::uint32_t magic = 0x4C4F5654u; // "TVOL"
constexpr std::uint32_t formatVersion = 1;
constexpr double quantum = 1.0 / 64.0;       // serialized field resolution in metres
constexpr int dirtyMargin = 16;              // samples: the widest apron any level of detail reads (2 samples at stride 8)

std::uint32_t Hash3(int x, int y, int z, std::uint32_t seed)
{
    std::uint32_t h = seed * 0x9E3779B1u;
    h ^= static_cast<std::uint32_t>(x) * 0x85EBCA6Bu;
    h = (h << 13) | (h >> 19);
    h *= 0xC2B2AE35u;
    h ^= static_cast<std::uint32_t>(y) * 0x27D4EB2Fu;
    h = (h << 15) | (h >> 17);
    h *= 0x165667B1u;
    h ^= static_cast<std::uint32_t>(z) * 0x9E3779B9u;
    h ^= h >> 16;
    h *= 0x85EBCA6Bu;
    h ^= h >> 13;
    return h;
}
double Lattice(int x, int y, int z, std::uint32_t seed) { return static_cast<double>(Hash3(x, y, z, seed)) / 4294967295.0 * 2.0 - 1.0; }
double Smooth(double t) { return t * t * (3.0 - 2.0 * t); }
double Lerp(double a, double b, double t) { return a + (b - a) * t; }

double Noise2(double x, double z, std::uint32_t seed)
{
    const double fx = std::floor(x), fz = std::floor(z);
    const int ix = static_cast<int>(fx), iz = static_cast<int>(fz);
    const double tx = Smooth(x - fx), tz = Smooth(z - fz);
    return Lerp(Lerp(Lattice(ix, 0, iz, seed), Lattice(ix + 1, 0, iz, seed), tx),
                Lerp(Lattice(ix, 0, iz + 1, seed), Lattice(ix + 1, 0, iz + 1, seed), tx), tz);
}

double Noise3(double x, double y, double z, std::uint32_t seed)
{
    const double fx = std::floor(x), fy = std::floor(y), fz = std::floor(z);
    const int ix = static_cast<int>(fx), iy = static_cast<int>(fy), iz = static_cast<int>(fz);
    const double tx = Smooth(x - fx), ty = Smooth(y - fy), tz = Smooth(z - fz);
    const auto plane = [&](int dz) {
        return Lerp(Lerp(Lattice(ix, iy, iz + dz, seed), Lattice(ix + 1, iy, iz + dz, seed), tx),
                    Lerp(Lattice(ix, iy + 1, iz + dz, seed), Lattice(ix + 1, iy + 1, iz + dz, seed), tx), ty);
    };
    return Lerp(plane(0), plane(1), tz);
}

double Fbm2(double x, double z, const TerrainGenerator& g)
{
    double amplitude = 1.0, frequency = g.frequency, sum = 0.0, total = 0.0;
    for (int octave = 0; octave < std::clamp(g.octaves, 1, 8); ++octave) {
        sum += amplitude * Noise2(x * frequency, z * frequency, g.seed + static_cast<std::uint32_t>(octave) * 977u);
        total += amplitude;
        amplitude *= g.gain;
        frequency *= g.lacunarity;
    }
    return total > 0.0 ? sum / total : 0.0;
}

template <typename T> void Put(std::vector<std::uint8_t>& out, const T& value)
{
    const auto* bytes = reinterpret_cast<const std::uint8_t*>(&value);
    out.insert(out.end(), bytes, bytes + sizeof(T));
}
template <typename T> bool Get(const std::uint8_t*& cursor, const std::uint8_t* end, T& value)
{
    if (static_cast<std::size_t>(end - cursor) < sizeof(T)) return false;
    std::memcpy(&value, cursor, sizeof(T));
    cursor += sizeof(T);
    return true;
}
} // namespace

bool TerrainVolume::Validate(const Layout& layout, std::string& error)
{
    for (const int chunks : layout.chunks)
        if (chunks < 1 || chunks > 32) { error = "A terrain volume has 1 to 32 chunks along each axis."; return false; }
    if (layout.chunkCells != 16 && layout.chunkCells != 32 && layout.chunkCells != 64) { error = "Chunks have 16, 32 or 64 cells per edge."; return false; }
    if (!(layout.spacing >= 0.125f && layout.spacing <= 16.0f)) { error = "Sample spacing is 0.125 to 16 metres."; return false; }
    if (!std::isfinite(layout.origin.x) || !std::isfinite(layout.origin.y) || !std::isfinite(layout.origin.z)) { error = "The volume origin must be finite."; return false; }
    std::size_t total = 1;
    for (const int chunks : layout.chunks) total *= static_cast<std::size_t>(chunks * layout.chunkCells + 1);
    if (total > maximumSamples) { error = "The volume would hold " + std::to_string(total) + " samples; the limit is " + std::to_string(maximumSamples) + "."; return false; }
    return true;
}

TerrainVolume::TerrainVolume(const Layout& layout) : layout_(layout)
{
    std::string error;
    if (!Validate(layout_, error)) layout_ = Layout{};
    for (int a = 0; a < 3; ++a) samples_[a] = layout_.chunks[a] * layout_.chunkCells + 1;
    const std::size_t total = static_cast<std::size_t>(samples_[0]) * samples_[1] * samples_[2];
    values_.assign(total, 1.0f);       // air
    materials_.assign(total, 0);
    dirty_.assign(static_cast<std::size_t>(layout_.chunks[0]) * layout_.chunks[1] * layout_.chunks[2], 0);
}

DVec3 TerrainVolume::ChunkOrigin(const TerrainChunkCoord& c) const noexcept
{
    const double size = ChunkSize();
    return {layout_.origin.x + c.x * size, layout_.origin.y + c.y * size, layout_.origin.z + c.z * size};
}

DVec3 TerrainVolume::ChunkCentre(const TerrainChunkCoord& c) const noexcept
{
    const auto o = ChunkOrigin(c);
    const double half = ChunkSize() * 0.5;
    return {o.x + half, o.y + half, o.z + half};
}

bool TerrainVolume::Contains(const TerrainChunkCoord& c) const noexcept
{
    return c.x >= 0 && c.y >= 0 && c.z >= 0 && c.x < layout_.chunks[0] && c.y < layout_.chunks[1] && c.z < layout_.chunks[2];
}

std::vector<TerrainChunkCoord> TerrainVolume::AllChunks() const
{
    std::vector<TerrainChunkCoord> out;
    out.reserve(dirty_.size());
    for (int z = 0; z < layout_.chunks[2]; ++z)
        for (int y = 0; y < layout_.chunks[1]; ++y)
            for (int x = 0; x < layout_.chunks[0]; ++x) out.push_back({x, y, z});
    return out;
}

void TerrainVolume::Generate(const TerrainGenerator& g)
{
    const int sx = samples_[0], sy = samples_[1], sz = samples_[2];
    const double spacing = layout_.spacing;
    std::vector<double> height(static_cast<std::size_t>(sx) * sz), slope(static_cast<std::size_t>(sx) * sz);
    const auto heightAt = [&](double wx, double wz) { return g.baseHeight + g.amplitude * Fbm2(wx, wz, g); };
    for (int z = 0; z < sz; ++z)
        for (int x = 0; x < sx; ++x) {
            const double wx = x * spacing, wz = z * spacing;
            const double dx = (heightAt(wx + spacing, wz) - heightAt(wx - spacing, wz)) / (2.0 * spacing);
            const double dz = (heightAt(wx, wz + spacing) - heightAt(wx, wz - spacing)) / (2.0 * spacing);
            const auto column = static_cast<std::size_t>(z) * sx + x;
            height[column] = heightAt(wx, wz);
            slope[column] = std::atan(std::sqrt(dx * dx + dz * dz)) * 180.0 / 3.14159265358979323846;
        }
    for (int z = 0; z < sz; ++z)
        for (int y = 0; y < sy; ++y)
            for (int x = 0; x < sx; ++x) {
                const auto column = static_cast<std::size_t>(z) * sx + x;
                const double h = height[column], wy = y * spacing;
                double value = wy - h;
                if (g.caves && wy < h - 3.0 && wy > 2.0) {
                    const double n = Noise3(x * spacing * g.caveFrequency, wy * g.caveFrequency, z * spacing * g.caveFrequency, g.seed ^ 0xCA7E5u) * 0.5 + 0.5;
                    if (n > g.caveThreshold) value = std::max(value, (n - g.caveThreshold) * 12.0);
                }
                std::uint16_t material = g.deepMaterial;
                if (h - wy <= g.surfaceDepth) {
                    material = 0;
                    for (const auto& rule : g.rules)
                        if (h >= rule.minHeight && h <= rule.maxHeight && slope[column] >= rule.minSlopeDegrees && slope[column] <= rule.maxSlopeDegrees) { material = rule.material; break; }
                }
                const auto index = Index(x, y, z);
                values_[index] = static_cast<float>(value);
                materials_[index] = std::min<std::uint16_t>(material, terrainMaximumMaterial);
            }
    std::fill(dirty_.begin(), dirty_.end(), static_cast<std::uint8_t>(1));
}

void TerrainVolume::MarkAround(int x0, int y0, int z0, int x1, int y1, int z1, std::vector<TerrainChunkCoord>& out)
{
    const int cells = layout_.chunkCells;
    const auto lo = [&](int s, int axis) { return std::clamp((s - dirtyMargin) / cells - ((s - dirtyMargin) < 0 ? 1 : 0), 0, layout_.chunks[axis] - 1); };
    const auto hi = [&](int s, int axis) { return std::clamp((s + dirtyMargin) / cells, 0, layout_.chunks[axis] - 1); };
    for (int cz = lo(z0, 2); cz <= hi(z1, 2); ++cz)
        for (int cy = lo(y0, 1); cy <= hi(y1, 1); ++cy)
            for (int cx = lo(x0, 0); cx <= hi(x1, 0); ++cx) {
                const auto flag = (static_cast<std::size_t>(cz) * layout_.chunks[1] + cy) * layout_.chunks[0] + cx;
                if (!dirty_[flag] || std::find(out.begin(), out.end(), TerrainChunkCoord{cx, cy, cz}) == out.end()) out.push_back({cx, cy, cz});
                dirty_[flag] = 1;
            }
}

bool TerrainVolume::Apply(const TerrainEdit& edit, std::vector<TerrainChunkCoord>& affected, std::string& error)
{
    affected.clear();
    if (!std::isfinite(edit.centre.x) || !std::isfinite(edit.centre.y) || !std::isfinite(edit.centre.z)) { error = "The brush position must be finite."; return false; }
    if (!(edit.radius > 0.0) || edit.radius > terrainMaximumBrushRadius) { error = "The brush radius is more than 0 and at most " + std::to_string(static_cast<int>(terrainMaximumBrushRadius)) + " metres."; return false; }
    if (!std::isfinite(edit.strength) || edit.strength < 0.0 || edit.strength > terrainMaximumStrength) { error = "The brush strength is 0 to " + std::to_string(static_cast<int>(terrainMaximumStrength)) + "."; return false; }
    if (edit.op == TerrainBrushOp::paint && edit.material > terrainMaximumMaterial) { error = "Paint material ids are 0 to " + std::to_string(terrainMaximumMaterial) + "."; return false; }

    const double spacing = layout_.spacing;
    const double px = (edit.centre.x - layout_.origin.x) / spacing, py = (edit.centre.y - layout_.origin.y) / spacing, pz = (edit.centre.z - layout_.origin.z) / spacing;
    const double reach = edit.radius / spacing;
    const int x0 = std::max(0, static_cast<int>(std::floor(px - reach))), x1 = std::min(samples_[0] - 1, static_cast<int>(std::ceil(px + reach)));
    const int y0 = std::max(0, static_cast<int>(std::floor(py - reach))), y1 = std::min(samples_[1] - 1, static_cast<int>(std::ceil(py + reach)));
    const int z0 = std::max(0, static_cast<int>(std::floor(pz - reach))), z1 = std::min(samples_[2] - 1, static_cast<int>(std::ceil(pz + reach)));
    if (x0 > x1 || y0 > y1 || z0 > z1) return true; // entirely outside the volume

    const auto weight = [&](int x, int y, int z) {
        const double dx = (x - px) * spacing, dy = (y - py) * spacing, dz = (z - pz) * spacing;
        const double d = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (d >= edit.radius) return 0.0;
        const double t = 1.0 - d / edit.radius;
        return t * t * (3.0 - 2.0 * t);
    };

    bool changed = false;
    if (edit.op == TerrainBrushOp::smooth) {
        const int w = x1 - x0 + 1, h = y1 - y0 + 1, d = z1 - z0 + 1;
        std::vector<float> next(static_cast<std::size_t>(w) * h * d);
        const double blend = std::min(edit.strength, 1.0) * 0.5;
        for (int z = z0; z <= z1; ++z)
            for (int y = y0; y <= y1; ++y)
                for (int x = x0; x <= x1; ++x) {
                    const double v = Value(x, y, z), k = weight(x, y, z) * blend;
                    const double average = (Value(x - 1, y, z) + Value(x + 1, y, z) + Value(x, y - 1, z) + Value(x, y + 1, z) + Value(x, y, z - 1) + Value(x, y, z + 1)) / 6.0;
                    next[(static_cast<std::size_t>(z - z0) * h + (y - y0)) * w + (x - x0)] = static_cast<float>(v + (average - v) * k);
                }
        for (int z = z0; z <= z1; ++z)
            for (int y = y0; y <= y1; ++y)
                for (int x = x0; x <= x1; ++x) values_[Index(x, y, z)] = next[(static_cast<std::size_t>(z - z0) * h + (y - y0)) * w + (x - x0)];
        changed = true;
    } else {
        for (int z = z0; z <= z1; ++z)
            for (int y = y0; y <= y1; ++y)
                for (int x = x0; x <= x1; ++x) {
                    const double k = weight(x, y, z);
                    if (k <= 0.0) continue;
                    auto& v = values_[Index(x, y, z)];
                    switch (edit.op) {
                        case TerrainBrushOp::raise: v -= static_cast<float>(edit.strength * k); changed = true; break;
                        case TerrainBrushOp::lower: v += static_cast<float>(edit.strength * k); changed = true; break;
                        case TerrainBrushOp::flatten: {
                            const double target = (y - py) * spacing;
                            v = static_cast<float>(v + (target - v) * std::min(edit.strength, 1.0) * 0.25 * k);
                            changed = true;
                            break;
                        }
                        case TerrainBrushOp::paint:
                            if (std::fabs(v) < spacing * 3.0 && k > 0.25) { materials_[Index(x, y, z)] = edit.material; changed = true; }
                            break;
                        case TerrainBrushOp::smooth: break;
                    }
                }
    }
    if (changed) MarkAround(x0, y0, z0, x1, y1, z1, affected);
    return true;
}

std::vector<TerrainChunkCoord> TerrainVolume::TakeDirty()
{
    std::vector<TerrainChunkCoord> out;
    for (int z = 0; z < layout_.chunks[2]; ++z)
        for (int y = 0; y < layout_.chunks[1]; ++y)
            for (int x = 0; x < layout_.chunks[0]; ++x) {
                const auto flag = (static_cast<std::size_t>(z) * layout_.chunks[1] + y) * layout_.chunks[0] + x;
                if (dirty_[flag]) { out.push_back({x, y, z}); dirty_[flag] = 0; }
            }
    return out;
}

std::size_t TerrainVolume::DirtyCount() const noexcept
{
    return static_cast<std::size_t>(std::count(dirty_.begin(), dirty_.end(), static_cast<std::uint8_t>(1)));
}

float TerrainVolume::Value(int x, int y, int z) const noexcept
{
    return values_[Index(std::clamp(x, 0, samples_[0] - 1), std::clamp(y, 0, samples_[1] - 1), std::clamp(z, 0, samples_[2] - 1))];
}

std::uint16_t TerrainVolume::MaterialAt(int x, int y, int z) const noexcept
{
    return materials_[Index(std::clamp(x, 0, samples_[0] - 1), std::clamp(y, 0, samples_[1] - 1), std::clamp(z, 0, samples_[2] - 1))];
}

float TerrainVolume::Interpolated(const DVec3& position) const noexcept
{
    const double spacing = layout_.spacing;
    const double fx = std::clamp((position.x - layout_.origin.x) / spacing, 0.0, samples_[0] - 1.0);
    const double fy = std::clamp((position.y - layout_.origin.y) / spacing, 0.0, samples_[1] - 1.0);
    const double fz = std::clamp((position.z - layout_.origin.z) / spacing, 0.0, samples_[2] - 1.0);
    const int x = std::min(static_cast<int>(fx), samples_[0] - 2), y = std::min(static_cast<int>(fy), samples_[1] - 2), z = std::min(static_cast<int>(fz), samples_[2] - 2);
    const double tx = fx - x, ty = fy - y, tz = fz - z;
    const auto at = [&](int dx, int dy, int dz) { return static_cast<double>(values_[Index(x + dx, y + dy, z + dz)]); };
    const auto lerp = [](double a, double b, double t) { return a + (b - a) * t; };
    const double c00 = lerp(at(0, 0, 0), at(1, 0, 0), tx), c10 = lerp(at(0, 1, 0), at(1, 1, 0), tx);
    const double c01 = lerp(at(0, 0, 1), at(1, 0, 1), tx), c11 = lerp(at(0, 1, 1), at(1, 1, 1), tx);
    return static_cast<float>(lerp(lerp(c00, c10, ty), lerp(c01, c11, ty), tz));
}

std::optional<double> TerrainVolume::Raycast(const DVec3& origin, const DVec3& direction, double maxDistance) const
{
    const double extent[3] = {(samples_[0] - 1) * static_cast<double>(layout_.spacing), (samples_[1] - 1) * static_cast<double>(layout_.spacing), (samples_[2] - 1) * static_cast<double>(layout_.spacing)};
    const double o[3] = {origin.x - layout_.origin.x, origin.y - layout_.origin.y, origin.z - layout_.origin.z};
    const double d[3] = {direction.x, direction.y, direction.z};
    double t0 = 0.0, t1 = maxDistance;
    for (int a = 0; a < 3; ++a) {
        if (std::fabs(d[a]) < 1.0e-12) { if (o[a] < 0.0 || o[a] > extent[a]) return std::nullopt; continue; }
        double near = (0.0 - o[a]) / d[a], far = (extent[a] - o[a]) / d[a];
        if (near > far) std::swap(near, far);
        t0 = std::max(t0, near);
        t1 = std::min(t1, far);
        if (t0 > t1) return std::nullopt;
    }
    const double step = std::max(layout_.spacing * 0.5, 0.05);
    const auto at = [&](double t) { return DVec3{origin.x + direction.x * t, origin.y + direction.y * t, origin.z + direction.z * t}; };
    double previous = t0;
    if (Interpolated(at(t0)) < 0.0f) return t0 <= 1.0e-9 ? 0.0 : t0;
    for (double t = t0 + step;; t += step) {
        const double here = std::min(t, t1);
        if (Interpolated(at(here)) < 0.0f) {
            double lo = previous, hi = here;
            for (int i = 0; i < 12; ++i) {
                const double mid = 0.5 * (lo + hi);
                (Interpolated(at(mid)) < 0.0f ? hi : lo) = mid;
            }
            return hi;
        }
        previous = here;
        if (here >= t1) return std::nullopt;
    }
}

bool TerrainVolume::ExtractChunk(const TerrainChunkCoord& c, int level, std::vector<float>& values, std::vector<std::uint16_t>& materials, FieldChunk& chunk) const
{
    if (!Contains(c) || level < 0) return false;
    const int cells = layout_.chunkCells >> level;
    if (cells < 4) return false;
    const int stride = 1 << level;
    const int n = FieldSamplesPerAxis(cells);
    values.resize(static_cast<std::size_t>(n) * n * n);
    materials.resize(values.size());
    for (int k = 0; k < n; ++k) {
        const int gz = std::clamp(c.z * layout_.chunkCells + (k - fieldApron) * stride, 0, samples_[2] - 1);
        for (int j = 0; j < n; ++j) {
            const int gy = std::clamp(c.y * layout_.chunkCells + (j - fieldApron) * stride, 0, samples_[1] - 1);
            for (int i = 0; i < n; ++i) {
                const int gx = std::clamp(c.x * layout_.chunkCells + (i - fieldApron) * stride, 0, samples_[0] - 1);
                const auto index = Index(gx, gy, gz);
                const auto out = (static_cast<std::size_t>(k) * n + j) * n + i;
                values[out] = values_[index];
                materials[out] = materials_[index];
            }
        }
    }
    const auto origin = ChunkOrigin(c);
    chunk = {};
    chunk.cells = {cells, cells, cells};
    chunk.spacing = layout_.spacing * static_cast<float>(stride);
    chunk.origin = {origin.x, origin.y, origin.z};
    chunk.values = values;
    chunk.materials = materials;
    chunk.isoValue = 0.0f;
    return true;
}

std::vector<std::uint8_t> TerrainVolume::Serialize() const
{
    std::vector<std::uint8_t> out;
    out.reserve(64 + values_.size() * 4);
    Put(out, magic);
    Put(out, formatVersion);
    for (const int chunks : layout_.chunks) Put(out, static_cast<std::int32_t>(chunks));
    Put(out, static_cast<std::int32_t>(layout_.chunkCells));
    Put(out, layout_.spacing);
    Put(out, layout_.origin.x);
    Put(out, layout_.origin.y);
    Put(out, layout_.origin.z);
    for (const float v : values_) Put(out, static_cast<std::int16_t>(std::clamp(std::lround(static_cast<double>(v) / quantum), -32767l, 32767l)));
    for (const auto m : materials_) Put(out, m);
    return out;
}

bool TerrainVolume::Deserialize(const std::uint8_t* data, std::size_t size, std::string& error)
{
    const std::uint8_t* cursor = data;
    const std::uint8_t* end = data + size;
    std::uint32_t tag = 0, version = 0;
    if (!Get(cursor, end, tag) || tag != magic) { error = "The data is not a terrain volume."; return false; }
    if (!Get(cursor, end, version) || version != formatVersion) { error = "The terrain volume is format version " + std::to_string(version) + "; this build reads version " + std::to_string(formatVersion) + "."; return false; }
    Layout layout;
    std::int32_t value = 0;
    for (auto& chunks : layout.chunks) { if (!Get(cursor, end, value)) { error = "The terrain volume is truncated."; return false; } chunks = value; }
    if (!Get(cursor, end, value)) { error = "The terrain volume is truncated."; return false; }
    layout.chunkCells = value;
    if (!Get(cursor, end, layout.spacing) || !Get(cursor, end, layout.origin.x) || !Get(cursor, end, layout.origin.y) || !Get(cursor, end, layout.origin.z)) { error = "The terrain volume is truncated."; return false; }
    if (!Validate(layout, error)) return false;
    TerrainVolume loaded(layout);
    const std::size_t total = loaded.values_.size();
    if (static_cast<std::size_t>(end - cursor) != total * (sizeof(std::int16_t) + sizeof(std::uint16_t))) { error = "The terrain volume's sample data has the wrong size."; return false; }
    for (std::size_t i = 0; i < total; ++i) {
        std::int16_t q = 0;
        Get(cursor, end, q);
        loaded.values_[i] = static_cast<float>(q * quantum);
    }
    for (std::size_t i = 0; i < total; ++i) {
        std::uint16_t m = 0;
        Get(cursor, end, m);
        if (m > terrainMaximumMaterial) { error = "The terrain volume names a material above " + std::to_string(terrainMaximumMaterial) + "."; return false; }
        loaded.materials_[i] = m;
    }
    std::fill(loaded.dirty_.begin(), loaded.dirty_.end(), static_cast<std::uint8_t>(1));
    *this = std::move(loaded);
    return true;
}
} // namespace ce::engine
