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
// chunk's origin and two after its far corner. The outer samples let neighbouring chunks agree exactly on the vertices along
// shared faces (so there are no cracks) and on the normals there (so there are no shading seams). Sample (2,2,2) of the grid is
// the chunk origin. The caller evaluates the field on the same global lattice for every chunk and the result is identical
// whichever chunk produced it.
//
// Positions are returned as floats relative to the chunk origin, with the origin carried separately in double precision, so a
// chunk far from the world origin keeps full precision.
//
// Level of detail. Chunks meshed at different spacings do not meet exactly: the vertices of their outermost cells sit at
// different places, and where the coarser chunk's surface stops short of the finer one's start a gap opens. `skirtFaces` names
// the faces (bits in the order -x, +x, -y, +y, -z, +z) that border a chunk of a different spacing. Along each, the mesher
// carries the surface on past its open edge by `skirtDepth`, in the surface's own tangent plane and toward the neighbour (a
// flange), so the two chunks always overlap and nothing shows through the seam. Use 1.5 times the coarser spacing. A face
// that borders a chunk of the same spacing needs nothing and keeps the exact shared vertices. Flange triangles follow the
// surface triangles in the index list (`surfaceIndexCount` marks where they start) and their vertices follow the surface
// vertices (`surfaceVertexCount`), so collision cooks the surface alone.

inline constexpr int fieldApron = 2;

struct FieldChunk
{
    std::array<int, 3> cells{};                 // cells to mesh along each axis (1..128)
    float spacing = 1.0f;                        // distance between samples
    std::array<double, 3> origin{};              // world position of the chunk origin (sample 2,2,2)
    std::span<const float> values;               // (cells + 4)^3 samples, x varies fastest
    std::span<const std::uint16_t> materials;    // optional, the same layout; material id per sample (0 = undefined)
    float isoValue = 0.0f;
    std::uint8_t skirtFaces = 0;                 // faces that border a chunk of different spacing (bit 0 = -x, 1 = +x, 2 = -y, 3 = +y, 4 = -z, 5 = +z)
    float skirtDepth = 0.0f;                     // how far a flange reaches, in the same units as `spacing`; use 1.5 times the coarser chunk's spacing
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
    std::vector<std::uint32_t> indices;        // triangles, counter-clockwise seen from outside the solid, then skirt triangles (both windings)
    std::size_t surfaceIndexCount = 0;         // indices that belong to the surface itself; the rest are skirts
    std::size_t surfaceVertexCount = 0;        // vertices the surface uses; skirt vertices follow
    [[nodiscard]] std::size_t VertexCount() const noexcept { return positions.size() / 3; }
};

// Returns false and sets `error` for an invalid chunk (sizes, sample counts). An empty mesh is a valid result.
[[nodiscard]] bool MeshScalarField(const FieldChunk& chunk, FieldMesh& mesh, std::string& error);

// Number of samples a chunk's grid needs per axis.
[[nodiscard]] constexpr int FieldSamplesPerAxis(int cells) noexcept { return cells + 2 * fieldApron; }
} // namespace ce::engine
