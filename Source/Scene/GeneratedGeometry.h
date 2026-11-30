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

} // namespace ce::scene
