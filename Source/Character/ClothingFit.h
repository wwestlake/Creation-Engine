#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

// Clothing proxy fitting (docs/PLAYER_BODY.md §4b): a garment authored against the rest body is re-evaluated from the
// morphed body, so it follows the shape instead of being scaled as a rigid object. Each garment vertex is bound to
// three body vertices with barycentric weights plus an offset (the garment's standoff from the skin):
//   c = w0 * B[v0] + w1 * B[v1] + w2 * B[v2] + offset * scale
// `scale` is the per-axis ratio of morphed to rest body size, measured on caller-named vertex pairs, so a standoff grows
// with a larger body instead of sinking into it. Generic: no mesh, species or game knowledge. The result is rest geometry
// to be skinned against the same adapted skeleton as the body (docs/PLAYER_BODY.md §4).
namespace ce::character
{
struct ProxyVertex
{
    std::array<std::uint32_t, 3> body{};   // body vertices
    std::array<float, 3> weight{ 1, 0, 0 }; // barycentric, sum 1
    std::array<float, 3> offset{};          // standoff in rest-body units
};

// One measured dimension: the distance along `axis` (0 x, 1 y, 2 z) between two body vertices.
struct ProxyScaleDimension
{
    std::uint32_t a = 0, b = 0;
    int axis = 0;
};

struct ClothingProxy
{
    std::vector<ProxyVertex> vertices;
    std::array<ProxyScaleDimension, 3> scale{ { { 0, 0, 0 }, { 0, 0, 1 }, { 0, 0, 2 } } }; // x, y, z; a == b: scale 1
};

// A proxy is valid when every body index is below `bodyVertexCount`, weights are finite and sum to 1 (+-1e-3), and its
// scale dimensions name existing vertices. Returns the number of invalid vertices (0 = valid).
[[nodiscard]] std::size_t ValidateProxy(const ClothingProxy& proxy, std::size_t bodyVertexCount);

// Per-axis morphed/rest size ratio from the proxy's scale dimensions; an axis whose rest size is under a millimetre, or
// whose dimension is unset, is 1.
[[nodiscard]] std::array<float, 3> ProxyScale(const ClothingProxy& proxy, const float* rest, const float* morphed, std::size_t bodyVertexCount);

// Fitted garment vertices (proxy.vertices.size() * 3 floats). A vertex with an invalid binding is left at the origin
// and counted in `skipped` (when not null).
[[nodiscard]] std::vector<float> FitProxy(const ClothingProxy& proxy, const float* rest, const float* morphed, std::size_t bodyVertexCount,
                                          std::size_t* skipped = nullptr);
} // namespace ce::character
