#pragma once

#include "Physics/PhysicsWorld.h"
#include "Scene/GeneratedGeometry.h"
#include "engine/scalar_field_mesher.h"

#include <string>

namespace ce::scene
{
// A meshed field chunk as the runtime and the editor install it: the visible surface (with any level-of-detail flanges), the
// collision geometry (the surface alone, never the flanges) and the cooked collision shape. Pure and thread-safe, so a worker
// runs it. Shared by the authoritative field path (engine_field_mesh) and the editor's terrain tools, so both build exactly the
// same geometry from the same chunk.
struct FieldGeometry
{
    bool empty = true;                                   // the chunk has no surface
    Geometry surface;
    Geometry collision;
    physics::PhysicsWorld::CookedCollisionPtr cooked;
    std::size_t vertices = 0;
    std::size_t surfaceTriangles = 0;                    // the ground itself
    std::size_t flangeTriangles = 0;                     // level-of-detail seam geometry, in `surface` only
    double meshMicros = 0.0, cookMicros = 0.0;
};

// Throws std::runtime_error with a sentence for an invalid chunk, geometry or cook failure.
[[nodiscard]] FieldGeometry BuildFieldGeometry(const engine::FieldChunk& chunk, const std::string& material);
} // namespace ce::scene
