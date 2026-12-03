#include "Scene/GeometryDocument.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>

using namespace ce::scene;

namespace {
void Expect(bool condition, const char* message)
{
    if (!condition) { std::fprintf(stderr, "GeometryCodecSmoke failure: %s\n", message); std::exit(1); }
}

// A lattice of 24 x 24 quads over a gentle hill, with a blend of material layers like a geological terrain chunk.
GeometryData Hill()
{
    constexpr int n = 25;
    GeometryData data;
    data.material = "M_Terrain";
    for (int z = 0; z < n; ++z)
        for (int x = 0; x < n; ++x) {
            ce::Vertex v{};
            const float fx = static_cast<float>(x) * 1.37f, fz = static_cast<float>(z) * 1.37f;
            const float h = 3.0f * std::sin(fx * 0.2f) * std::cos(fz * 0.17f);
            v.position[0] = fx; v.position[1] = h; v.position[2] = fz;
            const float dx = -0.6f * std::cos(fx * 0.2f) * std::cos(fz * 0.17f), dz = 0.51f * std::sin(fx * 0.2f) * std::sin(fz * 0.17f);
            const float l = std::sqrt(dx * dx + 1.0f + dz * dz);
            v.normal[0] = dx / l; v.normal[1] = 1.0f / l; v.normal[2] = dz / l;
            v.uv[0] = fx * 0.5f; v.uv[1] = fz * 0.5f;
            const float w = 0.2f + 0.6f * static_cast<float>(x) / n;
            v.materialIds[0] = 1; v.materialIds[1] = 3; v.materialWeights[0] = w; v.materialWeights[1] = 1.0f - w;
            data.vertices.push_back(v);
        }
    for (int z = 0; z + 1 < n; ++z)
        for (int x = 0; x + 1 < n; ++x) {
            const std::uint32_t a = static_cast<std::uint32_t>(z * n + x), b = a + 1, c = a + n, d = c + 1;
            for (auto i : {a, c, b, b, c, d}) data.indices.push_back(i);
        }
    return data;
}
} // namespace

int main()
{
    const auto source = Hill();
    juce::String error;
    const auto exact = WriteGeometry("GeneratedSurface", source);
    const auto compact = WriteGeometry("GeneratedSurface", source, GeometryEncoding::compact);
    const auto exactSize = exact.getProperty("bytes").toString().length(), compactSize = compact.getProperty("bytes").toString().length();
    std::printf("exact %d chars, compact %d chars (%.2fx smaller)\n", exactSize, compactSize, static_cast<double>(exactSize) / compactSize);
    Expect(compactSize * 2 < exactSize, "compact form must be less than half the exact size");

    const auto roundtrip = ReadGeometry(exact, error);
    Expect(roundtrip && roundtrip->vertices.size() == source.vertices.size(), "exact round trip");
    const auto small = ReadGeometry(compact, error);
    Expect(small != nullptr, error.toRawUTF8());
    Expect(small->vertices.size() == source.vertices.size() && small->indices == source.indices && small->material == source.material,
           "compact keeps counts, indices and the material reference");
    for (std::size_t i = 0; i < source.vertices.size(); ++i) {
        const auto& a = source.vertices[i];
        const auto& b = small->vertices[i];
        for (int k = 0; k < 3; ++k) Expect(a.position[k] == b.position[k], "positions are exact");
        for (int k = 0; k < 2; ++k) Expect(a.uv[k] == b.uv[k], "uvs are exact");
        const float dot = a.normal[0] * b.normal[0] + a.normal[1] * b.normal[1] + a.normal[2] * b.normal[2];
        Expect(dot > 0.99999f, "normals stay within a small fraction of a degree");
        float total = 0.0f;
        for (int k = 0; k < 4; ++k) {
            Expect(a.materialIds[k] == b.materialIds[k], "material ids are exact");
            Expect(std::abs(a.materialWeights[k] - b.materialWeights[k]) <= 1.0f / 255.0f, "weights within one byte step");
            total += b.materialWeights[k];
        }
        Expect(std::abs(total - 1.0f) < 1.0e-5f, "decoded weights still sum to one");
    }

    // A corrupt or truncated compact payload is refused, not trusted.
    auto damaged = compact.createCopy();
    damaged.setProperty("bytes", compact.getProperty("bytes").toString().substring(0, compactSize / 2), nullptr);
    Expect(ReadGeometry(damaged, error) == nullptr, "a truncated compact payload must be refused");
    std::printf("GeometryCodecSmoke passed.\n");
    return 0;
}
