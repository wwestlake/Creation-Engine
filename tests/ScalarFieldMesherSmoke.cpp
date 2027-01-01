#include "engine/scalar_field_mesher.h"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <map>
#include <set>
#include <tuple>

namespace
{
int failures = 0;
void expect(bool ok, const char* what) { if (!ok) { std::cerr << "FAIL: " << what << '\n'; ++failures; } }

using Field = float (*)(double, double, double);

float Sphere(double x, double y, double z)
{
    return static_cast<float>(std::sqrt((x - 8.2) * (x - 8.2) + (y - 8.0) * (y - 8.0) + (z - 7.9) * (z - 7.9)) - 6.3);
}
// Squared distances on whole-number samples: a sphere of radius sqrt(10.24) with a radius-3 sphere carved from its top,
// exactly the way a brush edits a stored field. Samples land exactly on the iso value.
float CarvedSquares(double x, double y, double z)
{
    const double solid = (x - 6) * (x - 6) + (y - 6) * (y - 6) + (z - 6) * (z - 6) - 10.24;
    const double brush = (x - 6) * (x - 6) + (y - 6) * (y - 6) + (z - 8) * (z - 8) - 9.0;
    return static_cast<float>(std::max(solid, -brush));
}
float OffsetSphere(double x, double y, double z) { return Sphere(x - 1.0e7, y, z + 2.0e7); }
float Empty(double, double, double) { return 5.0f; }

// Samples `field` on the global lattice for a chunk whose origin is at `origin`, including the two-sample apron.
std::vector<float> Sample(Field field, std::array<int, 3> cells, std::array<double, 3> origin, float spacing)
{
    const int sx = ce::engine::FieldSamplesPerAxis(cells[0]), sy = ce::engine::FieldSamplesPerAxis(cells[1]), sz = ce::engine::FieldSamplesPerAxis(cells[2]);
    std::vector<float> values(static_cast<std::size_t>(sx) * sy * sz);
    for (int z = 0; z < sz; ++z) for (int y = 0; y < sy; ++y) for (int x = 0; x < sx; ++x)
        values[(static_cast<std::size_t>(z) * sy + y) * sx + x] = field(origin[0] + (x - 2) * spacing, origin[1] + (y - 2) * spacing, origin[2] + (z - 2) * spacing);
    return values;
}

bool Mesh(Field field, std::array<int, 3> cells, std::array<double, 3> origin, float spacing, ce::engine::FieldMesh& mesh,
          const std::vector<std::uint16_t>& materials = {})
{
    const auto values = Sample(field, cells, origin, spacing);
    ce::engine::FieldChunk chunk;
    chunk.cells = cells; chunk.spacing = spacing; chunk.origin = origin; chunk.values = values; chunk.materials = materials;
    std::string error;
    return ce::engine::MeshScalarField(chunk, mesh, error);
}

using Key = std::tuple<long, long, long>;
Key Quantize(const ce::engine::FieldMesh& mesh, std::uint32_t index)
{
    const auto q = [](double v) { return std::lround(v * 1000.0); };
    return {q(mesh.origin[0] + mesh.positions[index * 3]), q(mesh.origin[1] + mesh.positions[index * 3 + 1]), q(mesh.origin[2] + mesh.positions[index * 3 + 2])};
}
std::set<std::tuple<Key, Key, Key>> Triangles(const ce::engine::FieldMesh& mesh)
{
    std::set<std::tuple<Key, Key, Key>> out;
    for (std::size_t i = 0; i < mesh.indices.size(); i += 3) {
        std::array<Key, 3> t{Quantize(mesh, mesh.indices[i]), Quantize(mesh, mesh.indices[i + 1]), Quantize(mesh, mesh.indices[i + 2])};
        const auto first = std::min_element(t.begin(), t.end());
        std::rotate(t.begin(), first, t.end()); // canonical rotation keeps the winding
        out.insert({t[0], t[1], t[2]});
    }
    return out;
}
} // namespace

