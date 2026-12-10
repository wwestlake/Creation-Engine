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
        if (!std::all_of(std::begin(vertex.color), std::end(vertex.color), [](float c) { return std::isfinite(c) && c >= 0.0f && c <= 1.0f; })) {
            error = "Geometry contains a vertex colour outside 0 to 1.";
            return {};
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

namespace
{
// Compact form (version 3), used where size matters (replication): positions and uvs stay exact, the normal is octahedral in two
// 16-bit values, material ids are bytes and weights are bytes that sum to exactly 255, indices are 16-bit when they fit; the
// whole is deflated. A smooth terrain chunk is a fraction of the exact form.
void OctahedralEncode(const float (&n)[3], std::int16_t& u, std::int16_t& v)
{
    const float l1 = std::abs(n[0]) + std::abs(n[1]) + std::abs(n[2]);
    float x = l1 > 0.0f ? n[0] / l1 : 0.0f, y = l1 > 0.0f ? n[1] / l1 : 0.0f;
    if (n[2] < 0.0f) {
        const float ox = x, oy = y;
        x = (1.0f - std::abs(oy)) * (ox >= 0.0f ? 1.0f : -1.0f);
        y = (1.0f - std::abs(ox)) * (oy >= 0.0f ? 1.0f : -1.0f);
    }
    u = static_cast<std::int16_t>(std::lround(std::clamp(x, -1.0f, 1.0f) * 32767.0f));
    v = static_cast<std::int16_t>(std::lround(std::clamp(y, -1.0f, 1.0f) * 32767.0f));
}

void OctahedralDecode(std::int16_t u, std::int16_t v, float (&n)[3])
{
    float x = static_cast<float>(u) / 32767.0f, y = static_cast<float>(v) / 32767.0f;
    const float z = 1.0f - std::abs(x) - std::abs(y);
    if (z < 0.0f) {
        const float ox = x, oy = y;
        x = (1.0f - std::abs(oy)) * (ox >= 0.0f ? 1.0f : -1.0f);
        y = (1.0f - std::abs(ox)) * (oy >= 0.0f ? 1.0f : -1.0f);
    }
    const float length = std::sqrt(x * x + y * y + z * z);
    n[0] = length > 0.0f ? x / length : 0.0f;
    n[1] = length > 0.0f ? y / length : 0.0f;
    n[2] = length > 0.0f ? z / length : 1.0f;
}

constexpr std::size_t exactBytes = 8 + maximumGeneratedVertices * (64 + 16) + maximumGeneratedIndices * 4;
constexpr std::size_t compactVertexBytes = 12 + 4 + 8 + 4 + 4;
// Per-vertex colour is stored only when some vertex is not white (descriptor property colors = 1): four bytes (RGBA, 0-255)
// after each compact vertex, four floats after each full one. Without it every vertex reads as white.
constexpr std::size_t compactColorBytes = 4, fullColorBytes = 16;

bool HasVertexColors(const GeometryData& data)
{
    for (const auto& vertex : data.vertices)
        for (const auto c : vertex.color)
            if (c != 1.0f) return true;
    return false;
}

juce::ValueTree WriteCompact(const juce::Identifier& tag, const GeometryData& data)
{
    const bool colors = HasVertexColors(data);
    juce::MemoryOutputStream raw;
    raw.writeInt(static_cast<int>(data.vertices.size()));
    raw.writeInt(static_cast<int>(data.indices.size()));
    for (const auto& vertex : data.vertices) {
        for (auto value : vertex.position) raw.writeFloat(value);
        std::int16_t u = 0, v = 0;
        OctahedralEncode(vertex.normal, u, v);
        raw.writeShort(u);
        raw.writeShort(v);
        for (auto value : vertex.uv) raw.writeFloat(value);
        for (auto id : vertex.materialIds) raw.writeByte(static_cast<char>(static_cast<std::uint8_t>(id)));
        // Weights as bytes that add to exactly 255 (largest remainder), so a decoded vertex still sums to one.
        int quantized[4]{};
        float remainder[4]{};
        int total = 0;
        float weightSum = 0.0f;
        for (auto w : vertex.materialWeights) weightSum += w;
        for (int s = 0; s < 4; ++s) {
            const float scaled = weightSum > 0.0f ? vertex.materialWeights[s] / weightSum * 255.0f : 0.0f;
            quantized[s] = static_cast<int>(std::floor(scaled));
            remainder[s] = scaled - static_cast<float>(quantized[s]);
            total += quantized[s];
        }
        for (int left = weightSum > 0.0f ? 255 - total : 0; left > 0; --left) {
            int best = 0;
            for (int s = 1; s < 4; ++s)
                if (remainder[s] > remainder[best]) best = s;
            ++quantized[best];
            remainder[best] = -1.0f;
        }
        for (int s = 0; s < 4; ++s) raw.writeByte(static_cast<char>(static_cast<std::uint8_t>(quantized[s])));
        if (colors)
            for (const auto c : vertex.color)
                raw.writeByte(static_cast<char>(static_cast<std::uint8_t>(std::lround(std::clamp(c, 0.0f, 1.0f) * 255.0f))));
    }
    const bool shortIndices = data.vertices.size() <= 65536;
    raw.writeByte(shortIndices ? 1 : 0);
    for (auto index : data.indices) {
        if (shortIndices) raw.writeShort(static_cast<short>(static_cast<std::uint16_t>(index)));
        else raw.writeInt(static_cast<int>(index));
    }
    juce::MemoryOutputStream deflated;
    {
        juce::GZIPCompressorOutputStream gzip(deflated, 6);
        gzip.write(raw.getData(), raw.getDataSize());
        gzip.flush();
    }
    juce::ValueTree descriptor(tag);
    descriptor.setProperty("version", 3, nullptr);
    if (colors) descriptor.setProperty("colors", 1, nullptr);
    descriptor.setProperty("material", juce::String(data.material), nullptr);
    descriptor.setProperty("bytes", juce::Base64::toBase64(deflated.getData(), deflated.getDataSize()), nullptr);
    return descriptor;
}

Geometry ReadCompact(const juce::ValueTree& state, juce::String& error)
{
    const auto wire = state.getProperty("bytes").toString();
    if (wire.isEmpty() || wire.getNumBytesAsUTF8() > static_cast<int>(((exactBytes + 2) / 3) * 4)) {
        error = "Invalid generated geometry payload.";
        return {};
    }
    juce::MemoryOutputStream deflated;
    if (!juce::Base64::convertFromBase64(deflated, wire)) {
        error = "Invalid generated geometry encoding.";
        return {};
    }
    juce::MemoryInputStream compressed(deflated.getData(), deflated.getDataSize(), false);
    juce::GZIPDecompressorInputStream gzip(&compressed, false, juce::GZIPDecompressorInputStream::zlibFormat);
    juce::MemoryBlock block;
    {
        juce::MemoryOutputStream out(block, false);
        char chunk[4096];
        for (;;) {
            const auto got = gzip.read(chunk, sizeof(chunk));
            if (got <= 0) break;
            if (out.getDataSize() + static_cast<std::size_t>(got) > exactBytes) {
                error = "Generated geometry is too large.";
                return {};
            }
            out.write(chunk, static_cast<std::size_t>(got));
        }
    }
    if (block.getSize() < 9) {
        error = "Invalid generated geometry encoding.";
        return {};
    }
    juce::MemoryInputStream bytes(block, false);
    const bool colors = static_cast<int>(state.getProperty("colors", 0)) == 1;
    const auto vertexBytes = compactVertexBytes + (colors ? compactColorBytes : 0);
    const auto vertexCount = static_cast<std::size_t>(bytes.readInt());
    const auto indexCount = static_cast<std::size_t>(bytes.readInt());
    if (vertexCount > maximumGeneratedVertices || indexCount > maximumGeneratedIndices
        || block.getSize() < 8 + vertexCount * vertexBytes + 1) {
        error = "Inconsistent generated geometry length.";
        return {};
    }
    GeometryData input;
    input.vertices.resize(vertexCount);
    input.indices.resize(indexCount);
    input.material = state.getProperty("material").toString().toStdString();
    for (auto& vertex : input.vertices) {
        for (auto& value : vertex.position) value = bytes.readFloat();
        const auto u = static_cast<std::int16_t>(bytes.readShort()), v = static_cast<std::int16_t>(bytes.readShort());
        OctahedralDecode(u, v, vertex.normal);
        for (auto& value : vertex.uv) value = bytes.readFloat();
        for (auto& id : vertex.materialIds) id = static_cast<float>(static_cast<std::uint8_t>(bytes.readByte()));
        for (auto& weight : vertex.materialWeights) weight = static_cast<float>(static_cast<std::uint8_t>(bytes.readByte())) / 255.0f;
        if (colors)
            for (auto& c : vertex.color) c = static_cast<float>(static_cast<std::uint8_t>(bytes.readByte())) / 255.0f;
    }
    const bool shortIndices = bytes.readByte() == 1;
    if (block.getSize() != 8 + vertexCount * vertexBytes + 1 + indexCount * (shortIndices ? 2 : 4)) {
        error = "Inconsistent generated geometry length.";
        return {};
    }
    for (auto& index : input.indices)
        index = shortIndices ? static_cast<std::uint32_t>(static_cast<std::uint16_t>(bytes.readShort()))
                             : static_cast<std::uint32_t>(bytes.readInt());
    return ValidateGeometry(std::move(input), error);
}
} // namespace

juce::ValueTree WriteGeometry(const juce::Identifier& tag, const GeometryData& data, GeometryEncoding encoding)
{
    if (encoding == GeometryEncoding::compact) return WriteCompact(tag, data);
    const bool colors = HasVertexColors(data);
    juce::MemoryOutputStream bytes;
    bytes.writeInt(static_cast<int>(data.vertices.size()));
    bytes.writeInt(static_cast<int>(data.indices.size()));
    for (const auto& vertex : data.vertices) {
        for (auto value : vertex.position) bytes.writeFloat(value);
        for (auto value : vertex.normal) bytes.writeFloat(value);
        for (auto value : vertex.uv) bytes.writeFloat(value);
        for (auto value : vertex.materialIds) bytes.writeFloat(value);
        for (auto value : vertex.materialWeights) bytes.writeFloat(value);
        if (colors)
            for (auto value : vertex.color) bytes.writeFloat(value);
    }
    for (auto index : data.indices) bytes.writeInt(static_cast<int>(index));
    juce::ValueTree descriptor(tag);
    descriptor.setProperty("version", 2, nullptr);
    if (colors) descriptor.setProperty("colors", 1, nullptr);
    descriptor.setProperty("material", juce::String(data.material), nullptr);
    descriptor.setProperty("bytes", juce::Base64::toBase64(bytes.getData(), bytes.getDataSize()), nullptr);
    return descriptor;
}

Geometry ReadGeometry(const juce::ValueTree& state, juce::String& error)
{
    const auto wire = state.getProperty("bytes").toString();
    constexpr auto maximumBytes = 8 + maximumGeneratedVertices * (64 + fullColorBytes) + maximumGeneratedIndices * 4;
    const bool colors = static_cast<int>(state.getProperty("colors", 0)) == 1;
    const std::size_t vertexBytes = 64 + (colors ? fullColorBytes : 0);
    if (static_cast<int>(state.getProperty("version", 0)) == 3) return ReadCompact(state, error);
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
        || data.getDataSize() != 8 + vertexCount * vertexBytes + indexCount * 4) {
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
        if (colors)
            for (auto& value : vertex.color) value = bytes.readFloat();
    }
    for (auto& index : input.indices) index = static_cast<std::uint32_t>(bytes.readInt());
    return ValidateGeometry(std::move(input), error);
}
} // namespace ce::scene
