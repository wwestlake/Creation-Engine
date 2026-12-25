#include "Character/ClothingFit.h"

#include <cmath>

namespace ce::character
{
namespace
{
bool ValidVertex(const ProxyVertex& v, std::size_t count)
{
    float sum = 0.0f;
    for (int i = 0; i < 3; ++i) {
        if (v.body[i] >= count || !std::isfinite(v.weight[i]) || !std::isfinite(v.offset[i])) return false;
        sum += v.weight[i];
    }
    return std::abs(sum - 1.0f) <= 1e-3f;
}
} // namespace

std::size_t ValidateProxy(const ClothingProxy& proxy, std::size_t bodyVertexCount)
{
    std::size_t bad = 0;
    for (const auto& v : proxy.vertices)
        if (!ValidVertex(v, bodyVertexCount)) ++bad;
    for (const auto& d : proxy.scale)
        if (d.a >= bodyVertexCount || d.b >= bodyVertexCount || d.axis < 0 || d.axis > 2) ++bad;
    return bad;
}

std::array<float, 3> ProxyScale(const ClothingProxy& proxy, const float* rest, const float* morphed, std::size_t bodyVertexCount)
{
    std::array<float, 3> scale{ 1.0f, 1.0f, 1.0f };
    for (int k = 0; k < 3; ++k) {
        const auto& d = proxy.scale[std::size_t(k)];
        if (d.a == d.b || d.a >= bodyVertexCount || d.b >= bodyVertexCount || d.axis < 0 || d.axis > 2) continue;
        const float before = std::abs(rest[std::size_t(d.a) * 3 + d.axis] - rest[std::size_t(d.b) * 3 + d.axis]);
        const float after = std::abs(morphed[std::size_t(d.a) * 3 + d.axis] - morphed[std::size_t(d.b) * 3 + d.axis]);
        if (before > 1e-3f && std::isfinite(after)) scale[std::size_t(k)] = after / before;
    }
    return scale;
}

std::vector<float> FitProxy(const ClothingProxy& proxy, const float* rest, const float* morphed, std::size_t bodyVertexCount, std::size_t* skipped)
{
    std::vector<float> out(proxy.vertices.size() * 3, 0.0f);
    const auto scale = ProxyScale(proxy, rest, morphed, bodyVertexCount);
    std::size_t bad = 0;
    for (std::size_t i = 0; i < proxy.vertices.size(); ++i) {
        const auto& v = proxy.vertices[i];
        if (!ValidVertex(v, bodyVertexCount)) { ++bad; continue; }
        for (int k = 0; k < 3; ++k) {
            float value = 0.0f;
            for (int j = 0; j < 3; ++j) value += v.weight[j] * morphed[std::size_t(v.body[j]) * 3 + k];
            out[i * 3 + k] = value + v.offset[k] * scale[std::size_t(k)];
        }
    }
    if (skipped != nullptr) *skipped = bad;
    return out;
}
} // namespace ce::character
