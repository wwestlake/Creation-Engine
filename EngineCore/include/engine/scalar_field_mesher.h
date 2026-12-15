#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace ce::engine
{
// Generic volumetric scalar-field meshing for the shared runtime. It turns a sampled field into a smooth triangle surface using
// Surface Nets (one vertex per surface-crossing cell, placed from the edge crossings). It knows nothing about what the field
// represents: terrain, caves, metaballs and sculpted objects all use it, and a game supplies the field and the materials.
//
// Convention: a sample below `isoValue` is inside (solid) and a sample above it is outside. Normals point out of the solid.
//
// Chunking. A chunk meshes `cells` cells per axis. Its sample grid must hold cells + 4 samples per axis: two samples before the
// chunk's origin and two after its far corner. Vertex positions use the samples from the origin to the far corner; the outer
// samples give the normals there their gradients. Sample (2,2,2) of the grid is the chunk origin. The caller evaluates the field on the same global lattice for every chunk and the result is identical
// whichever chunk produced it.
//
// Positions are returned as floats relative to the chunk origin, with the origin carried separately in double precision, so a
// chunk far from the world origin keeps full precision.
//
// Seams. A chunk's mesh depends on its own samples alone, and it still meets every neighbouring chunk without a gap, whatever
// the neighbour's spacing. The chunk closes its surface onto its six face planes: where the surface crosses a face, the mesh
// ends on vertices that lie in that plane and are computed from the plane's samples only (one per face square, one per segment
// of a chunk edge). The chunk on the other side computes the same vertices from the same samples and closes its surface onto
// them, so the two meshes share their boundary exactly: the union is watertight, and the collision shape (the same mesh) has
// no gaps for anything to fall through.
//
// A face shared with a coarser chunk is meshed at the coarser spacing: `faceCoarsening[f]` is how many levels coarser (the face
// spacing is spacing * 2^coarsening). The finer chunk constrains its samples in that plane to the coarse samples (linear along
// coarse lines, bilinear inside coarse squares), so both chunks see the same surface crossing the plane. A chunk edge is
// shared by four chunks and uses the coarsest of them: `lineCoarsening[l]`. Line l runs along axis l / 4 at the low (bit 0
// clear) or high (bit 0 set) side of the first other axis and the low or high (bit 1) side of the second other axis, the other
// axes taken in x, y, z order. TerrainLodPlanner (terrain_lod.h) fills both from the levels of the neighbouring chunks. Zero
// everywhere (the default) is right for a chunk whose neighbours all share its spacing.

inline constexpr int fieldApron = 2;

struct FieldChunk
{
    std::array<int, 3> cells{};                 // cells to mesh along each axis (1..128)
    float spacing = 1.0f;                        // distance between samples
    std::array<double, 3> origin{};              // world position of the chunk origin (sample 2,2,2)
    std::span<const float> values;               // (cells + 4)^3 samples, x varies fastest
    std::span<const std::uint16_t> materials;    // optional, the same layout; material id per sample (0 = undefined)
    std::span<const float> skyVisibility;        // optional, the same layout; per-sample sky visibility [0=cave .. 1=open sky]
    float isoValue = 0.0f;
    std::array<std::uint8_t, 6> faceCoarsening{};   // per face (-x, +x, -y, +y, -z, +z): levels the face is coarser than the chunk
    std::array<std::uint8_t, 12> lineCoarsening{};  // per chunk edge (see Seams above): levels it is coarser than the chunk
};

// A vertex blends up to four materials. Weights sum to 1; unused entries have id 0 and weight 0.
struct FieldMaterialBlend
{
    std::array<std::uint16_t, 4> ids{};
    std::array<float, 4> weights{};
};

struct FieldMesh
{
    std::array<double, 3> origin{};
    std::vector<float> positions;    // 3 per vertex, relative to origin
    std::vector<float> normals;      // 3 per vertex
    std::vector<FieldMaterialBlend> materials; // one per vertex; empty when the chunk had no material samples
    std::vector<float> skyVisibility;          // one per vertex [0..1]; empty when the chunk had no sky visibility samples
    std::vector<std::uint32_t> indices;        // triangles, counter-clockwise seen from outside the solid
    [[nodiscard]] std::size_t VertexCount() const noexcept { return positions.size() / 3; }
};

// Returns false and sets `error` for an invalid chunk (sizes, sample counts, a coarsening the chunk's cells cannot hold). An empty
// mesh is a valid result.
[[nodiscard]] bool MeshScalarField(const FieldChunk& chunk, FieldMesh& mesh, std::string& error);

// Number of samples a chunk's grid needs per axis.
[[nodiscard]] constexpr int FieldSamplesPerAxis(int cells) noexcept { return cells + 2 * fieldApron; }
} // namespace ce::engine
