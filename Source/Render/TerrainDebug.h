#pragma once

#include <vector>

namespace ce::render
{
// How terrain chunks are drawn for inspection. The viewport draws terrain (any entity carrying scene::TerrainChunk) through a
// dedicated debug program when the view is not Shaded; everything else keeps its normal materials.
//   Shaded      the project's material, as the game will show it
//   Wireframe   the visible triangles, edges only, coloured by level of detail
//   Normals     surface normals as colour
//   Materials   the per-vertex geological material blend, one palette colour per layer id 0..7
//   Chunks      one colour per chunk, so chunk boundaries and chunk meshes are visible
//   LevelOfDetail  one colour per level (green finest, then yellow, orange, red, purple)
//   Collision   the surface dimmed, with the collision geometry drawn over it (the triangles handed to physics)
enum class TerrainDebugMode : int { shaded = 0, wireframe, normals, materials, chunks, levelOfDetail, collision };

struct TerrainDebugLine
{
    float a[3], b[3];
    float rgb[3];
};

struct TerrainDebugState
{
    TerrainDebugMode mode = TerrainDebugMode::shaded;
    bool collisionOverlay = false;        // draw collision geometry over any view
    std::vector<TerrainDebugLine> lines;  // overlays in world space: chunk bounds, the brush cursor
};
} // namespace ce::render
