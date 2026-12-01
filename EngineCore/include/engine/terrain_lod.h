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
// (`baseCells >> level` per axis) and is cheaper to sample and to mesh. Chunks of different levels meet with skirts (see
// scalar_field_mesher.h).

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

// Neighbour order everywhere in this header: -x, +x, -y, +y, -z, +z. A level of -1 means there is no neighbour (nothing is
// loaded there), which needs no skirt.
using LodNeighbours = std::array<int, 6>;

// The faces of a chunk at `level` that border a loaded chunk of a different level, as a bit mask (bit i is neighbour i).
[[nodiscard]] inline std::uint8_t LodSkirtFaces(int level, const LodNeighbours& neighbours) noexcept
{
    std::uint8_t mask = 0;
    for (int i = 0; i < 6; ++i)
        if (neighbours[i] >= 0 && neighbours[i] != level) mask |= static_cast<std::uint8_t>(1u << i);
    return mask;
}

// How far a skirt must drop: the two surfaces can differ by about a cell of the coarser spacing, so it is 1.5 of those.
[[nodiscard]] inline double LodSkirtDepth(double baseSpacing, int level, const LodNeighbours& neighbours) noexcept
{
    int coarsest = level;
    for (int i = 0; i < 6; ++i)
        if (neighbours[i] >= 0 && neighbours[i] != level) coarsest = std::max(coarsest, neighbours[i]);
    return 1.5 * LodSpacing(baseSpacing, coarsest);
}

// Keeps the level of every resident chunk of a regular grid and says which chunks must be meshed again when the viewer moves.
// A chunk needs a new mesh when its own level changes, and also when a neighbour's changes, because its skirts depend on it:
// forgetting the second half is how seams come back, so it is done here rather than left to each caller.
class TerrainLodPlanner
{
public:
    using Coord = std::tuple<std::int64_t, std::int64_t, std::int64_t>;
    struct Chunk
    {
        Coord coord;
        int level = 0;
        std::uint8_t skirtFaces = 0;
        double spacing = 1.0;
        int cells = 1;               // cells per axis for this level: baseCells >> level
        double skirtDepth = 0.0;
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
    // mesh (new ones, ones whose level changed and ones whose skirts changed); `removed` receives the coordinates that left.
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
            const LodNeighbours neighbours = NeighboursOf(c, next);
            Chunk chunk{c, level, LodSkirtFaces(level, neighbours), LodSpacing(baseSpacing_, level), std::max(baseCells_ >> level, 1), LodSkirtDepth(baseSpacing_, level, neighbours)};
            const auto before = meshed_.find(c);
            if (before == meshed_.end() || before->second.level != chunk.level || before->second.skirtFaces != chunk.skirtFaces
                || before->second.skirtDepth != chunk.skirtDepth)
                out.push_back(chunk);
            meshed[c] = chunk;
        }
        levels_ = std::move(next);
        meshed_ = std::move(meshed);
        return out;
    }
    [[nodiscard]] int LevelOf(const Coord& c) const { const auto found = levels_.find(c); return found == levels_.end() ? -1 : found->second; }
    [[nodiscard]] LodNeighbours NeighboursOfCurrent(const Coord& c) const { return NeighboursOf(c, levels_); }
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

    LodPolicy policy_;
    double baseSpacing_;
    int baseCells_;
    double chunkSize_;
    DVec3 origin_;
    std::map<Coord, int> levels_;
    std::map<Coord, Chunk> meshed_;
};
} // namespace ce::engine
