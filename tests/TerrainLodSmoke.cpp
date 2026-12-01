#include "engine/scalar_field_mesher.h"
#include "engine/terrain_lod.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <iostream>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace
{
using namespace ce::engine;
int failures = 0;
void expect(bool ok, const char* what) { if (!ok) { std::cerr << "FAIL: " << what << '\n'; ++failures; } }

// A bumpy height field: solid below, so the field is y - height.
double Height(double x, double z) { return 12.0 + 4.0 * std::sin(0.45 * x) + 3.0 * std::cos(0.37 * z) + 2.0 * std::sin(0.2 * (x + z)); }
float Terrain(double x, double y, double z) { return static_cast<float>(y - Height(x, z)); }
// A ball of radius 12 centred on the seam: solid inside, with every orientation of surface crossing the shared face.
constexpr double ballRadius = 12.0;
float Ball(double x, double y, double z) { return static_cast<float>(std::sqrt((x - 32.0) * (x - 32.0) + (y - 16.0) * (y - 16.0) + (z - 16.0) * (z - 16.0)) - ballRadius); }
using FieldFn = float (*)(double, double, double);

std::vector<float> Sample(std::array<int, 3> cells, std::array<double, 3> origin, float spacing, FieldFn field)
{
    const int s = FieldSamplesPerAxis(cells[0]), sy = FieldSamplesPerAxis(cells[1]), sz = FieldSamplesPerAxis(cells[2]);
    std::vector<float> values(static_cast<std::size_t>(s) * sy * sz);
    for (int z = 0; z < sz; ++z) for (int y = 0; y < sy; ++y) for (int x = 0; x < s; ++x)
        values[(static_cast<std::size_t>(z) * sy + y) * s + x] = field(origin[0] + (x - 2) * spacing, origin[1] + (y - 2) * spacing, origin[2] + (z - 2) * spacing);
    return values;
}
FieldMesh MeshChunk(std::array<int, 3> cells, std::array<double, 3> origin, float spacing, std::uint8_t skirtFaces = 0, float skirtDepth = 0.0f, FieldFn field = Terrain)
{
    const auto values = Sample(cells, origin, spacing, field);
    FieldChunk chunk;
    chunk.cells = cells; chunk.spacing = spacing; chunk.origin = origin; chunk.values = values;
    chunk.skirtFaces = skirtFaces; chunk.skirtDepth = skirtDepth;
    FieldMesh mesh;
    std::string error;
    if (!MeshScalarField(chunk, mesh, error)) { std::cerr << "mesh failed: " << error << '\n'; ++failures; }
    return mesh;
}

struct Triangle { double a[3], b[3], c[3]; };
void Append(const FieldMesh& mesh, std::vector<Triangle>& out)
{
    const auto vertex = [&](std::uint32_t i, double* p) { for (int axis = 0; axis < 3; ++axis) p[axis] = mesh.origin[axis] + mesh.positions[i * 3 + axis]; };
    for (std::size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
        Triangle t;
        vertex(mesh.indices[i], t.a); vertex(mesh.indices[i + 1], t.b); vertex(mesh.indices[i + 2], t.c);
        out.push_back(t);
    }
}

// The height at which a vertical ray, dropped from above through (x, z), first meets the triangles; nullopt if it meets none.
std::optional<double> DropRay(const std::vector<Triangle>& triangles, double x, double z, double top)
{
    std::optional<double> best;
    for (const auto& t : triangles) {
        const double minX = std::min({t.a[0], t.b[0], t.c[0]}), maxX = std::max({t.a[0], t.b[0], t.c[0]});
        const double minZ = std::min({t.a[2], t.b[2], t.c[2]}), maxZ = std::max({t.a[2], t.b[2], t.c[2]});
        if (x < minX || x > maxX || z < minZ || z > maxZ) continue;
        // Barycentric position of (x, z) in the triangle's projection to the xz plane.
        const double d = (t.b[2] - t.c[2]) * (t.a[0] - t.c[0]) + (t.c[0] - t.b[0]) * (t.a[2] - t.c[2]);
        if (std::fabs(d) < 1.0e-12) continue; // a triangle seen edge-on from above covers no area
        const double u = ((t.b[2] - t.c[2]) * (x - t.c[0]) + (t.c[0] - t.b[0]) * (z - t.c[2])) / d;
        const double v = ((t.c[2] - t.a[2]) * (x - t.c[0]) + (t.a[0] - t.c[0]) * (z - t.c[2])) / d;
        const double w = 1.0 - u - v;
        if (u < 0.0 || v < 0.0 || w < 0.0) continue;
        const double y = u * t.a[1] + v * t.b[1] + w * t.c[1];
        if (y <= top && (!best || y > *best)) best = y;
    }
    return best;
}

// Looks straight down through the seam between a fine chunk and a coarser one and counts the places where the eye would see
// into the solid (no surface at all) or a surface far from the terrain.
[[maybe_unused]] int SeamLeaks(const std::vector<Triangle>& triangles, double seamX, int& samples)
{
    int bad = 0;
    samples = 0;
    for (double x = seamX - 6.0; x <= seamX + 6.0; x += 0.071)
        for (double z = 8.0; z <= 24.0; z += 0.083) {
            ++samples;
            const auto hit = DropRay(triangles, x, z, 31.0);
            if (!hit || std::fabs(*hit - Height(x, z)) > 3.0) ++bad;
        }
    return bad;
}

// Rays from many directions above the terrain, aimed at points of the true surface near the seam. The eye sees a hole where a ray
// reaches the point's neighbourhood without meeting any surface, so a hit beyond the point (past the solid's skin) is a leak.
bool RayHits(const std::vector<Triangle>& triangles, const double* o, const double* d, double maxT, double& tOut)
{
    double best = maxT + 1.0;
    for (const auto& t : triangles) {
        const double e1[3] = {t.b[0] - t.a[0], t.b[1] - t.a[1], t.b[2] - t.a[2]}, e2[3] = {t.c[0] - t.a[0], t.c[1] - t.a[1], t.c[2] - t.a[2]};
        const double p[3] = {d[1] * e2[2] - d[2] * e2[1], d[2] * e2[0] - d[0] * e2[2], d[0] * e2[1] - d[1] * e2[0]};
        const double det = e1[0] * p[0] + e1[1] * p[1] + e1[2] * p[2];
        if (std::fabs(det) < 1.0e-12) continue;
        const double inv = 1.0 / det;
        const double s[3] = {o[0] - t.a[0], o[1] - t.a[1], o[2] - t.a[2]};
        const double u = (s[0] * p[0] + s[1] * p[1] + s[2] * p[2]) * inv;
        if (u < 0.0 || u > 1.0) continue;
        const double q[3] = {s[1] * e1[2] - s[2] * e1[1], s[2] * e1[0] - s[0] * e1[2], s[0] * e1[1] - s[1] * e1[0]};
        const double v = (d[0] * q[0] + d[1] * q[1] + d[2] * q[2]) * inv;
        if (v < 0.0 || u + v > 1.0) continue;
        const double tt = (e2[0] * q[0] + e2[1] * q[1] + e2[2] * q[2]) * inv;
        if (tt > 1.0e-6 && tt < best) best = tt;
    }
    tOut = best;
    return best <= maxT;
}
std::map<int, int> leakColumns; // x (whole metres) -> leaks, for diagnosis
int debugPrints = 0;
int SeamLeaksFromAbove(const std::vector<Triangle>& triangles, double seamX, int& rays)
{
    leakColumns.clear();
    static const double directions[8][3] = {{0, 1, 0}, {0.5, 1, 0}, {-0.5, 1, 0}, {0, 1, 0.5}, {0, 1, -0.5}, {0.4, 1, 0.4}, {-0.4, 1, -0.4}, {0.4, 1, -0.4}};
    int bad = 0;
    rays = 0;
    for (double x = seamX - 3.0; x <= seamX + 3.0; x += 0.5)
        for (double z = 10.0; z <= 22.0; z += 0.6) {
            const double target[3] = {x, Height(x, z), z};
            for (const auto& raw : directions) {
                const double length = std::sqrt(raw[0] * raw[0] + raw[1] * raw[1] + raw[2] * raw[2]);
                const double d[3] = {-raw[0] / length, -raw[1] / length, -raw[2] / length}; // toward the terrain
                const double o[3] = {target[0] - d[0] * 14.0, target[1] - d[1] * 14.0, target[2] - d[2] * 14.0};
                // A ray that skims the terrain (less than 30 degrees to its surface) may genuinely not meet it; it says nothing
                // about the seam, so it is not cast.
                const double e = 1.0e-3;
                const double hx = (Height(x + e, z) - Height(x - e, z)) / (2.0 * e), hz = (Height(x, z + e) - Height(x, z - e)) / (2.0 * e);
                const double normalLength = std::sqrt(hx * hx + 1.0 + hz * hz);
                if (-(d[0] * -hx + d[1] * 1.0 + d[2] * -hz) / normalLength < 0.5) continue;
                ++rays;
                double t = 0.0;
                // The ray should meet the skin within a couple of metres of the target: at t = 14 (+- 3). Missing it, or meeting
                // only something beyond it, is a view through the seam.
                if (!RayHits(triangles, o, d, 14.0 + 3.0, t) || t > 14.0 + 3.0) { ++bad; ++leakColumns[static_cast<int>(std::floor(x))]; if (debugPrints > 0) { --debugPrints; std::printf("  leak x=%.2f z=%.2f dir=(%.2f,%.2f,%.2f) height=%.2f origin y=%.2f t=%.2f\n", x, z, raw[0], raw[1], raw[2], target[1], o[1], t); } }
            }
        }
    return bad;
}

// Rays aimed at the ball near the seam from outside along (and near) its surface normals. The ball is closed, so a ray that finds a
// hole in the shell does not stop at the near side: it meets the far side, past the near skin, and counts as a leak.
int BallSeamLeaks(const std::vector<Triangle>& triangles, int& rays)
{
    constexpr double pi = 3.14159265358979323846;
    int bad = 0;
    rays = 0;
    for (int azimuth = 0; azimuth < 360; azimuth += 4)
        for (int elevation = -84; elevation <= 84; elevation += 4) {
            const double az = azimuth * pi / 180.0, el = elevation * pi / 180.0;
            const double n[3] = {std::cos(el) * std::cos(az), std::sin(el), std::cos(el) * std::sin(az)};
            const double target[3] = {32.0 + ballRadius * n[0], 16.0 + ballRadius * n[1], 16.0 + ballRadius * n[2]};
            if (std::fabs(target[0] - 32.0) > 4.0) continue;
            for (int k = 0; k < 3; ++k) {
                // The ray comes from outside, tilted a little off the normal (up to about 25 degrees).
                double d[3] = {-n[0], -n[1], -n[2]};
                if (k == 1) { d[0] += 0.3 * n[1]; d[1] -= 0.3 * n[0]; }
                if (k == 2) { d[2] += 0.3 * n[1]; d[1] -= 0.3 * n[2]; }
                const double length = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
                for (double& c : d) c /= length;
                const double o[3] = {target[0] - d[0] * 14.0, target[1] - d[1] * 14.0, target[2] - d[2] * 14.0};
                ++rays;
                double t = 0.0;
                if (!RayHits(triangles, o, d, 14.0 + 3.0, t)) ++bad;
            }
        }
    return bad;
}

double Milliseconds(const std::chrono::steady_clock::time_point& start)
{
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}
} // namespace

