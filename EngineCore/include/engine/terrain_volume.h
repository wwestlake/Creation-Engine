#pragma once

#include "engine/large_world.h"
#include "engine/scalar_field_mesher.h"

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace ce::engine
{
// An authorable terrain: a bounded volume of scalar-field samples (negative inside the ground, the convention of
// scalar_field_mesher.h) with a material id per sample, divided into cubic chunks that mesh independently.
//
// It is the editor's terrain model, and deliberately the same kind of thing the runtime already consumes: a chunk is handed to
// MeshScalarField with the same apron, sample layout and material blend as a generated chunk, and a level of detail is a
// stride through the same lattice (terrain_lod.h). Generation is deterministic from its settings (integer hashing and double
// arithmetic only), so the same settings give the same terrain in the editor, the Player and the Server. Edits are a small set
// of typed brush operations with validated arguments, the shape of an authoritative request.
//
// Positions in the API are absolute doubles; a volume's own origin is a double, so a volume can sit anywhere in the world.

struct TerrainMaterialRule
{
    std::uint16_t material = 0;
    double minHeight = -1.0e9, maxHeight = 1.0e9;      // metres above the volume's lowest sample
    double minSlopeDegrees = 0.0, maxSlopeDegrees = 90.0;
};

struct TerrainGenerator
{
    std::uint32_t seed = 1;
    double baseHeight = 24.0;       // metres above the volume's floor
    double amplitude = 14.0;        // peak deviation of the ground from baseHeight
    double frequency = 0.02;        // cycles per metre of the first octave
    int octaves = 4;                // 1..8
    double lacunarity = 2.0;
    double gain = 0.5;
    bool caves = false;
    double caveFrequency = 0.07;
    double caveThreshold = 0.62;    // noise above this is open air
    std::uint16_t deepMaterial = 0; // used more than `surfaceDepth` below the ground
    double surfaceDepth = 4.0;
    std::vector<TerrainMaterialRule> rules; // first matching rule wins at the surface; none match -> material 0
};

enum class TerrainBrushOp : std::uint8_t { raise, lower, smooth, flatten, paint };

struct TerrainEdit
{
    TerrainBrushOp op = TerrainBrushOp::raise;
    DVec3 centre{};
    double radius = 4.0;
    double strength = 1.0;          // metres of change per application for raise and lower; 0..1 blend for smooth and flatten
    std::uint16_t material = 0;     // paint only
};

inline constexpr double terrainMaximumBrushRadius = 64.0;
inline constexpr double terrainMaximumStrength = 16.0;
inline constexpr std::uint16_t terrainMaximumMaterial = 63; // per-vertex blending addresses up to 64 layers (Texture2DArray::maximumLayers)

struct TerrainChunkCoord
{
    int x = 0, y = 0, z = 0;
    [[nodiscard]] bool operator==(const TerrainChunkCoord&) const noexcept = default;
    [[nodiscard]] bool operator<(const TerrainChunkCoord& o) const noexcept
    {
        return x != o.x ? x < o.x : (y != o.y ? y < o.y : z < o.z);
    }
};

class TerrainVolume
{
public:
    struct Layout
    {
        std::array<int, 3> chunks{8, 4, 8};
        int chunkCells = 32;        // cells per chunk edge at level 0 (16..64, a power of two)
        float spacing = 1.0f;       // metres between samples at level 0
        DVec3 origin{};             // absolute position of sample (0, 0, 0)
    };
    static constexpr std::size_t maximumSamples = 40u * 1000u * 1000u;

    // Returns false and sets `error` for a layout that is invalid or too large.
    [[nodiscard]] static bool Validate(const Layout& layout, std::string& error);
    explicit TerrainVolume(const Layout& layout);

    [[nodiscard]] const Layout& GetLayout() const noexcept { return layout_; }
    [[nodiscard]] std::array<int, 3> SampleCounts() const noexcept { return samples_; }
    [[nodiscard]] std::size_t SampleCount() const noexcept { return values_.size(); }
    [[nodiscard]] double ChunkSize() const noexcept { return static_cast<double>(layout_.chunkCells) * layout_.spacing; }
    [[nodiscard]] DVec3 ChunkOrigin(const TerrainChunkCoord& c) const noexcept;
    [[nodiscard]] DVec3 ChunkCentre(const TerrainChunkCoord& c) const noexcept;
    [[nodiscard]] bool Contains(const TerrainChunkCoord& c) const noexcept;
    [[nodiscard]] std::vector<TerrainChunkCoord> AllChunks() const;

    // Fills the whole volume from the settings and marks every chunk dirty.
    void Generate(const TerrainGenerator& generator);

    // Applies a brush. Returns false and sets `error` when an argument is out of range (the limits above). On success
    // `affected` receives the chunks whose mesh must be built again (also left dirty for TakeDirty).
    [[nodiscard]] bool Apply(const TerrainEdit& edit, std::vector<TerrainChunkCoord>& affected, std::string& error);

    // The chunks edited or generated since the last call.
    [[nodiscard]] std::vector<TerrainChunkCoord> TakeDirty();
    [[nodiscard]] std::size_t DirtyCount() const noexcept;

    // Samples, clamped to the volume.
    [[nodiscard]] float Value(int x, int y, int z) const noexcept;
    [[nodiscard]] std::uint16_t MaterialAt(int x, int y, int z) const noexcept;
    [[nodiscard]] float Interpolated(const DVec3& position) const noexcept;

    // Distance along `direction` (unit) from `origin` to where the ray first enters the ground, or nullopt if it does not
    // within `maxDistance`. A ray that starts inside the ground returns 0.
    [[nodiscard]] std::optional<double> Raycast(const DVec3& origin, const DVec3& direction, double maxDistance) const;

    // The samples a chunk needs at `level` (0 = finest; each level doubles the spacing and halves the cells), laid out for
    // MeshScalarField: (cells + 4)^3 values, x fastest, with the two-sample apron, sampled at the level's stride. `chunk` is
    // filled with cells, spacing and origin; its `values` and `materials` spans point into the given vectors.
    [[nodiscard]] bool ExtractChunk(const TerrainChunkCoord& c, int level, std::vector<float>& values, std::vector<std::uint16_t>& materials,
                                    FieldChunk& chunk) const;

    // Raw state for persistence: layout, field quantized to 1/64 m, materials. Deserialize replaces this volume's contents and
    // layout (and marks everything dirty).
    [[nodiscard]] std::vector<std::uint8_t> Serialize() const;
    [[nodiscard]] bool Deserialize(const std::uint8_t* data, std::size_t size, std::string& error);

private:
    [[nodiscard]] std::size_t Index(int x, int y, int z) const noexcept
    {
        return (static_cast<std::size_t>(z) * samples_[1] + y) * samples_[0] + x;
    }
    void MarkAround(int x0, int y0, int z0, int x1, int y1, int z1, std::vector<TerrainChunkCoord>& out);

    Layout layout_;
    std::array<int, 3> samples_{};
    std::vector<float> values_;
    std::vector<std::uint16_t> materials_;
    std::vector<std::uint8_t> dirty_;   // one flag per chunk
};
} // namespace ce::engine
