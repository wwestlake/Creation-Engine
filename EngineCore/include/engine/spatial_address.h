#pragma once

#include <cmath>
#include <compare>
#include <cstdint>
#include <optional>
#include <vector>

namespace ce::engine
{

struct RegionAddress
{
    std::int64_t x = 0, y = 0, z = 0;
    auto operator<=>(const RegionAddress&) const = default;
};

enum class RegionNeighborhood { cube, faceDistance };

// Grid addressing is independent of the ECS and uses half-open intervals.
// The limit leaves ample integer headroom for neighborhood arithmetic and
// keeps address conversion inside the exactly representable range of double.
class RegionGrid final
{
public:
    static constexpr std::int64_t coordinateLimit = 1LL << 48;
    static constexpr int maximumRadius = 3;

    explicit RegionGrid(double edgeMeters) : edge_(edgeMeters) {}
    [[nodiscard]] double Edge() const noexcept { return edge_; }
    [[nodiscard]] bool Valid() const noexcept { return std::isfinite(edge_) && edge_ >= 1.0 && edge_ <= 65536.0; }

    [[nodiscard]] std::optional<RegionAddress> Locate(double x, double y, double z) const noexcept
    {
        if (!Valid()) return {};
        const auto index = [this](double position) -> std::optional<std::int64_t> {
            const double cell = std::floor(position / edge_);
            if (!std::isfinite(cell) || cell < -coordinateLimit || cell > coordinateLimit) return {};
            return static_cast<std::int64_t>(cell);
        };
        const auto ix = index(x), iy = index(y), iz = index(z);
        if (!ix || !iy || !iz) return {};
        return RegionAddress{*ix, *iy, *iz};
    }

    [[nodiscard]] std::vector<RegionAddress> Neighbors(RegionAddress cell, int radius,
                                                       RegionNeighborhood kind = RegionNeighborhood::cube) const
    {
        if (!Valid() || !Contains(cell) || radius < 0 || radius > maximumRadius) return {};
        std::vector<RegionAddress> results;
        for (int x = -radius; x <= radius; ++x)
            for (int y = -radius; y <= radius; ++y)
                for (int z = -radius; z <= radius; ++z) {
                    if (kind == RegionNeighborhood::faceDistance && std::abs(x) + std::abs(y) + std::abs(z) > radius)
                        continue;
                    const RegionAddress neighbor{cell.x + x, cell.y + y, cell.z + z};
                    if (Contains(neighbor)) results.push_back(neighbor);
                }
        return results;
    }

    [[nodiscard]] static bool Contains(RegionAddress address) noexcept
    {
        const auto valid = [](auto coordinate) { return coordinate >= -coordinateLimit && coordinate <= coordinateLimit; };
        return valid(address.x) && valid(address.y) && valid(address.z);
    }

private:
    double edge_;
};

} // namespace ce::engine
