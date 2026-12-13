#pragma once

#include "engine/large_world.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <tuple>
#include <vector>

namespace ce::engine
{
// Level of detail for chunked volumetric terrain. Pure and generic: it knows nothing about what a chunk holds, and it works on
// double-precision distances, so it is as exact 4e9 metres from the origin as at it. Level 0 is the finest; each level doubles
// the sample spacing. Every chunk covers the same span of the grid whatever its level, so a coarser chunk has fewer cells
// (`baseCells >> level` per axis) and is cheaper to sample and to mesh. Chunks of different levels meet watertight: each closes
// its surface onto seam vertices both compute from the shared face's samples at the coarser spacing (see "Seams" in
// scalar_field_mesher.h). LodSeamsFor gives a chunk those spacings from its neighbours' levels.

struct LodPolicy
{
    double baseDistance = 128.0;  // level 0 reaches this far; level L reaches baseDistance * 2^L; the last level has no limit
    int levels = 4;               // how many levels exist (1..16)
    double hysteresis = 0.15;     // a chunk keeps its level until the distance passes a boundary by this fraction
};

// The level for a chunk `distance` metres from the viewer. `current` (or -1) is the level it has now; it is kept while the
// distance stays within the hysteresis band of that level, so a viewer standing on a boundary does not make a chunk flicker.
[[nodiscard]] inline int SelectLodLevel(const LodPolicy& policy, double distance, int current = -1) noexcept
{
    const int levels = std::clamp(policy.levels, 1, 16);
    const double base = policy.baseDistance > 0.0 ? policy.baseDistance : 1.0;
    const auto lower = [&](int level) { return level <= 0 ? 0.0 : base * std::ldexp(1.0, level - 1); };
    const auto upper = [&](int level) { return level >= levels - 1 ? std::numeric_limits<double>::infinity() : base * std::ldexp(1.0, level); };
    if (current >= 0 && current < levels) {
        const double h = std::max(policy.hysteresis, 0.0);
        if (distance >= lower(current) * (1.0 - h) && distance < upper(current) * (1.0 + h)) return current;
    }
    int level = 0;
    while (level < levels - 1 && distance >= upper(level)) ++level;
    return level;
}

[[nodiscard]] inline double LodSpacing(double baseSpacing, int level) noexcept { return baseSpacing * std::ldexp(1.0, std::max(level, 0)); }

// Face neighbour order everywhere in this header: -x, +x, -y, +y, -z, +z. A level of -1 means there is no neighbour (nothing is
// loaded there); its seam takes the chunk's own spacing.
using LodNeighbours = std::array<int, 6>;
// The twelve chunks that share only an edge with a chunk, in the mesher's chunk-edge order: edge e runs along axis e / 4, on the
// low or high side (bit 0) of the first other axis and the low or high side (bit 1) of the second, other axes in x, y, z order.
using LodEdgeNeighbours = std::array<int, 12>;

// How much coarser than the chunk each face and chunk edge is meshed (levels), as FieldChunk::faceCoarsening/lineCoarsening take
// them. A face takes the coarser of the two chunks sharing it; a chunk edge the coarsest of the four.
struct LodSeams
{
    std::array<std::uint8_t, 6> faces{};
    std::array<std::uint8_t, 12> lines{};
    friend bool operator==(const LodSeams&, const LodSeams&) = default;
    // 3 bits per entry, faces then lines (a chunk has at most 128 cells, so no seam is more than 7 levels coarser).
    [[nodiscard]] std::int64_t Pack() const noexcept
    {
        std::int64_t code = 0;
        for (int i = 0; i < 18; ++i) code |= static_cast<std::int64_t>(std::min<int>(i < 6 ? faces[i] : lines[i - 6], 7)) << (3 * i);
        return code;
    }
    [[nodiscard]] static LodSeams Unpack(std::int64_t code) noexcept
    {
        LodSeams seams;
        for (int i = 0; i < 18; ++i) {
            const auto value = static_cast<std::uint8_t>((code >> (3 * i)) & 7);
            (i < 6 ? seams.faces[i] : seams.lines[i - 6]) = value;
        }
        return seams;
    }
    [[nodiscard]] bool Uniform() const noexcept { return *this == LodSeams{}; }
};

[[nodiscard]] inline LodSeams LodSeamsFor(int level, const LodNeighbours& faces, const LodEdgeNeighbours& edges) noexcept
{
    const auto coarser = [level](int other) { return static_cast<std::uint8_t>(std::clamp(other - level, 0, 7)); };
    LodSeams seams;
    for (int f = 0; f < 6; ++f) seams.faces[f] = coarser(faces[f]);
    for (int e = 0; e < 12; ++e) {
        const int axis = e / 4;
        const int first = axis == 0 ? 1 : 0, second = axis == 2 ? 1 : 2;
        seams.lines[e] = std::max({coarser(edges[e]), seams.faces[first * 2 + (e & 1)], seams.faces[second * 2 + ((e >> 1) & 1)]});
    }
    return seams;
}

// Keeps the level of every resident chunk of a regular grid and says which chunks must be meshed again when the viewer moves.
// A chunk needs a new mesh when its own level changes, and also when a neighbour's changes its seams: forgetting the second half
// is how cracks come back, so it is done here rather than left to each caller.
class TerrainLodPlanner
{
public:
    using Coord = std::tuple<std::int64_t, std::int64_t, std::int64_t>;
    struct Chunk
    {
        Coord coord;
        int level = 0;
        LodSeams seams;
        double spacing = 1.0;
        int cells = 1;               // cells per axis for this level: baseCells >> level
    };

