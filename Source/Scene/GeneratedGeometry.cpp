#include "GeometryDocument.h"

#include <algorithm>
#include <cmath>

namespace ce::scene
{
namespace
{
bool Attribute(float value)
{
    return std::isfinite(value) && std::abs(value) <= 1000000.0f;
}
} // namespace

Geometry ValidateGeometry(GeometryData input, juce::String& error)
{
    if (input.vertices.size() < 3 || input.vertices.size() > maximumGeneratedVertices
        || input.indices.empty() || input.indices.size() > maximumGeneratedIndices || input.indices.size() % 3 != 0
        || input.material.size() > 256) {
        error = "Geometry count, triangle list or material reference is invalid.";
        return {};
    }

    const auto& first = input.vertices.front().position;
    input.minimum = input.maximum = {first[0], first[1], first[2]};
    for (const auto& vertex : input.vertices) {
        if (!std::all_of(std::begin(vertex.position), std::end(vertex.position), Attribute)
            || !std::all_of(std::begin(vertex.normal), std::end(vertex.normal), Attribute)
            || !std::all_of(std::begin(vertex.uv), std::end(vertex.uv), Attribute)) {
            error = "Geometry contains a non-finite or out-of-range attribute.";
            return {};
        }
        float weightTotal = 0.0f;
        for (int slot = 0; slot < 4; ++slot) {
            const float id = vertex.materialIds[slot], weight = vertex.materialWeights[slot];
            if (!std::isfinite(id) || id < 0.0f || id >= static_cast<float>(maximumMaterialLayers) || id != std::floor(id)
                || !std::isfinite(weight) || weight < 0.0f || weight > 1.0f) {
                error = "Geometry contains an invalid material id or weight.";
                return {};
            }
            weightTotal += weight;
        }
        if (weightTotal != 0.0f && std::abs(weightTotal - 1.0f) > 0.01f) {
            error = "Geometry material weights must sum to 1.";
            return {};
        }
        input.minimum.x = std::min(input.minimum.x, vertex.position[0]);
        input.minimum.y = std::min(input.minimum.y, vertex.position[1]);
        input.minimum.z = std::min(input.minimum.z, vertex.position[2]);
        input.maximum.x = std::max(input.maximum.x, vertex.position[0]);
        input.maximum.y = std::max(input.maximum.y, vertex.position[1]);
        input.maximum.z = std::max(input.maximum.z, vertex.position[2]);
    }
    for (std::size_t i = 0; i < input.indices.size(); i += 3) {
        const auto a = input.indices[i], b = input.indices[i + 1], c = input.indices[i + 2];
        if (a >= input.vertices.size() || b >= input.vertices.size() || c >= input.vertices.size()
            || a == b || a == c || b == c) {
            error = "Geometry contains an invalid triangle index.";
            return {};
        }
        const auto& p = input.vertices[a].position;
        const auto& q = input.vertices[b].position;
        const auto& r = input.vertices[c].position;
        const double ux = q[0] - p[0], uy = q[1] - p[1], uz = q[2] - p[2];
        const double vx = r[0] - p[0], vy = r[1] - p[1], vz = r[2] - p[2];
        const double x = uy * vz - uz * vy, y = uz * vx - ux * vz, z = ux * vy - uy * vx;
        if (x * x + y * y + z * z < 1.0e-16) {
            error = "Geometry contains a degenerate triangle.";
            return {};
        }
    }
    return std::make_shared<const GeometryData>(std::move(input));
}

juce::ValueTree WriteGeometry(const juce::Identifier& tag, const GeometryData& data)
{
    juce::MemoryOutputStream bytes;
    bytes.writeInt(static_cast<int>(data.vertices.size()));
    bytes.writeInt(static_cast<int>(data.indices.size()));
    for (const auto& vertex : data.vertices) {
        for (auto value : vertex.position) bytes.writeFloat(value);
        for (auto value : vertex.normal) bytes.writeFloat(value);
        for (auto value : vertex.uv) bytes.writeFloat(value);
        for (auto value : vertex.materialIds) bytes.writeFloat(value);
        for (auto value : vertex.materialWeights) bytes.writeFloat(value);
    }
    for (auto index : data.indices) bytes.writeInt(static_cast<int>(index));
    juce::ValueTree descriptor(tag);
    descriptor.setProperty("version", 2, nullptr);
    descriptor.setProperty("material", juce::String(data.material), nullptr);
    descriptor.setProperty("bytes", juce::Base64::toBase64(bytes.getData(), bytes.getDataSize()), nullptr);
    return descriptor;
}

Geometry ReadGeometry(const juce::ValueTree& state, juce::String& error)
{
    const auto wire = state.getProperty("bytes").toString();
    constexpr auto maximumBytes = 8 + maximumGeneratedVertices * 64 + maximumGeneratedIndices * 4;
    if (static_cast<int>(state.getProperty("version", 0)) != 2 || wire.isEmpty()
        || wire.getNumBytesAsUTF8() > ((maximumBytes + 2) / 3) * 4) {
        error = "Invalid generated geometry payload.";
        return {};
    }

    juce::MemoryOutputStream data;
    if (!juce::Base64::convertFromBase64(data, wire) || data.getDataSize() < 8) {
        error = "Invalid generated geometry encoding.";
        return {};
    }
    juce::MemoryInputStream bytes(data.getData(), data.getDataSize(), false);
    const auto vertexCount = static_cast<std::size_t>(bytes.readInt());
    const auto indexCount = static_cast<std::size_t>(bytes.readInt());
    if (vertexCount > maximumGeneratedVertices || indexCount > maximumGeneratedIndices
        || data.getDataSize() != 8 + vertexCount * 64 + indexCount * 4) {
        error = "Inconsistent generated geometry length.";
        return {};
    }

    GeometryData input;
    input.vertices.resize(vertexCount);
    input.indices.resize(indexCount);
    input.material = state.getProperty("material").toString().toStdString();
    for (auto& vertex : input.vertices) {
        for (auto& value : vertex.position) value = bytes.readFloat();
        for (auto& value : vertex.normal) value = bytes.readFloat();
        for (auto& value : vertex.uv) value = bytes.readFloat();
        for (auto& value : vertex.materialIds) value = bytes.readFloat();
        for (auto& value : vertex.materialWeights) value = bytes.readFloat();
    }
    for (auto& index : input.indices) index = static_cast<std::uint32_t>(bytes.readInt());
    return ValidateGeometry(std::move(input), error);
}
} // namespace ce::scene
