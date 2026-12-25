#include "Character/Garments.h"

#include <cmath>
#include <array>
#include <cstdint>
#include <algorithm>
#include <unordered_map>

namespace ce::character
{
namespace
{
juce::StringArray Names(const juce::var& value)
{
    juce::StringArray names;
    if (const auto* list = value.getArray())
        for (const auto& entry : *list)
            if (entry.toString().trim().isNotEmpty()) names.add(entry.toString().trim());
    return names;
}

std::vector<bool> Matching(const juce::StringArray& jointNames, const juce::StringArray& fragments)
{
    std::vector<bool> match(static_cast<std::size_t>(jointNames.size()), false);
    for (int i = 0; i < jointNames.size(); ++i)
        for (const auto& fragment : fragments)
            if (jointNames[i].containsIgnoreCase(fragment)) { match[static_cast<std::size_t>(i)] = true; break; }
    return match;
}

float WeightOn(const Vertex& vertex, const std::vector<bool>& joints)
{
    float sum = 0.0f;
    for (int k = 0; k < 4; ++k) {
        const auto index = static_cast<long>(std::lround(vertex.boneIndices[k]));
        if (vertex.boneWeights[k] > 0.0f && index >= 0 && static_cast<std::size_t>(index) < joints.size() && joints[static_cast<std::size_t>(index)])
            sum += vertex.boneWeights[k];
    }
    return sum;
}
} // namespace

bool ParseGarmentLayer(const juce::var& json, GarmentLayer& layer, juce::String& error)
{
    if (!json.isObject()) { error = "a garment layer is an object"; return false; }
    layer.source = json.getProperty("source", {}).toString().trim();
    layer.joints = Names(json.getProperty("joints", {}));
    layer.exclude = Names(json.getProperty("exclude", {}));
    const auto number = [&](const char* key, float fallback) {
        const auto value = json.getProperty(key, {});
        return value.isVoid() ? fallback : static_cast<float>(static_cast<double>(value));
    };
    layer.minWeight = number("minWeight", 0.5f);
    layer.offset = number("offset", 0.004f);
    layer.uvScale = number("uvScale", 1.0f);
    layer.material = json.getProperty("material", {}).toString().trim();
    layer.proxy = json.getProperty("proxy", {});
    if (layer.source.isEmpty() || (layer.joints.isEmpty() && !layer.proxy.isObject() && !layer.proxy.isString())) { error = "a garment layer names its source part and joints"; return false; }
    if (!(layer.minWeight > 0.0f && layer.minWeight <= 1.0f)) { error = "garment minWeight is above 0 and at most 1"; return false; }
    if (!(layer.offset >= 0.0f && layer.offset <= 0.1f)) { error = "garment offset is 0 to 0.1 m"; return false; }
    if (!(layer.uvScale > 0.0f && layer.uvScale <= 1000.0f)) { error = "garment uvScale is above 0 and at most 1000"; return false; }
    return true;
}

bool ParseGarment(const juce::var& json, std::vector<GarmentLayer>& layers, juce::String& error)
{
    layers.clear();
    const auto* list = json.getProperty("layers", {}).getArray();
    if (!json.isObject() || list == nullptr || list->isEmpty() || list->size() > 8) {
        error = "a garment is {\"layers\": [1 to 8 layers]}";
        return false;
    }
    for (const auto& entry : *list) {
        GarmentLayer layer;
        if (!ParseGarmentLayer(entry, layer, error)) return false;
        layers.push_back(std::move(layer));
    }
    return true;
}

bool BuildGarmentSurface(const std::vector<Vertex>& sourceVertices, const std::vector<unsigned int>& sourceIndices,
                         const juce::StringArray& jointNames, const GarmentLayer& layer, float unitsPerMeter,
                         std::vector<Vertex>& vertices, std::vector<unsigned int>& indices)
{
    vertices.clear();
    indices.clear();
    const auto take = Matching(jointNames, layer.joints);
    const auto leave = Matching(jointNames, layer.exclude);
    std::vector<char> covered(sourceVertices.size(), 0);
    for (std::size_t i = 0; i < sourceVertices.size(); ++i)
        covered[i] = WeightOn(sourceVertices[i], take) - WeightOn(sourceVertices[i], leave) >= layer.minWeight - 1.0e-4f ? 1 : 0;

    const float push = layer.offset * unitsPerMeter;
    // A UV seam splits one point of the surface into several vertices, each with its own normal; pushing each along its
    // own would open a crack along the seam. Every copy of a point moves along the point's average normal instead.
    const float cell = std::max(1.0e-5f, 1.0e-4f * unitsPerMeter);   // 0.1 mm
    const auto key = [cell](const Vertex& v) {
        const auto q = [cell](float x) { return static_cast<std::int64_t>(std::llround(x / cell)) & 0x1fffff; };
        return (q(v.position[0]) << 42) | (q(v.position[1]) << 21) | q(v.position[2]);
    };
    std::unordered_map<std::int64_t, std::array<float, 3>> pointNormal;
    for (std::size_t i = 0; i < sourceVertices.size(); ++i) {
        if (!covered[i]) continue;
        const auto& v = sourceVertices[i];
        const float length = std::sqrt(v.normal[0] * v.normal[0] + v.normal[1] * v.normal[1] + v.normal[2] * v.normal[2]);
        if (length <= 1.0e-6f) continue;
        auto& sum = pointNormal[key(v)];
        for (int k = 0; k < 3; ++k) sum[k] += v.normal[k] / length;
    }
    std::unordered_map<unsigned int, unsigned int> remap;
    const auto add = [&](unsigned int source) {
        const auto found = remap.find(source);
        if (found != remap.end()) return found->second;
        auto vertex = sourceVertices[source];
        if (const auto point = pointNormal.find(key(vertex)); point != pointNormal.end()) {
            const auto& n = point->second;
            const float length = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
            if (length > 1.0e-6f)
                for (int k = 0; k < 3; ++k) vertex.position[k] += n[k] / length * push;
        }
        vertex.uv[0] *= layer.uvScale;
        vertex.uv[1] *= layer.uvScale;
        const auto index = static_cast<unsigned int>(vertices.size());
        vertices.push_back(vertex);
        remap.emplace(source, index);
        return index;
    };
    for (std::size_t t = 0; t + 2 < sourceIndices.size(); t += 3) {
        const unsigned int a = sourceIndices[t], b = sourceIndices[t + 1], c = sourceIndices[t + 2];
        if (a >= sourceVertices.size() || b >= sourceVertices.size() || c >= sourceVertices.size()) continue;
        if (!covered[a] || !covered[b] || !covered[c]) continue;
        indices.push_back(add(a));
        indices.push_back(add(b));
        indices.push_back(add(c));
    }
    return !indices.empty();
}
} // namespace ce::character