    // The grid has square cells of `baseCells * baseSpacing` metres from `gridOrigin`; each resident chunk is one of them and its
    // level only changes its sample spacing (baseSpacing * 2^level) and cell count (baseCells >> level).
    TerrainLodPlanner(LodPolicy policy, double baseSpacing, int baseCells, DVec3 gridOrigin = {})
        : policy_(policy), baseSpacing_(baseSpacing), baseCells_(baseCells),
          chunkSize_(baseSpacing * static_cast<double>(baseCells)), origin_(gridOrigin)
    {
        // A level cannot have fewer than one cell.
        while (policy_.levels > 1 && (baseCells_ >> (policy_.levels - 1)) < 1) --policy_.levels;
    }

    [[nodiscard]] DVec3 CentreOf(const Coord& c) const noexcept
    {
        return {origin_.x + (static_cast<double>(std::get<0>(c)) + 0.5) * chunkSize_, origin_.y + (static_cast<double>(std::get<1>(c)) + 0.5) * chunkSize_,
                origin_.z + (static_cast<double>(std::get<2>(c)) + 0.5) * chunkSize_};
    }
    [[nodiscard]] DVec3 OriginOf(const Coord& c) const noexcept
    {
        return {origin_.x + static_cast<double>(std::get<0>(c)) * chunkSize_, origin_.y + static_cast<double>(std::get<1>(c)) * chunkSize_,
                origin_.z + static_cast<double>(std::get<2>(c)) * chunkSize_};
    }

    // Brings the resident set to exactly `resident` and every level up to date for a viewer at `viewer`. Returns the chunks to
    // mesh (new ones, ones whose level changed and ones whose seams changed); `removed` receives the coordinates that left.
    std::vector<Chunk> Update(DVec3 viewer, const std::vector<Coord>& resident, std::vector<Coord>* removed = nullptr)
    {
        std::map<Coord, int> next;
        for (const auto& c : resident) {
            const auto found = levels_.find(c);
            const DVec3 centre = CentreOf(c);
            const double distance = std::sqrt((centre.x - viewer.x) * (centre.x - viewer.x) + (centre.y - viewer.y) * (centre.y - viewer.y) + (centre.z - viewer.z) * (centre.z - viewer.z));
            next[c] = SelectLodLevel(policy_, distance, found != levels_.end() ? found->second : -1);
        }
        if (removed)
            for (const auto& [c, level] : levels_) if (!next.contains(c)) removed->push_back(c);
        std::vector<Chunk> out;
        std::map<Coord, Chunk> meshed;
        for (const auto& [c, level] : next) {
            Chunk chunk{c, level, LodSeamsFor(level, NeighboursOf(c, next), EdgeNeighboursOf(c, next)), LodSpacing(baseSpacing_, level),
                        std::max(baseCells_ >> level, 1)};
            const auto before = meshed_.find(c);
            if (before == meshed_.end() || before->second.level != chunk.level || !(before->second.seams == chunk.seams))
                out.push_back(chunk);
            meshed[c] = chunk;
        }
        levels_ = std::move(next);
        meshed_ = std::move(meshed);
        return out;
    }
    [[nodiscard]] int LevelOf(const Coord& c) const { const auto found = levels_.find(c); return found == levels_.end() ? -1 : found->second; }
    // The seams of a resident chunk as last planned (all zero for one that is not resident).
    [[nodiscard]] LodSeams SeamsOf(const Coord& c) const { const auto found = meshed_.find(c); return found == meshed_.end() ? LodSeams{} : found->second.seams; }
    [[nodiscard]] std::size_t Size() const noexcept { return levels_.size(); }

private:
    [[nodiscard]] static LodNeighbours NeighboursOf(const Coord& c, const std::map<Coord, int>& levels)
    {
        static constexpr std::array<std::array<int, 3>, 6> step{{{-1, 0, 0}, {1, 0, 0}, {0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}}};
        LodNeighbours out;
        for (int i = 0; i < 6; ++i) {
            const auto found = levels.find({std::get<0>(c) + step[i][0], std::get<1>(c) + step[i][1], std::get<2>(c) + step[i][2]});
            out[i] = found == levels.end() ? -1 : found->second;
        }
        return out;
    }
    [[nodiscard]] static LodEdgeNeighbours EdgeNeighboursOf(const Coord& c, const std::map<Coord, int>& levels)
    {
        LodEdgeNeighbours out;
        for (int e = 0; e < 12; ++e) {
            const int axis = e / 4;
            const int first = axis == 0 ? 1 : 0, second = axis == 2 ? 1 : 2;
            std::array<std::int64_t, 3> at{std::get<0>(c), std::get<1>(c), std::get<2>(c)};
            at[first] += (e & 1) ? 1 : -1;
            at[second] += (e & 2) ? 1 : -1;
            const auto found = levels.find({at[0], at[1], at[2]});
            out[e] = found == levels.end() ? -1 : found->second;
        }
        return out;
    }

    LodPolicy policy_;
    double baseSpacing_;
    int baseCells_;
    double chunkSize_;
    DVec3 origin_;
    std::map<Coord, int> levels_;
    std::map<Coord, Chunk> meshed_;
};
} // namespace ce::engine
