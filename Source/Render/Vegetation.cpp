#include "Render/Vegetation.h"

#include <algorithm>
#include <cmath>

namespace ce::render
{
namespace
{
constexpr float pi = 3.14159265358979f;

std::uint64_t Mix(std::uint64_t x)
{
    x += 0x9e3779b97f4a7c15ull;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ull;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebull;
    return x ^ (x >> 31);
}

float Unit(std::uint64_t& state)
{
    state = Mix(state);
    return static_cast<float>(state >> 40) / static_cast<float>(1ull << 24);
}
} // namespace

Matrix Multiply(const Matrix& a, const Matrix& b)
{
    Matrix c{};
    for (int col = 0; col < 4; ++col)
        for (int row = 0; row < 4; ++row) {
            float sum = 0.0f;
            for (int k = 0; k < 4; ++k) sum += a[k * 4 + row] * b[col * 4 + k];
            c[col * 4 + row] = sum;
        }
    return c;
}

Matrix AffineInverse(const Matrix& m)
{
    const float a = m[0], b = m[4], c = m[8], d = m[1], e = m[5], f = m[9], g = m[2], h = m[6], k = m[10];
    const float det = a * (e * k - f * h) - b * (d * k - f * g) + c * (d * h - e * g);
    Matrix r{};
    if (std::abs(det) < 1e-12f) { r[0] = r[5] = r[10] = r[15] = 1.0f; return r; }
    const float inv = 1.0f / det;
    // Row-major 3x3 inverse, written back column-major.
    const float i00 = (e * k - f * h) * inv, i01 = (c * h - b * k) * inv, i02 = (b * f - c * e) * inv;
    const float i10 = (f * g - d * k) * inv, i11 = (a * k - c * g) * inv, i12 = (c * d - a * f) * inv;
    const float i20 = (d * h - e * g) * inv, i21 = (b * g - a * h) * inv, i22 = (a * e - b * d) * inv;
    r[0] = i00; r[4] = i01; r[8] = i02;
    r[1] = i10; r[5] = i11; r[9] = i12;
    r[2] = i20; r[6] = i21; r[10] = i22;
    const float tx = m[12], ty = m[13], tz = m[14];
    r[12] = -(i00 * tx + i01 * ty + i02 * tz);
    r[13] = -(i10 * tx + i11 * ty + i12 * tz);
    r[14] = -(i20 * tx + i21 * ty + i22 * tz);
    r[15] = 1.0f;
    return r;
}

std::vector<VegetationInstance> ScatterVegetation(const VegetationSettings& s)
{
    const int count = std::clamp(s.count, 0, 20000);
    std::vector<VegetationInstance> result;
    result.reserve(static_cast<std::size_t>(count));
    if (count == 0 || !(s.sizeX > 0.0f) || !(s.sizeZ > 0.0f)) return result;
    // Jittered grid: even cover without clumps or gaps. Cells are shuffled so a smaller count still covers the whole area.
    const float aspect = s.sizeX / s.sizeZ;
    const int columns = std::max(1, static_cast<int>(std::ceil(std::sqrt(count * aspect))));
    const int rows = std::max(1, (count + columns - 1) / columns);
    std::vector<int> cells(static_cast<std::size_t>(columns * rows));
    for (std::size_t i = 0; i < cells.size(); ++i) cells[i] = static_cast<int>(i);
    std::uint64_t state = Mix(static_cast<std::uint64_t>(static_cast<std::uint32_t>(s.seed)) * 0x100000001b3ull + 7);
    for (std::size_t i = cells.size(); i > 1; --i) std::swap(cells[i - 1], cells[static_cast<std::size_t>(Unit(state) * i) % i]);
    const float cellX = s.sizeX / columns, cellZ = s.sizeZ / rows;
    const float lowScale = std::min(s.minScale, s.maxScale), highScale = std::max(s.minScale, s.maxScale);
    for (int i = 0; i < count; ++i) {
        const int cell = cells[static_cast<std::size_t>(i)];
        VegetationInstance v;
        v.x = -s.sizeX * 0.5f + (cell % columns + Unit(state)) * cellX;
        v.z = -s.sizeZ * 0.5f + (cell / columns + Unit(state)) * cellZ;
        v.yaw = s.randomYaw ? Unit(state) * 2.0f * pi : 0.0f;
        v.scale = lowScale + (highScale - lowScale) * Unit(state);
        v.keep = Unit(state);
        v.phase = Unit(state) * 2.0f * pi;
        result.push_back(v);
    }
    return result;
}

void BuildVegetationFrame(const VegetationSettings& s, const std::vector<VegetationInstance>& instances, const Matrix& world,
                          const VegetationModel& near, const VegetationModel& far, const std::array<float, 3>& camera, double seconds,
                          bool castShadows, std::vector<VegetationDraw>& out, VegetationFrameStats& stats)
{
    if (near.parts.empty()) return;
    const auto& farModel = far.parts.empty() ? near : far;
    const std::size_t first = out.size();
    for (const auto& part : near.parts) out.push_back({ part.mesh, part.material, {}, 0, castShadows });
    const std::size_t farFirst = out.size();
    if (&farModel != &near)
        for (const auto& part : farModel.parts) out.push_back({ part.mesh, part.material, {}, 0, castShadows });
    const float lod = std::max(0.0f, s.lodDistance), maxDistance = std::max(lod, s.maxDistance);
    const float direction = s.windDirectionDegrees * pi / 180.0f;
    const float windX = std::cos(direction), windZ = std::sin(direction);
    const double time = seconds * s.windSpeed;
    for (const auto& v : instances) {
        // Where the copy stands, in the world.
        const float wx = world[0] * v.x + world[8] * v.z + world[12];
        const float wy = world[1] * v.x + world[9] * v.z + world[13];
        const float wz = world[2] * v.x + world[10] * v.z + world[14];
        const float dx = wx - camera[0], dy = wy - camera[1], dz = wz - camera[2];
        const float distance = std::sqrt(dx * dx + dy * dy + dz * dz);
        const bool isNear = distance <= lod;
        if (!isNear) {
            // Thinned evenly: at lodDistance every copy, at maxDistance none.
            const float fraction = maxDistance > lod ? 1.0f - (distance - lod) / (maxDistance - lod) : 0.0f;
            if (v.keep >= fraction) { ++stats.culled; continue; }
        }
        const auto& model = isNear ? near : farModel;
        const std::size_t base = isNear ? first : (&farModel == &near ? first : farFirst);
        // Instance: translate * rotate(yaw) * scale, then the wind's shear about the model's base (sway grows with height).
        const float c = std::cos(v.yaw), sn = std::sin(v.yaw);
        Matrix instance{ c * v.scale, 0, -sn * v.scale, 0, 0, v.scale, 0, 0, sn * v.scale, 0, c * v.scale, 0, v.x, 0, v.z, 1 };
        const float sway = s.windStrength / std::max(0.05f, model.height * v.scale)
                         * static_cast<float>(std::sin(time + v.phase) * 0.8 + std::sin(time * 2.3 + v.phase * 1.7) * 0.2);
        // Shear in the vegetation's space: x += k (y - base), z += k (y - base); it is applied after the copy's own scale.
        Matrix shear{ 1, 0, 0, 0, sway * windX, 1, sway * windZ, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
        const float baseY = model.baseY * v.scale;
        shear[12] = -sway * windX * baseY;
        shear[14] = -sway * windZ * baseY;
        const Matrix placed = Multiply(world, Multiply(instance, Multiply(AffineInverse(Matrix{ v.scale, 0, 0, 0, 0, v.scale, 0, 0, 0, 0, v.scale, 0, 0, 0, 0, 1 }),
                                                                          Multiply(shear, Matrix{ v.scale, 0, 0, 0, 0, v.scale, 0, 0, 0, 0, v.scale, 0, 0, 0, 0, 1 }))));
        for (std::size_t p = 0; p < model.parts.size(); ++p) {
            auto& draw = out[base + p];
            const auto m = Multiply(placed, model.parts[p].local);
            draw.matrices.insert(draw.matrices.end(), m.begin(), m.end());
            ++draw.count;
        }
        if (isNear) ++stats.near;
        else ++stats.far;
    }
    out.erase(std::remove_if(out.begin() + static_cast<std::ptrdiff_t>(first), out.end(), [](const VegetationDraw& d) { return d.count == 0; }), out.end());
}
} // namespace ce::render
