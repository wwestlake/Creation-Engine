#pragma once

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <juce_core/juce_core.h>

#include "engine/math.h"

namespace ce::engine { class World; }

namespace ce::navigation
{
// The walkers a navigation mesh is built for (docs/NAVIGATION.md). Distances in metres, slope in degrees.
struct AgentSettings {
    float radius = 0.4f;
    float height = 1.8f;
    float maxClimb = 0.4f;
    float maxSlopeDegrees = 45.0f;
    float cellSize = 0.2f;     // horizontal voxel size; grown automatically so the grid stays within kMaxGridCells per side
    float cellHeight = 0.1f;
};

struct BuildReport {
    bool ok = false;
    juce::String error;
    int sourceEntities = 0, sourceTriangles = 0;
    int polygons = 0, vertices = 0, gridWidth = 0, gridHeight = 0;
    float cellSize = 0.0f;
    double milliseconds = 0.0;
    std::size_t dataBytes = 0;
    engine::Vec3 minimum{}, maximum{};
};

// One navigation mesh for one world, built from the world's static collision (Recast), queried with Detour. Single tile:
// the walkable area is limited to kMaxGridCells x kMaxGridCells cells. Thread safe: queries and builds take the same lock.
class NavigationMesh final {
public:
    static constexpr int kMaxGridCells = 2048;
    static constexpr int kMaxPathPolygons = 512;
    static constexpr int kMaxPathPoints = 256;

    NavigationMesh();
    ~NavigationMesh();
    NavigationMesh(const NavigationMesh&) = delete;
    NavigationMesh& operator=(const NavigationMesh&) = delete;

    // Collects the world's static, non-sensor colliders (boxes, spheres, capsules and generated triangle meshes such as terrain)
    // and builds the mesh. Takes the world's registry lock itself. A failed build keeps the previous mesh.
    BuildReport BuildFromWorld(engine::World& world, const AgentSettings& settings);
    // Builds from triangles already in world space (3 floats per vertex, 3 indices per triangle).
    BuildReport Build(const std::vector<float>& vertices, const std::vector<int>& triangles, const AgentSettings& settings);
    void Clear();

    [[nodiscard]] bool Ready() const;
    // A walkable path from start to end: corner points, start first. The end is moved to the nearest reachable point when it is
    // off the mesh or cut off (`complete` false then). Empty when start is not near the mesh.
    struct Path { std::vector<engine::Vec3> points; bool complete = false; float length = 0.0f; };
    [[nodiscard]] Path FindPath(engine::Vec3 start, engine::Vec3 end) const;
    // The nearest point on the mesh within `reach` metres horizontally (4 vertically), if any.
    [[nodiscard]] bool Nearest(engine::Vec3 point, float reach, engine::Vec3& result) const;

    // --- Streamed (tiled) mode, for worlds too large for one tile. The world is cut into square tiles of `tileSize` metres; only
    // tiles near a centre are resident, at most `maxTiles` (least recently used go first). Tiles are built from the world's
    // static collision on demand. Switching to streamed mode drops a mesh built by BuildFromWorld.
    struct StreamReport {
        bool ok = false;
        juce::String error;
        int built = 0, empty = 0, removed = 0, resident = 0, failed = 0;
        double milliseconds = 0.0;
    };
    // Sets tile size (8..128 m) and the resident cap (1..256). Applies to the next stream; drops resident tiles if it changes.
    bool ConfigureStreaming(float tileSize, int maxTiles);
    // Makes the tiles within `radius` metres of `centre` resident (nearest first, at most `maxNewTiles` built per call).
    StreamReport StreamAround(engine::World& world, engine::Vec3 centre, float radius, const AgentSettings& settings, int maxNewTiles);
    // Drops resident tiles touching the sphere (collision there changed); the next stream rebuilds them. Returns how many.
    int Invalidate(engine::Vec3 centre, float radius);
    [[nodiscard]] int ResidentTiles() const;
    [[nodiscard]] bool Streamed() const;

    // --- Crowd steering (Detour crowd): agents that follow the mesh to a target while avoiding each other. One crowd per mesh.
    // Create it after the mesh exists; rebuilding or clearing the mesh drops the crowd. Agent ids are small integers (-1: none).
    struct CrowdAgentState { bool valid = false, arrived = false; engine::Vec3 position{}, velocity{}; };
    bool CrowdConfigure(int maxAgents, float maxAgentRadius);
    int CrowdAdd(engine::Vec3 position, float radius, float height, float maxSpeed, float maxAcceleration);
    bool CrowdRemove(int agent);
    bool CrowdTarget(int agent, engine::Vec3 target);   // snapped to the mesh; false when the agent or target is off the mesh
    bool CrowdStop(int agent);
    int CrowdUpdate(float seconds);                      // advances every agent; returns how many are active
    [[nodiscard]] CrowdAgentState CrowdAgentAt(int agent) const;
    [[nodiscard]] int CrowdActive() const;

    [[nodiscard]] BuildReport LastBuild() const;
    [[nodiscard]] std::uint64_t Queries() const;
    [[nodiscard]] juce::var Describe() const;

private:
    BuildReport BuildMesh(const std::vector<float>& vertices, const std::vector<int>& triangles, const AgentSettings& settings);
    struct Impl;
    mutable std::mutex mutex_;
    std::unique_ptr<Impl> impl_;
};
} // namespace ce::navigation
