#include "engine/scalar_field_mesher.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <unordered_map>

namespace ce::engine
{
namespace
{
constexpr std::array<std::array<int, 3>, 8> cornerOffset{{{0, 0, 0}, {1, 0, 0}, {0, 1, 0}, {1, 1, 0}, {0, 0, 1}, {1, 0, 1}, {0, 1, 1}, {1, 1, 1}}};
constexpr std::array<std::array<int, 2>, 12> cubeEdge{{{0, 1}, {2, 3}, {4, 5}, {6, 7}, {0, 2}, {1, 3}, {4, 6}, {5, 7}, {0, 4}, {1, 5}, {2, 6}, {3, 7}}};

// The two axes other than `axis`, in x, y, z order.
constexpr std::array<int, 2> OtherAxes(int axis) { return {axis == 0 ? 1 : 0, axis == 2 ? 1 : 2}; }

// The chunk's samples, addressed by lattice position: (0,0,0) is the chunk origin and the apron runs from -2 to cells + 1.
struct Lattice
{
    std::array<int, 3> size;
    std::vector<float> values;
    std::vector<std::uint16_t> materials; // empty when the chunk has none
    std::vector<float> skyVisibility;     // empty when the chunk has none
    [[nodiscard]] std::size_t Index(int x, int y, int z) const
    {
        return (static_cast<std::size_t>(z + fieldApron) * size[1] + (y + fieldApron)) * size[0] + (x + fieldApron);
    }
    [[nodiscard]] std::size_t Index(const std::array<int, 3>& p) const { return Index(p[0], p[1], p[2]); }
    [[nodiscard]] float At(int x, int y, int z) const { return values[Index(x, y, z)]; }
    [[nodiscard]] float At(const std::array<int, 3>& p) const { return values[Index(p)]; }
    [[nodiscard]] float SkyAt(const std::array<int, 3>& p) const { return skyVisibility.empty() ? 1.0f : skyVisibility[Index(p)]; }
    // Field gradient by central differences (the apron gives every position from 0 to cells both neighbours).
    [[nodiscard]] std::array<float, 3> Gradient(const std::array<int, 3>& p) const
    {
        return {At(p[0] + 1, p[1], p[2]) - At(p[0] - 1, p[1], p[2]), At(p[0], p[1] + 1, p[2]) - At(p[0], p[1] - 1, p[2]),
                At(p[0], p[1], p[2] + 1) - At(p[0], p[1], p[2] - 1)};
    }
};

// Blend of the materials of the solid samples among `count`, each weighted by how far inside it is; the four heaviest are kept,
// ordered by weight then id so the result is deterministic.
FieldMaterialBlend BlendMaterials(const Lattice& lattice, const std::array<int, 3>* positions, int count, float iso)
{
    FieldMaterialBlend blend;
    std::array<std::uint16_t, 8> ids{};
    std::array<float, 8> weights{};
    int used = 0;
    for (int i = 0; i < count; ++i) {
        const float value = lattice.At(positions[i]);
        if (!(value < iso)) continue;
        const auto id = lattice.materials[lattice.Index(positions[i])];
        int slot = -1;
        for (int j = 0; j < used; ++j) if (ids[j] == id) { slot = j; break; }
        if (slot < 0) { slot = used++; ids[slot] = id; }
        weights[slot] += std::max(iso - value, 1e-6f);
    }
    std::array<int, 8> order{};
    for (int j = 0; j < used; ++j) order[j] = j;
    std::sort(order.begin(), order.begin() + used, [&](int a, int b) { return weights[a] != weights[b] ? weights[a] > weights[b] : ids[a] < ids[b]; });
    float total = 0.0f;
    const int kept = std::min(used, 4);
    for (int j = 0; j < kept; ++j) total += weights[order[j]];
    for (int j = 0; j < kept; ++j) {
        blend.ids[j] = ids[order[j]];
        blend.weights[j] = total > 0.0f ? weights[order[j]] / total : 0.0f;
    }
    return blend;
}

// A sample between two coarse samples takes their linear interpolation, and the material of the more solid one.
void Interpolate(Lattice& lattice, const std::array<int, 3>& target, const std::array<int, 3>& from, const std::array<int, 3>& to, float t)
{
    const float a = lattice.At(from), b = lattice.At(to);
    lattice.values[lattice.Index(target)] = a + (b - a) * t;
    if (!lattice.materials.empty())
        lattice.materials[lattice.Index(target)] = lattice.materials[lattice.Index(a <= b ? from : to)];
    if (!lattice.skyVisibility.empty())
        lattice.skyVisibility[lattice.Index(target)] = lattice.SkyAt(from) + (lattice.SkyAt(to) - lattice.SkyAt(from)) * t;
}
} // namespace

bool MeshScalarField(const FieldChunk& chunk, FieldMesh& mesh, std::string& error)
{
    mesh = {};
    mesh.origin = chunk.origin;
    const auto& n = chunk.cells;
    for (const int c : n)
        if (c < 1 || c > 128) { error = "A field chunk needs between 1 and 128 cells per axis."; return false; }
    if (!(chunk.spacing > 0.0f) || !std::isfinite(chunk.spacing)) { error = "Field spacing must be positive."; return false; }
    Lattice lattice{{FieldSamplesPerAxis(n[0]), FieldSamplesPerAxis(n[1]), FieldSamplesPerAxis(n[2])}, {}, {}, {}};
    const std::size_t total = static_cast<std::size_t>(lattice.size[0]) * lattice.size[1] * lattice.size[2];
    if (chunk.values.size() != total) { error = "The field has the wrong number of samples for the chunk size."; return false; }
    const bool hasMaterials = !chunk.materials.empty();
    if (hasMaterials && chunk.materials.size() != total) { error = "The material samples do not match the field."; return false; }
    const bool hasSky = !chunk.skyVisibility.empty();
    if (hasSky && chunk.skyVisibility.size() != total) { error = "The sky visibility samples do not match the field."; return false; }
    lattice.values.assign(chunk.values.begin(), chunk.values.end());
    if (hasMaterials) lattice.materials.assign(chunk.materials.begin(), chunk.materials.end());
    if (hasSky) lattice.skyVisibility.assign(chunk.skyVisibility.begin(), chunk.skyVisibility.end());
    const float iso = chunk.isoValue;
    const auto inside = [&](float v) { return v < iso; };

    // Seam spacing, as a stride in this chunk's samples. A chunk edge is never finer than either face it bounds.
    std::array<int, 6> faceStride{};
    std::array<int, 12> lineStride{};
    for (int f = 0; f < 6; ++f) {
        const int c = chunk.faceCoarsening[f];
        faceStride[f] = c < 8 ? 1 << c : 0;
        for (const int axis : OtherAxes(f / 2))
            if (faceStride[f] == 0 || n[axis] % faceStride[f] != 0) { error = "A face is coarser than the chunk's cells allow."; return false; }
    }
    for (int l = 0; l < 12; ++l) {
        const int axis = l / 4;
        const auto other = OtherAxes(axis);
        const int c = chunk.lineCoarsening[l];
        lineStride[l] = std::max({c < 8 ? 1 << c : 0, faceStride[other[0] * 2 + (l & 1)], faceStride[other[1] * 2 + ((l >> 1) & 1)]});
        if (c >= 8 || n[axis] % lineStride[l] != 0) { error = "A chunk edge is coarser than the chunk's cells allow."; return false; }
    }

    // Constrain the samples in each coarser seam to the coarse samples: chunk edges first (linear between coarse samples), then
    // the inside of each face (linear along coarse lines, bilinear inside coarse squares). Both chunks of a seam then see the same
    // field in it.
    for (int l = 0; l < 12; ++l) {
        const int stride = lineStride[l];
        if (stride == 1) continue;
        const int axis = l / 4;
        const auto other = OtherAxes(axis);
        std::array<int, 3> p{};
        p[other[0]] = (l & 1) ? n[other[0]] : 0;
        p[other[1]] = (l & 2) ? n[other[1]] : 0;
        for (int j = 0; j <= n[axis]; ++j) {
            if (j % stride == 0) continue;
            auto from = p, to = p, target = p;
            from[axis] = j - j % stride;
            to[axis] = from[axis] + stride;
            target[axis] = j;
            Interpolate(lattice, target, from, to, static_cast<float>(j % stride) / static_cast<float>(stride));
        }
    }
    for (int f = 0; f < 6; ++f) {
        const int stride = faceStride[f];
        if (stride == 1) continue;
        const int axis = f / 2;
        const auto [u, v] = OtherAxes(axis);
        std::array<int, 3> p{};
        p[axis] = (f & 1) ? n[axis] : 0;
        for (int jv = 1; jv < n[v]; ++jv)
            for (int ju = 1; ju < n[u]; ++ju) {
                const int ru = ju % stride, rv = jv % stride;
                if (ru == 0 && rv == 0) continue;
                const float tu = static_cast<float>(ru) / static_cast<float>(stride), tv = static_cast<float>(rv) / static_cast<float>(stride);
                auto at = [&](int cu, int cv) { auto q = p; q[u] = cu; q[v] = cv; return q; };
                const int u0 = ju - ru, v0 = jv - rv;
                if (rv == 0) { Interpolate(lattice, at(ju, jv), at(u0, jv), at(u0 + stride, jv), tu); continue; }
                if (ru == 0) { Interpolate(lattice, at(ju, jv), at(ju, v0), at(ju, v0 + stride), tv); continue; }
                const float c00 = lattice.At(at(u0, v0)), c10 = lattice.At(at(u0 + stride, v0));
                const float c01 = lattice.At(at(u0, v0 + stride)), c11 = lattice.At(at(u0 + stride, v0 + stride));
                const float low = c00 + (c10 - c00) * tu, high = c01 + (c11 - c01) * tu;
                const auto target = at(ju, jv);
                lattice.values[lattice.Index(target)] = low + (high - low) * tv;
                if (hasMaterials) {
                    const std::array<std::array<int, 3>, 4> corners{at(u0, v0), at(u0 + stride, v0), at(u0, v0 + stride), at(u0 + stride, v0 + stride)};
                    int best = 0;
                    for (int i = 1; i < 4; ++i) if (lattice.At(corners[i]) < lattice.At(corners[best])) best = i;
                    lattice.materials[lattice.Index(target)] = lattice.materials[lattice.Index(corners[best])];
                }
            }
    }

    const auto addVertex = [&](const float* position, std::array<float, 3> normal, const FieldMaterialBlend* blend, float sky) {
        const float length = std::sqrt(normal[0] * normal[0] + normal[1] * normal[1] + normal[2] * normal[2]);
        if (length > 1e-12f) for (auto& c : normal) c /= length; else normal = {0, 1, 0};
        const auto index = static_cast<std::int32_t>(mesh.VertexCount());
        for (int axis = 0; axis < 3; ++axis) mesh.positions.push_back(position[axis] * chunk.spacing);
        mesh.normals.insert(mesh.normals.end(), normal.begin(), normal.end());
        if (blend) mesh.materials.push_back(*blend);
        if (hasSky) mesh.skyVisibility.push_back(std::clamp(sky, 0.0f, 1.0f));
        return index;
    };

    // One vertex per cell the surface crosses (cells 0 .. cells-1), at the mean of its edge crossings.
    const auto cellIndex = [&](int cx, int cy, int cz) { return (static_cast<std::size_t>(cz) * n[1] + cy) * n[0] + cx; };
    std::vector<std::int32_t> vertexOfCell(static_cast<std::size_t>(n[0]) * n[1] * n[2], -1);
    mesh.positions.reserve(4096);
    for (int cz = 0; cz < n[2]; ++cz)
        for (int cy = 0; cy < n[1]; ++cy)
            for (int cx = 0; cx < n[0]; ++cx) {
                std::array<std::array<int, 3>, 8> position;
                std::array<float, 8> corner;
                int mask = 0;
                for (int i = 0; i < 8; ++i) {
                    position[i] = {cx + cornerOffset[i][0], cy + cornerOffset[i][1], cz + cornerOffset[i][2]};
                    corner[i] = lattice.At(position[i]);
                    if (inside(corner[i])) mask |= 1 << i;
                }
                if (mask == 0 || mask == 0xFF) continue;
                float sum[3] = {0, 0, 0};
                int crossings = 0;
                for (const auto& edge : cubeEdge) {
                    if (inside(corner[edge[0]]) == inside(corner[edge[1]])) continue;
                    const float t = (iso - corner[edge[0]]) / (corner[edge[1]] - corner[edge[0]]);
                    for (int axis = 0; axis < 3; ++axis)
                        sum[axis] += static_cast<float>(cornerOffset[edge[0]][axis]) + t * static_cast<float>(cornerOffset[edge[1]][axis] - cornerOffset[edge[0]][axis]);
                    ++crossings;
                }
                const float local[3] = {sum[0] / crossings, sum[1] / crossings, sum[2] / crossings};
                std::array<float, 3> normal{0, 0, 0};
                float sky = 0.0f;
                for (int i = 0; i < 8; ++i) {
                    const float w = (cornerOffset[i][0] ? local[0] : 1.0f - local[0]) * (cornerOffset[i][1] ? local[1] : 1.0f - local[1])
                                  * (cornerOffset[i][2] ? local[2] : 1.0f - local[2]);
                    const auto gradient = lattice.Gradient(position[i]);
                    for (int axis = 0; axis < 3; ++axis) normal[axis] += w * gradient[axis];
                    if (hasSky) sky += w * lattice.SkyAt(position[i]);
                }
                const float at[3] = {cx + local[0], cy + local[1], cz + local[2]};
                FieldMaterialBlend blend;
                if (hasMaterials) blend = BlendMaterials(lattice, position.data(), 8, iso);
                vertexOfCell[cellIndex(cx, cy, cz)] = addVertex(at, normal, hasMaterials ? &blend : nullptr, hasSky ? sky : 1.0f);
            }

    // Seam vertices, in a face plane (one per face square) or on a chunk edge (one per edge segment), from that seam's samples only.
    std::unordered_map<std::uint32_t, std::int32_t> seamVertices;
    const auto faceVertex = [&](int f, int su, int sv) {
        const std::uint32_t key = (static_cast<std::uint32_t>(f) << 16) | (static_cast<std::uint32_t>(su) << 8) | static_cast<std::uint32_t>(sv);
        if (const auto found = seamVertices.find(key); found != seamVertices.end()) return found->second;
        const int axis = f / 2, stride = faceStride[f];
        const auto [u, v] = OtherAxes(axis);
        std::array<std::array<int, 3>, 4> position;
        std::array<float, 4> corner;
        for (int i = 0; i < 4; ++i) {
            position[i][axis] = (f & 1) ? n[axis] : 0;
            position[i][u] = (su + (i & 1)) * stride;
            position[i][v] = (sv + (i >> 1)) * stride;
            corner[i] = lattice.At(position[i]);
        }
        // Crossings on the square's four edges, in square units (0..1 along u and v).
        static constexpr int squareEdge[4][2] = {{0, 1}, {2, 3}, {0, 2}, {1, 3}};
        float lu = 0.0f, lv = 0.0f;
        int crossings = 0;
        for (const auto& edge : squareEdge) {
            if (inside(corner[edge[0]]) == inside(corner[edge[1]])) continue;
            const float t = (iso - corner[edge[0]]) / (corner[edge[1]] - corner[edge[0]]);
            const float u0 = static_cast<float>(edge[0] & 1), v0 = static_cast<float>(edge[0] >> 1);
            lu += u0 + t * (static_cast<float>(edge[1] & 1) - u0);
            lv += v0 + t * (static_cast<float>(edge[1] >> 1) - v0);
            ++crossings;
        }
        if (crossings > 0) { lu /= crossings; lv /= crossings; } else { lu = 0.5f; lv = 0.5f; }
        float at[3];
        at[axis] = static_cast<float>(position[0][axis]);
        at[u] = (su + lu) * stride;
        at[v] = (sv + lv) * stride;
        std::array<float, 3> normal{0, 0, 0};
        float sky = 0.0f;
        for (int i = 0; i < 4; ++i) {
            const float w = ((i & 1) ? lu : 1.0f - lu) * ((i >> 1) ? lv : 1.0f - lv);
            const auto gradient = lattice.Gradient(position[i]);
            for (int c = 0; c < 3; ++c) normal[c] += w * gradient[c];
            if (hasSky) sky += w * lattice.SkyAt(position[i]);
        }
        FieldMaterialBlend blend;
        if (hasMaterials) blend = BlendMaterials(lattice, position.data(), 4, iso);
        const auto created = addVertex(at, normal, hasMaterials ? &blend : nullptr, hasSky ? sky : 1.0f);
        seamVertices.emplace(key, created);
        return created;
    };
    const auto lineVertex = [&](int l, int segment) {
        const std::uint32_t key = (static_cast<std::uint32_t>(6 + l) << 16) | static_cast<std::uint32_t>(segment);
        if (const auto found = seamVertices.find(key); found != seamVertices.end()) return found->second;
        const int axis = l / 4, stride = lineStride[l];
        const auto other = OtherAxes(axis);
        std::array<std::array<int, 3>, 2> position;
        for (int i = 0; i < 2; ++i) {
            position[i][other[0]] = (l & 1) ? n[other[0]] : 0;
            position[i][other[1]] = (l & 2) ? n[other[1]] : 0;
            position[i][axis] = (segment + i) * stride;
        }
        const float a = lattice.At(position[0]), b = lattice.At(position[1]);
        const float t = inside(a) != inside(b) ? (iso - a) / (b - a) : 0.5f;
        float at[3];
        for (int c = 0; c < 3; ++c) at[c] = static_cast<float>(position[0][c]);
        at[axis] = (segment + t) * stride;
        const auto ga = lattice.Gradient(position[0]), gb = lattice.Gradient(position[1]);
        const std::array<float, 3> normal{ga[0] + t * (gb[0] - ga[0]), ga[1] + t * (gb[1] - ga[1]), ga[2] + t * (gb[2] - ga[2])};
        const float sky = hasSky ? (lattice.SkyAt(position[0]) + t * (lattice.SkyAt(position[1]) - lattice.SkyAt(position[0]))) : 1.0f;
        FieldMaterialBlend blend;
        if (hasMaterials) blend = BlendMaterials(lattice, position.data(), 2, iso);
        const auto created = addVertex(at, normal, hasMaterials ? &blend : nullptr, sky);
        seamVertices.emplace(key, created);
        return created;
    };
    // The vertex standing for cell `c` around an edge: the cell's own inside the chunk; past one face, that face's vertex for the
    // square holding the cell's footprint; past two (a chunk edge), the edge's vertex for the segment holding it.
    const auto vertex = [&](int cx, int cy, int cz) -> std::int32_t {
        const std::array<int, 3> c{cx, cy, cz};
        int outside = 0, first = -1, second = -1;
        for (int axis = 0; axis < 3; ++axis)
            if (c[axis] < 0 || c[axis] >= n[axis]) { ++outside; (first < 0 ? first : second) = axis; }
        if (outside == 0) return vertexOfCell[cellIndex(cx, cy, cz)];
        if (outside == 1) {
            const int f = first * 2 + (c[first] >= n[first] ? 1 : 0), stride = faceStride[f];
            const auto [u, v] = OtherAxes(first);
            return faceVertex(f, c[u] / stride, c[v] / stride);
        }
        const int axis = 3 - first - second;
        const int l = axis * 4 + (c[first] >= n[first] ? 1 : 0) + (c[second] >= n[second] ? 2 : 0);
        return lineVertex(l, c[axis] / lineStride[l]);
    };

    // A field that touches the iso value exactly at lattice samples (an integer grid, a clamped distance) puts neighbouring
    // vertices on the same point. The triangle between them has no area: it draws nothing and a collision cook rejects it,
    // so it is dropped here instead of failing the whole chunk. The threshold stays above the one geometry validation applies.
    const auto area_is_usable = [&](std::uint32_t a, std::uint32_t b, std::uint32_t c) {
        const float* p = &mesh.positions[static_cast<std::size_t>(a) * 3];
        const float* q = &mesh.positions[static_cast<std::size_t>(b) * 3];
        const float* r = &mesh.positions[static_cast<std::size_t>(c) * 3];
        const double ux = q[0] - p[0], uy = q[1] - p[1], uz = q[2] - p[2];
        const double vx = r[0] - p[0], vy = r[1] - p[1], vz = r[2] - p[2];
        const double x = uy * vz - uz * vy, y = uz * vx - ux * vz, z = ux * vy - uy * vx;
        return x * x + y * y + z * z >= 1.0e-14;
    };
    const auto emit = [&](std::int32_t a, std::int32_t b, std::int32_t c, std::int32_t d, bool flip) {
        if (a < 0 || b < 0 || c < 0 || d < 0) return;
        const std::uint32_t quad[4] = {static_cast<std::uint32_t>(a), static_cast<std::uint32_t>(b), static_cast<std::uint32_t>(c), static_cast<std::uint32_t>(d)};
        const std::uint32_t triangles[2][3] = {
            {quad[0], flip ? quad[2] : quad[1], flip ? quad[1] : quad[2]},
            {quad[0], flip ? quad[3] : quad[2], flip ? quad[2] : quad[3]}};
        for (const auto& triangle : triangles)
            if (triangle[0] != triangle[1] && triangle[0] != triangle[2] && triangle[1] != triangle[2]
                && area_is_usable(triangle[0], triangle[1], triangle[2]))
                mesh.indices.insert(mesh.indices.end(), {triangle[0], triangle[1], triangle[2]});
    };
    // One quad per crossing edge in the chunk's closed box (edges in a face plane too: the chunk beyond it emits the other half),
    // joining the four cells, or seam vertices, around the edge.
    for (int z = 0; z <= n[2]; ++z)
        for (int y = 0; y <= n[1]; ++y)
            for (int x = 0; x <= n[0]; ++x) {
                const bool here = inside(lattice.At(x, y, z));
                if (x < n[0] && here != inside(lattice.At(x + 1, y, z)))
                    emit(vertex(x, y - 1, z - 1), vertex(x, y, z - 1), vertex(x, y, z), vertex(x, y - 1, z), !here);
                if (y < n[1] && here != inside(lattice.At(x, y + 1, z)))
                    emit(vertex(x - 1, y, z - 1), vertex(x - 1, y, z), vertex(x, y, z), vertex(x, y, z - 1), !here);
                if (z < n[2] && here != inside(lattice.At(x, y, z + 1)))
                    emit(vertex(x - 1, y - 1, z), vertex(x, y - 1, z), vertex(x, y, z), vertex(x - 1, y, z), !here);
            }
    return true;
}
} // namespace ce::engine
