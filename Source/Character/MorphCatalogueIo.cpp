#include "Character/MorphCatalogueIo.h"

#include <cmath>

namespace ce::character
{
namespace
{
bool Numbers(const juce::var& value, std::size_t count, std::vector<float>& out, std::size_t maximum)
{
    const auto* array = value.getArray();
    if (array == nullptr || (count != 0 && array->size() != static_cast<int>(count))) return false;
    if (static_cast<std::size_t>(array->size()) > maximum) return false;
    out.clear();
    out.reserve(static_cast<std::size_t>(array->size()));
    for (const auto& item : *array) {
        if (!(item.isDouble() || item.isInt() || item.isInt64())) return false;
        const auto number = static_cast<double>(item);
        if (!std::isfinite(number)) return false;
        out.push_back(static_cast<float>(number));
    }
    return true;
}

bool Indices(const juce::var& value, std::vector<std::uint32_t>& out, std::size_t maximum)
{
    const auto* array = value.getArray();
    if (array == nullptr || static_cast<std::size_t>(array->size()) > maximum) return false;
    out.clear();
    out.reserve(static_cast<std::size_t>(array->size()));
    for (const auto& item : *array) {
        if (!(item.isInt() || item.isInt64())) return false;
        const auto number = static_cast<juce::int64>(item);
        if (number < 0 || number >= static_cast<juce::int64>(kMaximumCatalogueVertices)) return false;
        out.push_back(static_cast<std::uint32_t>(number));
    }
    return true;
}
} // namespace

bool ParseMorphCatalogue(const juce::var& json, MorphCatalogue& out, juce::String& error)
{
    if (!json.isObject()) { error = "morph catalogue: not an object"; return false; }
    out.SetPart(json.getProperty("part", "").toString().toStdString());
    if (out.Part().empty()) { error = "morph catalogue: no \"part\""; return false; }
    const auto* targets = json.getProperty("targets", {}).getArray();
    const auto* modifiers = json.getProperty("modifiers", {}).getArray();
    if (targets == nullptr || modifiers == nullptr) { error = "morph catalogue: \"targets\" and \"modifiers\" must be arrays"; return false; }
    for (const auto& item : *targets) {
        MorphTarget target;
        target.id = item.getProperty("id", "").toString().toStdString();
        if (!Indices(item.getProperty("index", {}), target.index, kMaximumCatalogueVertices)
            || !Numbers(item.getProperty("delta", {}), 0, target.delta, kMaximumCatalogueVertices * 3)) {
            error = "morph catalogue: target \"" + juce::String(target.id) + "\" has bad index or delta arrays";
            return false;
        }
        if (!out.AddTarget(std::move(target))) { error = "morph catalogue: target \"" + item.getProperty("id", "").toString() + "\" refused"; return false; }
    }
    for (const auto& item : *modifiers) {
        MorphModifier modifier;
        modifier.id = item.getProperty("id", "").toString().toStdString();
        modifier.minimum = static_cast<float>(item.getProperty("min", 0.0));
        modifier.neutral = static_cast<float>(item.getProperty("neutral", 0.0));
        modifier.maximum = static_cast<float>(item.getProperty("max", 1.0));
        modifier.positive = item.getProperty("positive", "").toString().toStdString();
        modifier.negative = item.getProperty("negative", "").toString().toStdString();
        if (!out.AddModifier(std::move(modifier))) { error = "morph catalogue: modifier \"" + item.getProperty("id", "").toString() + "\" refused"; return false; }
    }
    if (const auto* landmarks = json.getProperty("landmarks", {}).getArray())
        for (const auto& item : *landmarks) {
            MorphLandmark landmark;
            landmark.joint = item.getProperty("joint", "").toString().toStdString();
            if (!Indices(item.getProperty("vertices", {}), landmark.vertices, 4096) || !out.AddLandmark(std::move(landmark))) {
                error = "morph catalogue: landmark \"" + item.getProperty("joint", "").toString() + "\" refused";
                return false;
            }
        }
    return true;
}

bool ParseProxyGarment(const juce::var& json, ProxyGarmentDocument& out, juce::String& error)
{
    if (!json.isObject()) { error = "proxy garment: not an object"; return false; }
    out = {};
    out.body = json.getProperty("body", "").toString();
    if (out.body.isEmpty()) { error = "proxy garment: no \"body\""; return false; }
    const auto* vertices = json.getProperty("vertices", {}).getArray();
    if (vertices == nullptr || vertices->isEmpty() || static_cast<std::size_t>(vertices->size()) > kMaximumCatalogueVertices) {
        error = "proxy garment: \"vertices\" must be a non-empty array";
        return false;
    }
    std::vector<float> a;
    for (const auto& item : *vertices) {
        ProxyVertex vertex;
        std::vector<std::uint32_t> bind;
        if (!Indices(item.getProperty("bind", {}), bind, 3) || bind.size() != 3) { error = "proxy garment: a vertex has no three-vertex \"bind\""; return false; }
        for (int i = 0; i < 3; ++i) vertex.body[std::size_t(i)] = bind[std::size_t(i)];
        if (!Numbers(item.getProperty("weights", {}), 3, a, 3)) { error = "proxy garment: a vertex has bad \"weights\""; return false; }
        for (int i = 0; i < 3; ++i) vertex.weight[std::size_t(i)] = a[std::size_t(i)];
        if (!Numbers(item.getProperty("offset", {}), 3, a, 3)) a = { 0, 0, 0 };
        for (int i = 0; i < 3; ++i) vertex.offset[std::size_t(i)] = a[std::size_t(i)];
        out.proxy.vertices.push_back(vertex);
        for (const char* key : { "position", "normal", "uv" }) {
            const std::size_t n = juce::String(key) == "uv" ? 2 : 3;
            if (!Numbers(item.getProperty(key, {}), n, a, n)) a.assign(n, 0.0f);
            auto& target = juce::String(key) == "position" ? out.position : juce::String(key) == "normal" ? out.normal : out.uv;
            target.insert(target.end(), a.begin(), a.end());
        }
    }
    std::vector<std::uint32_t> triangles;
    if (!Indices(json.getProperty("indices", {}), triangles, kMaximumCatalogueVertices * 3) || triangles.empty() || triangles.size() % 3 != 0) {
        error = "proxy garment: \"indices\" must be a non-empty array of triangles";
        return false;
    }
    for (const auto index : triangles)
        if (index >= out.proxy.vertices.size()) { error = "proxy garment: an index is beyond the vertices"; return false; }
    out.indices.assign(triangles.begin(), triangles.end());
    if (const auto* scale = json.getProperty("scale", {}).getArray())
        for (int i = 0; i < 3 && i < scale->size(); ++i) {
            std::vector<float> values;
            if (!Numbers((*scale)[i], 3, values, 3)) { error = "proxy garment: bad \"scale\" entry"; return false; }
            out.proxy.scale[std::size_t(i)] = { static_cast<std::uint32_t>(values[0]), static_cast<std::uint32_t>(values[1]), static_cast<int>(values[2]) };
        }
    return true;
}
} // namespace ce::character
