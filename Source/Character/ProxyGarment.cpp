#include "Character/ProxyGarment.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>

namespace ce::character
{
void RecomputeNormals(std::vector<Vertex>& vertices, const std::vector<unsigned int>& indices)
{
    std::vector<float> sum(vertices.size() * 3, 0.0f);
    for (std::size_t i = 0; i + 2 < indices.size(); i += 3) {
        const auto a = indices[i], b = indices[i + 1], c = indices[i + 2];
        if (a >= vertices.size() || b >= vertices.size() || c >= vertices.size()) continue;
        const float* p = vertices[a].position;
        const float* q = vertices[b].position;
        const float* r = vertices[c].position;
        const float u[3] = { q[0] - p[0], q[1] - p[1], q[2] - p[2] }, v[3] = { r[0] - p[0], r[1] - p[1], r[2] - p[2] };
        const float n[3] = { u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0] };
        for (const auto corner : { a, b, c })
            for (int k = 0; k < 3; ++k) sum[std::size_t(corner) * 3 + k] += n[k];
    }
    for (std::size_t i = 0; i < vertices.size(); ++i) {
        const float x = sum[i * 3], y = sum[i * 3 + 1], z = sum[i * 3 + 2];
        const float length = std::sqrt(x * x + y * y + z * z);
        if (length < 1e-12f) continue; // keep the authored normal of a degenerate vertex
        vertices[i].normal[0] = x / length;
        vertices[i].normal[1] = y / length;
        vertices[i].normal[2] = z / length;
    }
}

void RecomputeNormalsWelded(std::vector<Vertex>& vertices, const std::vector<unsigned int>& indices)
{
    RecomputeNormals(vertices, indices);
    std::map<std::array<long long, 3>, std::array<float, 3>> sums;
    const auto cell = [](const Vertex& v) {
        return std::array<long long, 3>{ std::llround(v.position[0] * 1e5), std::llround(v.position[1] * 1e5), std::llround(v.position[2] * 1e5) };
    };
    for (const auto& vertex : vertices) {
        auto& sum = sums[cell(vertex)];
        for (int k = 0; k < 3; ++k) sum[k] += vertex.normal[k];
    }
    for (auto& vertex : vertices) {
        const auto& sum = sums[cell(vertex)];
        const float length = std::sqrt(sum[0] * sum[0] + sum[1] * sum[1] + sum[2] * sum[2]);
        if (length < 1e-12f) continue;
        for (int k = 0; k < 3; ++k) vertex.normal[k] = sum[k] / length;
    }
}

bool BuildProxyGarmentSurface(const ProxyGarmentDocument& garment, const std::vector<Vertex>& rest, const std::vector<Vertex>& morphed,
                              float uvScale, std::vector<Vertex>& vertices, std::vector<unsigned int>& indices, juce::String& error)
{
    if (rest.size() != morphed.size() || rest.empty()) { error = "proxy garment: the body has no vertices"; return false; }
    std::vector<float> restPositions(rest.size() * 3), morphedPositions(morphed.size() * 3);
    for (std::size_t i = 0; i < rest.size(); ++i)
        for (int k = 0; k < 3; ++k) { restPositions[i * 3 + k] = rest[i].position[k]; morphedPositions[i * 3 + k] = morphed[i].position[k]; }
    if (const auto bad = ValidateProxy(garment.proxy, rest.size()); bad != 0) {
        error = "proxy garment: " + juce::String(static_cast<int>(bad)) + " binding(s) do not fit the body (" + juce::String(static_cast<int>(rest.size())) + " vertices)";
        return false;
    }
    std::size_t skipped = 0;
    const auto fitted = FitProxy(garment.proxy, restPositions.data(), morphedPositions.data(), rest.size(), &skipped);
    if (skipped != 0) { error = "proxy garment: bindings skipped"; return false; }

    vertices.assign(garment.proxy.vertices.size(), Vertex{});
    for (std::size_t i = 0; i < vertices.size(); ++i) {
        auto& out = vertices[i];
        for (int k = 0; k < 3; ++k) {
            out.position[k] = fitted[i * 3 + k];
            out.normal[k] = garment.normal.size() >= (i + 1) * 3 ? garment.normal[i * 3 + k] : 0.0f;
        }
        if (garment.uv.size() >= (i + 1) * 2) { out.uv[0] = garment.uv[i * 2] * uvScale; out.uv[1] = garment.uv[i * 2 + 1] * uvScale; }
        // Bone influences: each bound body vertex's, scaled by its binding weight, merged by joint, the four strongest kept.
        struct Influence { int joint; float weight; };
        Influence influences[12];
        int count = 0;
        const auto& binding = garment.proxy.vertices[i];
        for (int b = 0; b < 3; ++b) {
            const auto& body = rest[binding.body[std::size_t(b)]];
            for (int k = 0; k < 4; ++k) {
                const float weight = body.boneWeights[k] * binding.weight[std::size_t(b)];
                if (weight <= 0.0f) continue;
                const int joint = static_cast<int>(std::lround(body.boneIndices[k]));
                bool merged = false;
                for (int n = 0; n < count; ++n)
                    if (influences[n].joint == joint) { influences[n].weight += weight; merged = true; break; }
                if (!merged && count < 12) influences[count++] = { joint, weight };
            }
        }
        std::sort(influences, influences + count, [](const Influence& a, const Influence& b) { return a.weight > b.weight; });
        float total = 0.0f;
        const int kept = std::min(count, 4);
        for (int n = 0; n < kept; ++n) total += influences[n].weight;
        for (int n = 0; n < kept && total > 0.0f; ++n) {
            out.boneIndices[n] = static_cast<float>(influences[n].joint);
            out.boneWeights[n] = influences[n].weight / total;
        }
    }
    indices = garment.indices;
    RecomputeNormals(vertices, indices);
    return true;
}
} // namespace ce::character
