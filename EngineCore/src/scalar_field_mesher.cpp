#include "engine/scalar_field_mesher.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace ce::engine
{
namespace
{
struct Grid
{
    int sx, sy, sz;
    std::span<const float> values;
    [[nodiscard]] float At(int x, int y, int z) const { return values[(static_cast<std::size_t>(z) * sy + y) * sx + x]; }
    [[nodiscard]] std::size_t Index(int x, int y, int z) const { return (static_cast<std::size_t>(z) * sy + y) * sx + x; }
};

// Field gradient at a sample by central differences (the apron guarantees both neighbours exist for every sample a vertex uses).
std::array<float, 3> Gradient(const Grid& g, int x, int y, int z)
{
    return {g.At(x + 1, y, z) - g.At(x - 1, y, z), g.At(x, y + 1, z) - g.At(x, y - 1, z), g.At(x, y, z + 1) - g.At(x, y, z - 1)};
}

constexpr std::array<std::array<int, 3>, 8> cornerOffset{{{0, 0, 0}, {1, 0, 0}, {0, 1, 0}, {1, 1, 0}, {0, 0, 1}, {1, 0, 1}, {0, 1, 1}, {1, 1, 1}}};
constexpr std::array<std::array<int, 2>, 12> cubeEdge{{{0, 1}, {2, 3}, {4, 5}, {6, 7}, {0, 2}, {1, 3}, {4, 6}, {5, 7}, {0, 4}, {1, 5}, {2, 6}, {3, 7}}};
} // namespace

bool MeshScalarField(const FieldChunk& chunk, FieldMesh& mesh, std::string& error)
{
    mesh = {};
    mesh.origin = chunk.origin;
    for (const int c : chunk.cells)
        if (c < 1 || c > 128) { error = "A field chunk needs between 1 and 128 cells per axis."; return false; }
    if (!(chunk.spacing > 0.0f) || !std::isfinite(chunk.spacing)) { error = "Field spacing must be positive."; return false; }
    const Grid grid{FieldSamplesPerAxis(chunk.cells[0]), FieldSamplesPerAxis(chunk.cells[1]), FieldSamplesPerAxis(chunk.cells[2]), chunk.values};
    const std::size_t total = static_cast<std::size_t>(grid.sx) * grid.sy * grid.sz;
    if (chunk.values.size() != total) { error = "The field has the wrong number of samples for the chunk size."; return false; }
    const bool hasMaterials = !chunk.materials.empty();
    if (hasMaterials && chunk.materials.size() != total) { error = "The material samples do not match the field."; return false; }

    // Cell (cx,cy,cz) has its lower corner at sample (cx+2, cy+2, cz+2) - the grid origin sits two samples in. A chunk owns the
    // edges whose lower end is in [0,cells) on every axis, and each such edge needs the four cells around it, so cells -1.. are
    // computed along every axis.
    const int cellsX = chunk.cells[0] + 1, cellsY = chunk.cells[1] + 1, cellsZ = chunk.cells[2] + 1; // cells -1 .. cells-1
    const auto cellIndex = [&](int cx, int cy, int cz) { return (static_cast<std::size_t>(cz + 1) * cellsY + (cy + 1)) * cellsX + (cx + 1); };
    std::vector<std::int32_t> vertexOfCell(static_cast<std::size_t>(cellsX) * cellsY * cellsZ, -1);
    std::vector<std::array<std::int16_t, 3>> cellOfVertex; // the cell each vertex came from, for skirts

    const auto inside = [&](float v) { return v < chunk.isoValue; };
    mesh.positions.reserve(4096);
    for (int cz = -1; cz < chunk.cells[2]; ++cz)
        for (int cy = -1; cy < chunk.cells[1]; ++cy)
            for (int cx = -1; cx < chunk.cells[0]; ++cx) {
                const int bx = cx + fieldApron, by = cy + fieldApron, bz = cz + fieldApron;
                std::array<float, 8> corner;
                int mask = 0;
                for (int i = 0; i < 8; ++i) {
                    corner[i] = grid.At(bx + cornerOffset[i][0], by + cornerOffset[i][1], bz + cornerOffset[i][2]);
                    if (inside(corner[i])) mask |= 1 << i;
                }
                if (mask == 0 || mask == 0xFF) continue;

                // Vertex at the mean of the edge crossings.
                float sum[3] = {0, 0, 0};
                int crossings = 0;
                for (const auto& edge : cubeEdge) {
                    const bool a = inside(corner[edge[0]]), b = inside(corner[edge[1]]);
                    if (a == b) continue;
                    const float va = corner[edge[0]], vb = corner[edge[1]];
                    const float t = (chunk.isoValue - va) / (vb - va);
                    for (int axis = 0; axis < 3; ++axis)
                        sum[axis] += static_cast<float>(cornerOffset[edge[0]][axis]) + t * static_cast<float>(cornerOffset[edge[1]][axis] - cornerOffset[edge[0]][axis]);
                    ++crossings;
                }
                const float inv = 1.0f / static_cast<float>(crossings);
                const float local[3] = {sum[0] * inv, sum[1] * inv, sum[2] * inv}; // within the cell, 0..1

                // Normal: trilinear blend of the corner gradients, normalised.
                std::array<float, 3> normal{0, 0, 0};
                for (int i = 0; i < 8; ++i) {
                    const float wx = cornerOffset[i][0] ? local[0] : 1.0f - local[0];
                    const float wy = cornerOffset[i][1] ? local[1] : 1.0f - local[1];
                    const float wz = cornerOffset[i][2] ? local[2] : 1.0f - local[2];
                    const auto gradient = Gradient(grid, bx + cornerOffset[i][0], by + cornerOffset[i][1], bz + cornerOffset[i][2]);
                    for (int axis = 0; axis < 3; ++axis) normal[axis] += wx * wy * wz * gradient[axis];
                }
                const float length = std::sqrt(normal[0] * normal[0] + normal[1] * normal[1] + normal[2] * normal[2]);
                if (length > 1e-12f) for (auto& n : normal) n /= length; else normal = {0, 1, 0};

                vertexOfCell[cellIndex(cx, cy, cz)] = static_cast<std::int32_t>(mesh.VertexCount());
                cellOfVertex.push_back({static_cast<std::int16_t>(cx), static_cast<std::int16_t>(cy), static_cast<std::int16_t>(cz)});
                mesh.positions.push_back((static_cast<float>(cx) + local[0]) * chunk.spacing);
                mesh.positions.push_back((static_cast<float>(cy) + local[1]) * chunk.spacing);
                mesh.positions.push_back((static_cast<float>(cz) + local[2]) * chunk.spacing);
                mesh.normals.insert(mesh.normals.end(), normal.begin(), normal.end());

                if (hasMaterials) {
                    // Blend the materials of the solid corners, weighted by how far inside each one is.
                    FieldMaterialBlend blend;
                    std::array<std::uint16_t, 8> ids{};
                    std::array<float, 8> weights{};
                    int used = 0;
                    for (int i = 0; i < 8; ++i) {
                        if (!inside(corner[i])) continue;
                        const auto id = chunk.materials[grid.Index(bx + cornerOffset[i][0], by + cornerOffset[i][1], bz + cornerOffset[i][2])];
                        const float depth = std::max(chunk.isoValue - corner[i], 1e-6f);
                        int slot = -1;
                        for (int j = 0; j < used; ++j) if (ids[j] == id) { slot = j; break; }
                        if (slot < 0) { slot = used++; ids[slot] = id; }
                        weights[slot] += depth;
                    }
                    // Keep the four heaviest, ordered by weight then id so the result is deterministic.
                    std::array<int, 8> order{};
                    for (int j = 0; j < used; ++j) order[j] = j;
                    std::sort(order.begin(), order.begin() + used, [&](int a, int b) {
                        return weights[a] != weights[b] ? weights[a] > weights[b] : ids[a] < ids[b];
                    });
                    float total = 0.0f;
                    const int kept = std::min(used, 4);
                    for (int j = 0; j < kept; ++j) total += weights[order[j]];
                    for (int j = 0; j < kept; ++j) {
                        blend.ids[j] = ids[order[j]];
                        blend.weights[j] = total > 0.0f ? weights[order[j]] / total : 0.0f;
                    }
                    mesh.materials.push_back(blend);
                }
            }

    // One quad per crossing edge the chunk owns, joining the four cells that share the edge.
    const auto vertex = [&](int cx, int cy, int cz) { return vertexOfCell[cellIndex(cx, cy, cz)]; };
    // A field that touches the iso value exactly at lattice samples (an integer grid, a clamped distance) puts neighbouring
    // cell vertices on the same point. The triangle between them has no area: it draws nothing and a collision cook rejects it,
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
    for (int z = 0; z < chunk.cells[2]; ++z)
        for (int y = 0; y < chunk.cells[1]; ++y)
            for (int x = 0; x < chunk.cells[0]; ++x) {
                const int gx = x + fieldApron, gy = y + fieldApron, gz = z + fieldApron;
                const bool here = inside(grid.At(gx, gy, gz));
                // Edge along +x: shared by cells (x, y-1..y, z-1..z).
                if (here != inside(grid.At(gx + 1, gy, gz)))
                    emit(vertex(x, y - 1, z - 1), vertex(x, y, z - 1), vertex(x, y, z), vertex(x, y - 1, z), !here);
                // Edge along +y: shared by cells (x-1..x, y, z-1..z).
                if (here != inside(grid.At(gx, gy + 1, gz)))
                    emit(vertex(x - 1, y, z - 1), vertex(x - 1, y, z), vertex(x, y, z), vertex(x, y, z - 1), !here);
                // Edge along +z: shared by cells (x-1..x, y-1..y, z).
                if (here != inside(grid.At(gx, gy, gz + 1)))
                    emit(vertex(x - 1, y - 1, z), vertex(x, y - 1, z), vertex(x, y, z), vertex(x - 1, y, z), !here);
            }
    mesh.surfaceIndexCount = mesh.indices.size();
    mesh.surfaceVertexCount = mesh.VertexCount();
    if ((chunk.skirtFaces & 0x3F) != 0 && chunk.skirtDepth > 0.0f && !mesh.indices.empty()) {
        // The open edges of the surface (used by one triangle only) are where the chunk's faces cut it. Those whose ends both sit in
        // the outermost cell layer of a face that borders another level of detail get a flange: the surface carried on past the
        // edge, in its own tangent plane, toward the neighbour.
        const auto facesOf = [&](std::uint32_t vertexIndex) {
            const auto& cell = cellOfVertex[vertexIndex];
            unsigned faces = 0;
            for (int axis = 0; axis < 3; ++axis) {
                if (cell[axis] == -1) faces |= 1u << (axis * 2);
                if (cell[axis] == chunk.cells[axis] - 1) faces |= 2u << (axis * 2);
            }
            return faces;
        };
        struct Edge { std::uint64_t key; std::uint32_t from, to; };
        std::vector<Edge> edges;
        edges.reserve(mesh.surfaceIndexCount);
        for (std::size_t i = 0; i < mesh.surfaceIndexCount; i += 3)
            for (int e = 0; e < 3; ++e) {
                const std::uint32_t a = mesh.indices[i + e], b = mesh.indices[i + (e + 1) % 3];
                edges.push_back({(static_cast<std::uint64_t>(std::min(a, b)) << 32) | std::max(a, b), a, b});
            }
        std::sort(edges.begin(), edges.end(), [](const Edge& x, const Edge& y) { return x.key < y.key; });
        std::vector<std::int32_t> flangeOf(mesh.surfaceVertexCount, -1);
        const auto flangeVertex = [&](std::uint32_t source) {
            if (flangeOf[source] >= 0) return static_cast<std::uint32_t>(flangeOf[source]);
            const auto created = static_cast<std::uint32_t>(mesh.VertexCount());
            flangeOf[source] = static_cast<std::int32_t>(created);
            // Copied: the vectors below grow, and a pointer into `normals` would dangle when one reallocates.
            const float n[3] = {mesh.normals[static_cast<std::size_t>(source) * 3], mesh.normals[static_cast<std::size_t>(source) * 3 + 1], mesh.normals[static_cast<std::size_t>(source) * 3 + 2]};
            // Toward the neighbour along the surface: the outward direction of the faces this vertex touches, with its component
            // along the surface normal removed. Where the surface lies flat against the face there is no such direction and the
            // flange collapses to nothing.
            float outward[3] = {0.0f, 0.0f, 0.0f};
            const unsigned faces = facesOf(source) & chunk.skirtFaces;
            for (int axis = 0; axis < 3; ++axis) {
                if (faces & (1u << (axis * 2))) outward[axis] -= 1.0f;
                if (faces & (2u << (axis * 2))) outward[axis] += 1.0f;
            }
            const float along = outward[0] * n[0] + outward[1] * n[1] + outward[2] * n[2];
            float direction[3] = {outward[0] - along * n[0], outward[1] - along * n[1], outward[2] - along * n[2]};
            const float length = std::sqrt(direction[0] * direction[0] + direction[1] * direction[1] + direction[2] * direction[2]);
            const float scale = length > 1.0e-3f ? chunk.skirtDepth / length : 0.0f;
            // The flange is carried a hair below the surface it continues, so where the neighbouring chunk's own surface overlaps it
            // (the point of a flange) the neighbour wins the depth test instead of the two fighting in stripes.
            const float sink = 0.02f * chunk.skirtDepth;
            for (int axis = 0; axis < 3; ++axis)
                mesh.positions.push_back(mesh.positions[static_cast<std::size_t>(source) * 3 + axis] + direction[axis] * scale - n[axis] * sink);
            for (int axis = 0; axis < 3; ++axis) mesh.normals.push_back(n[axis]);
            if (hasMaterials) mesh.materials.push_back(mesh.materials[source]);
            return created;
        };
        for (std::size_t i = 0; i < edges.size();) {
            std::size_t j = i;
            while (j < edges.size() && edges[j].key == edges[i].key) ++j;
            if (j - i == 1) {
                const std::uint32_t a = edges[i].from, b = edges[i].to;
                if ((facesOf(a) & facesOf(b) & chunk.skirtFaces) != 0) {
                    const std::uint32_t a2 = flangeVertex(a), b2 = flangeVertex(b);
                    // Across the open edge the neighbouring triangle would run b -> a, so the flange does too.
                    const std::uint32_t triangles[2][3] = {{b, a, a2}, {b, a2, b2}};
                    for (const auto& triangle : triangles)
                        if (triangle[0] != triangle[1] && triangle[0] != triangle[2] && triangle[1] != triangle[2]
                            && area_is_usable(triangle[0], triangle[1], triangle[2]))
                            mesh.indices.insert(mesh.indices.end(), {triangle[0], triangle[1], triangle[2]});
                }
            }
            i = j;
        }
    }
    return true;
}
} // namespace ce::engine