int main(int argc, char** argv)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc > 1 && std::string(argv[1]) == "control") {
        std::vector<Triangle> control;
        Append(MeshChunk({32, 32, 32}, {0, 0, 0}, 1.0f), control);
        Append(MeshChunk({32, 32, 32}, {32, 0, 0}, 1.0f), control);
        int rays = 0;
        debugPrints = 12;
        std::printf("control leaks %d of %d\n", SeamLeaksFromAbove(control, 32.0, rays), rays);
        // One leaking ray, followed along its length: where it is relative to the mesh surface straight below it.
        {
            const double target[3] = {29.0, Height(29.0, 18.70), 18.70};
            const double raw[3] = {0.4, 1.0, -0.4};
            const double len = std::sqrt(raw[0] * raw[0] + raw[1] * raw[1] + raw[2] * raw[2]);
            const double d[3] = {-raw[0] / len, -raw[1] / len, -raw[2] / len};
            for (double t = 8.0; t <= 18.0; t += 1.0) {
                const double px = target[0] - d[0] * (14.0 - t), py = target[1] - d[1] * (14.0 - t), pz = target[2] - d[2] * (14.0 - t);
                const auto below = DropRay(control, px, pz, 40.0);
                std::printf("  t=%.0f ray=(%.2f,%.2f,%.2f) mesh height below=%s%.2f analytic=%.2f\n", t, px, py, pz, below ? "" : "NONE ", below ? *below : 0.0, Height(px, pz));
            }
        }
        return 0;
    }

    // Level selection: boundaries, the last level without limit, and hysteresis.
    {
        LodPolicy policy; policy.baseDistance = 100.0; policy.levels = 4; policy.hysteresis = 0.1;
        expect(SelectLodLevel(policy, 0.0) == 0 && SelectLodLevel(policy, 99.0) == 0, "near chunks use level 0");
        expect(SelectLodLevel(policy, 101.0) == 1 && SelectLodLevel(policy, 250.0) == 2 && SelectLodLevel(policy, 401.0) == 3, "each doubling of distance is one level");
        expect(SelectLodLevel(policy, 1.0e12) == 3, "the last level has no limit");
        expect(SelectLodLevel(policy, 105.0, 0) == 0, "a chunk at level 0 stays until the boundary is passed by the hysteresis");
        expect(SelectLodLevel(policy, 115.0, 0) == 1, "and goes coarser beyond it");
        expect(SelectLodLevel(policy, 95.0, 1) == 1, "a chunk at level 1 stays a little inside the boundary");
        expect(SelectLodLevel(policy, 80.0, 1) == 0, "and goes finer well inside it");
        const LodNeighbours mixed{-1, 1, 1, 2, 2, -1};
        expect(LodSkirtFaces(1, mixed) == 0b011000, "skirts only where a loaded neighbour differs");
        expect(LodSkirtFaces(1, {-1, -1, -1, -1, -1, -1}) == 0, "an isolated chunk needs none");
        expect(LodSkirtDepth(1.0, 1, mixed) == 1.5 * 4.0, "skirt depth follows the coarsest differing neighbour");
        std::printf("lod: level selection, skirt faces and depth verified\n");
    }

    // Chunks of two levels side by side: look down through the seam.
    {
        std::vector<Triangle> plain, skirted;
        const auto fine = MeshChunk({32, 32, 32}, {0, 0, 0}, 1.0f);
        const auto coarse = MeshChunk({16, 16, 16}, {32, 0, 0}, 2.0f);
        Append(fine, plain); Append(coarse, plain);
        const auto fineS = MeshChunk({32, 32, 32}, {0, 0, 0}, 1.0f, 0b000010, 3.0f);
        const auto coarseS = MeshChunk({16, 16, 16}, {32, 0, 0}, 2.0f, 0b000001, 3.0f);
        Append(fineS, skirted); Append(coarseS, skirted);
        int samples = 0;
        const int without = SeamLeaksFromAbove(plain, 32.0, samples);
        const int with = SeamLeaksFromAbove(skirted, 32.0, samples);
        {
            std::vector<Triangle> control;
            Append(MeshChunk({32, 32, 32}, {0, 0, 0}, 1.0f), control);
            Append(MeshChunk({32, 32, 32}, {32, 0, 0}, 1.0f), control);
            int controlRays = 0;
            const int controlLeaks = SeamLeaksFromAbove(control, 32.0, controlRays);
            std::printf("control, two chunks of the same level: %d of %d view rays leak\n", controlLeaks, controlRays);
            expect(controlLeaks == 0, "two chunks of the same level leave no view through the seam (the test itself is sound)");
            for (const auto& [x, n] : leakColumns) std::printf("  control leaks at x=%d: %d\n", x, n);
            SeamLeaksFromAbove(plain, 32.0, controlRays);
            for (const auto& [x, n] : leakColumns) std::printf("  plain leaks at x=%d: %d\n", x, n);
            SeamLeaksFromAbove(skirted, 32.0, controlRays);
            for (const auto& [x, n] : leakColumns) std::printf("  skirted leaks at x=%d: %d\n", x, n);
        }
        std::printf("seam, level 0 against level 1: %d of %d view rays leak without skirts, %d with\n", without, samples, with);
        expect(with == 0, "with skirts nothing leaks through the seam");
        expect(without >= with, "skirts never make a seam worse");
        expect(fineS.surfaceIndexCount == fine.surfaceIndexCount, "skirts leave the fine chunk's surface triangle count as it was");
        expect(fineS.indices.size() > fineS.surfaceIndexCount && fineS.VertexCount() > fineS.surfaceVertexCount, "skirt triangles and vertices follow the surface");
        expect(fine.indices.size() == fine.surfaceIndexCount, "a chunk with no skirts has none");

        // Level 0 against level 2 (a ratio of four).
        std::vector<Triangle> quarter;
        Append(MeshChunk({32, 32, 32}, {0, 0, 0}, 1.0f, 0b000010, 6.0f), quarter);
        Append(MeshChunk({8, 8, 8}, {32, 0, 0}, 4.0f, 0b000001, 6.0f), quarter);
        const int leaks = SeamLeaksFromAbove(quarter, 32.0, samples);
        std::printf("seam, level 0 against level 2: %d of %d view rays leak with skirts\n", leaks, samples);
        expect(leaks == 0, "a ratio of four also closes");
    }

    // The same seam through a closed ball whose surface meets the shared face at every angle.
    {
        std::vector<Triangle> control, plain, skirted, quarterPlain, quarterSkirted;
        Append(MeshChunk({32, 32, 32}, {0, 0, 0}, 1.0f, 0, 0.0f, Ball), control);
        Append(MeshChunk({32, 32, 32}, {32, 0, 0}, 1.0f, 0, 0.0f, Ball), control);
        Append(MeshChunk({32, 32, 32}, {0, 0, 0}, 1.0f, 0, 0.0f, Ball), plain);
        Append(MeshChunk({16, 16, 16}, {32, 0, 0}, 2.0f, 0, 0.0f, Ball), plain);
        Append(MeshChunk({32, 32, 32}, {0, 0, 0}, 1.0f, 0b000010, 3.0f, Ball), skirted);
        Append(MeshChunk({16, 16, 16}, {32, 0, 0}, 2.0f, 0b000001, 3.0f, Ball), skirted);
        Append(MeshChunk({32, 32, 32}, {0, 0, 0}, 1.0f, 0, 0.0f, Ball), quarterPlain);
        Append(MeshChunk({8, 8, 8}, {32, 0, 0}, 4.0f, 0, 0.0f, Ball), quarterPlain);
        Append(MeshChunk({32, 32, 32}, {0, 0, 0}, 1.0f, 0b000010, 6.0f, Ball), quarterSkirted);
        Append(MeshChunk({8, 8, 8}, {32, 0, 0}, 4.0f, 0b000001, 6.0f, Ball), quarterSkirted);
        // The coarse chunk on the low side instead: the gap, where there is one, opens the other way.
        std::vector<Triangle> reversePlain, reverseSkirted, reverseQuarterPlain, reverseQuarterSkirted;
        Append(MeshChunk({16, 16, 16}, {0, 0, 0}, 2.0f, 0, 0.0f, Ball), reversePlain);
        Append(MeshChunk({32, 32, 32}, {32, 0, 0}, 1.0f, 0, 0.0f, Ball), reversePlain);
        Append(MeshChunk({16, 16, 16}, {0, 0, 0}, 2.0f, 0b000010, 3.0f, Ball), reverseSkirted);
        Append(MeshChunk({32, 32, 32}, {32, 0, 0}, 1.0f, 0b000001, 3.0f, Ball), reverseSkirted);
        Append(MeshChunk({8, 8, 8}, {0, 0, 0}, 4.0f, 0, 0.0f, Ball), reverseQuarterPlain);
        Append(MeshChunk({32, 32, 32}, {32, 0, 0}, 1.0f, 0, 0.0f, Ball), reverseQuarterPlain);
        Append(MeshChunk({8, 8, 8}, {0, 0, 0}, 4.0f, 0b000010, 6.0f, Ball), reverseQuarterSkirted);
        Append(MeshChunk({32, 32, 32}, {32, 0, 0}, 1.0f, 0b000001, 6.0f, Ball), reverseQuarterSkirted);
        int rays = 0;
        const int controlLeaks = BallSeamLeaks(control, rays);
        const int plainLeaks = BallSeamLeaks(plain, rays);
        const int skirtedLeaks = BallSeamLeaks(skirted, rays);
        const int quarterPlainLeaks = BallSeamLeaks(quarterPlain, rays);
        const int quarterSkirtedLeaks = BallSeamLeaks(quarterSkirted, rays);
        std::printf("ball across the seam, %d view rays: same level %d leak; level 0 against 1: %d without skirts, %d with; level 0 against 2: %d without, %d with\n",
                    rays, controlLeaks, plainLeaks, skirtedLeaks, quarterPlainLeaks, quarterSkirtedLeaks);
        const int reversePlainLeaks = BallSeamLeaks(reversePlain, rays);
        const int reverseSkirtedLeaks = BallSeamLeaks(reverseSkirted, rays);
        const int reverseQuarterPlainLeaks = BallSeamLeaks(reverseQuarterPlain, rays);
        const int reverseQuarterSkirtedLeaks = BallSeamLeaks(reverseQuarterSkirted, rays);
        std::printf("coarse chunk on the low side: level 1 against 0: %d without, %d with; level 2 against 0: %d without, %d with\n",
                    reversePlainLeaks, reverseSkirtedLeaks, reverseQuarterPlainLeaks, reverseQuarterSkirtedLeaks);
        expect(controlLeaks == 0, "two chunks of the same level close a ball");
        expect(plainLeaks + quarterPlainLeaks + reversePlainLeaks + reverseQuarterPlainLeaks > 0, "without flanges a ball across a level seam shows holes (the test can see the defect)");
        expect(skirtedLeaks == 0 && quarterSkirtedLeaks == 0, "with flanges a ball across a seam, coarse chunk on the high side, is closed");
        expect(reverseSkirtedLeaks == 0 && reverseQuarterSkirtedLeaks == 0, "with flanges it is closed with the coarse chunk on the low side too");
    }

    // The planner: levels follow a viewer 4e9 m from the origin exactly as they do at the origin, and a change of one chunk's
    // level brings its neighbours' skirts up to date.
    {
        LodPolicy policy; policy.baseDistance = 64.0; policy.levels = 4; policy.hysteresis = 0.1;
        const double shift = 4.0e9;
        TerrainLodPlanner nearPlanner(policy, 1.0, 32, {0.0, 0.0, 0.0}), farPlanner(policy, 1.0, 32, {shift, 0.0, shift});
        std::map<TerrainLodPlanner::Coord, TerrainLodPlanner::Chunk> applied;
        std::size_t totalChanges = 0, totalResident = 0, mismatched = 0, staleSkirts = 0, steps = 0;
        int radius = 12;
        for (double travelled = 0.0; travelled <= 400.0; travelled += 7.3, ++steps) {
            const DVec3 viewerNear{20.0 + travelled, 10.0, 16.0 + travelled * 0.4};
            const DVec3 viewerFar{viewerNear.x + shift, viewerNear.y, viewerNear.z + shift};
            const auto cx = static_cast<std::int64_t>(std::floor(viewerNear.x / 32.0)), cz = static_cast<std::int64_t>(std::floor(viewerNear.z / 32.0));
            std::vector<TerrainLodPlanner::Coord> resident;
            for (std::int64_t z = cz - radius; z <= cz + radius; ++z) for (std::int64_t x = cx - radius; x <= cx + radius; ++x) resident.push_back({x, 0, z});
            std::vector<TerrainLodPlanner::Coord> removed;
            const auto changes = nearPlanner.Update(viewerNear, resident, &removed);
            const auto farChanges = farPlanner.Update(viewerFar, resident);
            expect(changes.size() == farChanges.size(), "the far planner changes the same chunks");
            for (std::size_t i = 0; i < std::min(changes.size(), farChanges.size()); ++i)
                if (changes[i].level != farChanges[i].level || changes[i].skirtFaces != farChanges[i].skirtFaces) ++mismatched;
            for (const auto& c : removed) applied.erase(c);
            for (const auto& c : changes) applied[c.coord] = c;
            totalChanges += changes.size();
            totalResident += resident.size();
            // Everything applied must now agree with what the planner would compute from scratch.
            for (const auto& [coord, chunk] : applied) {
                const auto neighbours = nearPlanner.NeighboursOfCurrent(coord);
                if (chunk.level != nearPlanner.LevelOf(coord) || chunk.skirtFaces != LodSkirtFaces(chunk.level, neighbours)) ++staleSkirts;
            }
        }
        std::printf("planner: %zu steps, %zu chunks re-meshed of %zu resident-chunk updates (%.1f%%), %zu mismatches at 4e9 m, %zu stale skirts\n",
                    steps, totalChanges, totalResident, 100.0 * static_cast<double>(totalChanges) / static_cast<double>(totalResident), mismatched, staleSkirts);
        expect(mismatched == 0, "levels and skirts at 4e9 m match those at the origin");
        expect(staleSkirts == 0, "after applying each update every chunk's skirts match its neighbours' levels");
        expect(totalChanges < totalResident / 4, "a moving viewer re-meshes a small fraction of the resident chunks");
        std::map<int, int> perLevel;
        for (const auto& [coord, chunk] : applied) ++perLevel[chunk.level];
        expect(perLevel.size() == 4, "all four levels are in use around a viewer");
    }

    // Representative cost: one chunk of the same span at each level, and a resident set with and without level of detail.
    {
        std::map<int, std::pair<double, std::size_t>> perLevel; // level -> (ms to sample and mesh, triangles)
        for (int level = 0; level < 4; ++level) {
            const int cells = 32 >> level;
            const float spacing = static_cast<float>(1 << level);
            std::size_t triangles = 0;
            const auto start = std::chrono::steady_clock::now();
            const int repeats = 6;
            for (int r = 0; r < repeats; ++r) triangles = MeshChunk({cells, cells, cells}, {32.0 * r, 0, 0}, spacing).surfaceIndexCount / 3;
            perLevel[level] = {Milliseconds(start) / repeats, triangles};
            std::printf("level %d: %2d cells, spacing %g, %6zu triangles, %.2f ms per chunk to sample and mesh (Debug)\n", level, cells, spacing, triangles, perLevel[level].first);
        }
        LodPolicy policy; policy.baseDistance = 64.0; policy.levels = 4;
        TerrainLodPlanner planner(policy, 1.0, 32);
        std::vector<TerrainLodPlanner::Coord> resident;
        for (std::int64_t z = -12; z <= 12; ++z) for (std::int64_t x = -12; x <= 12; ++x) resident.push_back({x, 0, z});
        double lodTriangles = 0, lodMs = 0;
        for (const auto& c : planner.Update({16.0, 10.0, 16.0}, resident)) { lodTriangles += static_cast<double>(perLevel[c.level].second); lodMs += perLevel[c.level].first; }
        const double flatTriangles = static_cast<double>(resident.size() * perLevel[0].second), flatMs = static_cast<double>(resident.size()) * perLevel[0].first;
        std::printf("625 resident chunks (25 x 25, 800 m across): %.0f triangles and %.0f ms to mesh with level of detail, %.0f and %.0f ms without (%.1fx and %.1fx)\n",
                    lodTriangles, lodMs, flatTriangles, flatMs, flatTriangles / lodTriangles, flatMs / lodMs);
        expect(lodTriangles < flatTriangles / 3.0, "level of detail cuts the triangle count of a resident set several times over");
    }

    if (failures == 0) std::printf("Terrain level of detail: selection, skirted seams, planner and 4e9 m consistency verified.\n");
    return failures == 0 ? 0 : 1;
}
