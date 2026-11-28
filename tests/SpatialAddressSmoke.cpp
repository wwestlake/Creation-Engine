#include "engine/spatial_address.h"

#include <algorithm>
#include <iostream>
#include <limits>

int main()
{
    using ce::engine::RegionAddress;
    using ce::engine::RegionGrid;
    const RegionGrid grid(4.0);
    const auto center = grid.Locate(0.0, -4.0, 4.0);
    if (center != RegionAddress{0, -1, 1} || grid.Locate(-0.00001, -4.00001, 3.99999) != RegionAddress{-1, -2, 0}
        || grid.Locate(-4.0, 0.0, -8.0) != RegionAddress{-1, 0, -2}
        || grid.Locate(std::numeric_limits<double>::infinity(), 0, 0) || RegionGrid(0).Locate(0, 0, 0))
        return 1;

    const auto neighbors = grid.Neighbors(*center, 1);
    if (neighbors.size() != 27 || !std::is_sorted(neighbors.begin(), neighbors.end())
        || std::find(neighbors.begin(), neighbors.end(), RegionAddress{-1, -2, 0}) == neighbors.end()
        || grid.Neighbors({RegionGrid::coordinateLimit, 0, 0}, 1).size() != 18)
        return 2;

    const auto faceNeighbors = grid.Neighbors(*center, 1, ce::engine::RegionNeighborhood::faceDistance);
    if (faceNeighbors.size() != 7 || !std::is_sorted(faceNeighbors.begin(), faceNeighbors.end())
        || std::find(faceNeighbors.begin(), faceNeighbors.end(), RegionAddress{-1, -2, 0}) != faceNeighbors.end())
        return 3;

    std::cout << "Canonical addresses and negative boundaries passed.\n";
}