int main()
{
    // An edited field on an integer lattice (a carved sphere, the squared-distance form a game's brush produces) touches the
    // iso value exactly at samples. Neighbouring cell vertices then coincide; the mesher must not emit zero-area triangles,
    // which geometry validation and the collision cook reject.
    ce::engine::FieldMesh carved;
    expect(Mesh(CarvedSquares, {8, 8, 8}, {0, 0, 0}, 1.0f, carved) && carved.indices.size() >= 3 && carved.indices.size() % 3 == 0, "the integer-lattice field meshes");
    bool allUsable = true;
    for (std::size_t i = 0; i < carved.indices.size(); i += 3) {
        const auto P = [&](std::size_t k, int axis) { return static_cast<double>(carved.positions[carved.indices[i + k] * 3 + axis]); };
        const double ux = P(1, 0) - P(0, 0), uy = P(1, 1) - P(0, 1), uz = P(1, 2) - P(0, 2);
        const double vx = P(2, 0) - P(0, 0), vy = P(2, 1) - P(0, 1), vz = P(2, 2) - P(0, 2);
        const double x = uy * vz - uz * vy, y = uz * vx - ux * vz, z = ux * vy - uy * vx;
        if (x * x + y * y + z * z < 1.0e-16) allUsable = false;
    }
    expect(allUsable, "an integer-lattice field produces no degenerate triangles");

    // A sphere inside one chunk: a closed surface, accurate positions, outward normals and winding.
    ce::engine::FieldMesh sphere;
    expect(Mesh(Sphere, {16, 16, 16}, {0, 0, 0}, 1.0f, sphere), "the sphere meshes");
    expect(sphere.VertexCount() > 100 && sphere.indices.size() % 3 == 0, "the sphere has a surface");
    double worstRadius = 0.0, worstNormal = 1.0;
    for (std::size_t v = 0; v < sphere.VertexCount(); ++v) {
        const double x = sphere.positions[v * 3] - 8.2, y = sphere.positions[v * 3 + 1] - 8.0, z = sphere.positions[v * 3 + 2] - 7.9;
        const double r = std::sqrt(x * x + y * y + z * z);
        worstRadius = std::max(worstRadius, std::fabs(r - 6.3));
        const double dot = (x * sphere.normals[v * 3] + y * sphere.normals[v * 3 + 1] + z * sphere.normals[v * 3 + 2]) / r;
        worstNormal = std::min(worstNormal, dot);
    }
    expect(worstRadius < 0.15, "vertices lie on the surface");
    expect(worstNormal > 0.97, "normals point outward along the surface normal");
    int wrongWinding = 0;
    std::map<std::pair<std::uint32_t, std::uint32_t>, int> edgeUse;
    for (std::size_t i = 0; i < sphere.indices.size(); i += 3) {
        const auto a = sphere.indices[i], b = sphere.indices[i + 1], c = sphere.indices[i + 2];
        const auto P = [&](std::uint32_t v, int axis) { return sphere.positions[v * 3 + axis]; };
        const float ux = P(b, 0) - P(a, 0), uy = P(b, 1) - P(a, 1), uz = P(b, 2) - P(a, 2), vx = P(c, 0) - P(a, 0), vy = P(c, 1) - P(a, 1), vz = P(c, 2) - P(a, 2);
        const float nx = uy * vz - uz * vy, ny = uz * vx - ux * vz, nz = ux * vy - uy * vx;
        const float dot = nx * (sphere.normals[a * 3] + sphere.normals[b * 3] + sphere.normals[c * 3]) + ny * (sphere.normals[a * 3 + 1] + sphere.normals[b * 3 + 1] + sphere.normals[c * 3 + 1])
                        + nz * (sphere.normals[a * 3 + 2] + sphere.normals[b * 3 + 2] + sphere.normals[c * 3 + 2]);
        if (dot <= 0.0f) ++wrongWinding;
        for (auto [p, q] : {std::pair{a, b}, std::pair{b, c}, std::pair{c, a}}) ++edgeUse[{std::min(p, q), std::max(p, q)}];
    }
    expect(wrongWinding == 0, "triangles wind counter-clockwise seen from outside");
    expect(std::all_of(edgeUse.begin(), edgeUse.end(), [](const auto& e) { return e.second == 2; }), "the closed surface is watertight (every edge shared by two triangles)");

    // Chunk seams: each half closes onto the shared face plane (so its triangles differ from one large chunk's there), and the
    // two must meet in it exactly: every edge of the joined surface has two triangles, one each way, except on the outer planes.
    ce::engine::FieldMesh left, right;
    expect(Mesh(Sphere, {8, 8, 8}, {0, 0, 0}, 1.0f, left) && Mesh(Sphere, {8, 8, 8}, {8, 0, 0}, 1.0f, right), "the half chunks mesh");
    auto joined = Triangles(left);
    for (const auto& t : Triangles(right)) joined.insert(t);
    expect(!joined.empty() && joined.size() == Triangles(left).size() + Triangles(right).size(), "adjacent chunks emit no duplicate triangles");
    std::map<std::pair<Key, Key>, int> directed;
    for (const auto& [a, b, c] : joined) { ++directed[{a, b}]; ++directed[{b, c}]; ++directed[{c, a}]; }
    const auto onOuterPlane = [](const Key& a, const Key& b) {
        const auto both = [](long p, long q, long plane) { return p == plane && q == plane; };
        return both(std::get<0>(a), std::get<0>(b), 0) || both(std::get<0>(a), std::get<0>(b), 16000)
            || both(std::get<1>(a), std::get<1>(b), 0) || both(std::get<1>(a), std::get<1>(b), 8000)
            || both(std::get<2>(a), std::get<2>(b), 0) || both(std::get<2>(a), std::get<2>(b), 8000);
    };
    int cracks = 0, overlaps = 0, seamEdges = 0;
    for (const auto& [edge, count] : directed) {
        if (count != 1) ++overlaps;
        const auto reverse = directed.find({edge.second, edge.first});
        if (reverse == directed.end()) { if (!onOuterPlane(edge.first, edge.second)) ++cracks; }
        else if (std::get<0>(edge.first) == 8000 && std::get<0>(edge.second) == 8000) ++seamEdges;
    }
    expect(cracks == 0 && seamEdges > 0, "adjacent chunks join without cracks");
    expect(overlaps == 0, "no edge of the joined surface is used twice the same way");
    double seamNormalDelta = 0.0;
    for (std::size_t l = 0; l < left.VertexCount(); ++l) for (std::size_t r = 0; r < right.VertexCount(); ++r) {
        if (Quantize(left, static_cast<std::uint32_t>(l)) != Quantize(right, static_cast<std::uint32_t>(r))) continue;
        for (int a = 0; a < 3; ++a) seamNormalDelta = std::max(seamNormalDelta, static_cast<double>(std::fabs(left.normals[l * 3 + a] - right.normals[r * 3 + a])));
    }
    expect(seamNormalDelta < 1e-5, "normals agree across the seam");

    // Far from the world origin the chunk keeps its precision: positions are local and the origin is carried separately.
    ce::engine::FieldMesh far;
    const std::array<double, 3> farOrigin{1.0e7, 0, -2.0e7};
    expect(Mesh(OffsetSphere, {16, 16, 16}, farOrigin, 1.0f, far) && far.origin == farOrigin, "a far chunk meshes");
    expect(far.positions == sphere.positions && far.indices == sphere.indices, "a far chunk is identical in local coordinates");

    // Materials: two regions blend across their boundary with normalised weights; results are deterministic.
    const int n = ce::engine::FieldSamplesPerAxis(16);
    std::vector<std::uint16_t> materials(static_cast<std::size_t>(n) * n * n);
    for (int z = 0; z < n; ++z) for (int y = 0; y < n; ++y) for (int x = 0; x < n; ++x)
        materials[(static_cast<std::size_t>(z) * n + y) * n + x] = (x - 2) < 8 ? 7 : 9;
    ce::engine::FieldMesh blended, again;
    expect(Mesh(Sphere, {16, 16, 16}, {0, 0, 0}, 1.0f, blended, materials) && Mesh(Sphere, {16, 16, 16}, {0, 0, 0}, 1.0f, again, materials), "the material chunk meshes");
    bool normalised = blended.materials.size() == blended.VertexCount(), sawBlend = false, sawSeven = false, sawNine = false;
    for (const auto& blend : blended.materials) {
        float total = 0; for (const float w : blend.weights) total += w;
        normalised = normalised && std::fabs(total - 1.0f) < 1e-4f;
        sawBlend = sawBlend || (blend.weights[1] > 0.0f);
        sawSeven = sawSeven || blend.ids[0] == 7; sawNine = sawNine || blend.ids[0] == 9;
    }
    expect(normalised && sawBlend && sawSeven && sawNine, "material weights are normalised and blend across the boundary");
    expect(blended.positions == again.positions && blended.indices == again.indices && std::equal(blended.materials.begin(), blended.materials.end(), again.materials.begin(),
        [](const auto& a, const auto& b) { return a.ids == b.ids && a.weights == b.weights; }), "meshing is deterministic");

    // An empty field gives an empty mesh; invalid chunks are rejected.
    ce::engine::FieldMesh empty;
    expect(Mesh(Empty, {8, 8, 8}, {0, 0, 0}, 1.0f, empty) && empty.indices.empty(), "an empty field meshes to nothing");
    std::string error;
    ce::engine::FieldChunk bad; bad.cells = {8, 8, 8}; ce::engine::FieldMesh rejected;
    expect(!ce::engine::MeshScalarField(bad, rejected, error), "a chunk with no samples is rejected");

    if (failures == 0) std::cout << "scalar field mesher passed\n";
    return failures == 0 ? 0 : 1;
}
