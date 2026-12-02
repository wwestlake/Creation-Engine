#pragma once

#include "engine/terrain_volume.h"
#include "engine/world.h"

#include <cstddef>
#include <string>

namespace ce::terrain
{
// Bakes an authored terrain into scene content: one entity per chunk of the volume (named "Terrain chunk x y z", instance id
// `terrain-x-y-z`, placed at the chunk's origin) carrying the chunk's surface and static collision as ordinary
// GeneratedSurface and GeneratedCollider, meshed at the finest level (no seam flanges: every chunk is the same level). Chunks
// with no ground still get an entity, with no geometry, so an authoritative edit that raises ground into one has an entity to
// fill (the Server rebuilds a chunk by its instance id). A scene with these entities loads, plays and replicates like any other:
// the Editor, the Player and the Server need nothing but the scene. The volume itself stays a project asset; scripts load it by
// name (engine_terrain_load) to edit what was baked.
struct BakeResult
{
    std::size_t chunks = 0;            // entities created
    std::size_t meshedChunks = 0;      // of which carry ground
    std::size_t surfaceTriangles = 0;
    std::size_t collisionTriangles = 0;
    double millis = 0.0;
};

// Replaces any terrain already baked into `world`. Returns false and sets `error` when a chunk cannot be meshed or cooked.
[[nodiscard]] bool BakeTerrain(const engine::TerrainVolume& volume, const std::string& material, engine::World& world, BakeResult& result,
                               std::string& error);

// Removes the entities a previous bake created; returns how many.
std::size_t RemoveBakedTerrain(engine::World& world);

// The chunk coordinates in a baked entity's instance id, or false when it is not one.
[[nodiscard]] bool ParseBakedChunkId(const std::string& id, engine::TerrainChunkCoord& coord);
} // namespace ce::terrain
