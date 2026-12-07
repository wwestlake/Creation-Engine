#pragma once

#include "engine/math.h"
#include "Render/Scene/Vertex.h"
#include <string>
#include <cstdint>
#include <memory>
#include <vector>

namespace ce::scene
{
inline constexpr std::size_t maximumGeneratedVertices = 65536;
inline constexpr std::size_t maximumGeneratedIndices = 196608;
inline constexpr std::size_t maximumMaterialLayers = 8; // texture layers a per-vertex material id can name

struct GeometryData {
    std::vector<Vertex> vertices;
    std::vector<std::uint32_t> indices;
    std::string material;
    engine::Vec3 minimum{}, maximum{};
};

using Geometry = std::shared_ptr<const GeometryData>;
struct GeneratedSurface { Geometry data; };
enum class GeneratedCollisionKind { staticTriangles, dynamicConvex };
struct GeneratedCollider { Geometry data; GeneratedCollisionKind kind; };
struct RuntimeCreated {};
// Generated geometry its game can rebuild from its own durable state (engine_runtime_entity_set_reconstructible). World saves
// and region captures leave the entity's GeneratedSurface and GeneratedCollider out; after a load, `ready` is false until
// the game installs both again (the session asks it with on_geometry_needed).
struct ReconstructibleGeometry { bool ready = false; };

// One chunk of the editor's authored terrain (Source/Terrain). The chunk's surface and collider are ordinary GeneratedSurface and
// GeneratedCollider; this records what produced them, for the debug views and diagnostics. It marks the entity as editor tooling
// state: scene saves skip it, and the terrain tool recreates the entity from its own volume.
struct TerrainChunk {
    int x = 0, y = 0, z = 0;
    int level = 0;                      // level of detail this mesh was built at (0 = finest)
    int skirtFaces = 0;                 // faces that carry a seam flange (bits -x +x -y +y -z +z)
    std::uint32_t surfaceTriangles = 0, flangeTriangles = 0, collisionTriangles = 0;
};

} // namespace ce::scene
