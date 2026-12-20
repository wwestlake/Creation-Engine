#include "Material/GpuTexture.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace ce::material
{
namespace
{
constexpr std::uint8_t magic[4] = { 'D', 'J', 'G', 'T' };
constexpr std::uint32_t payloadVersion = 1;
constexpr std::size_t fixedHeaderBytes = 4 + 4 * 8 + 8;   // magic, eight u32, one u64
constexpr std::size_t levelRecordBytes = 16;
constexpr int maximumSize = 16384;

void PutU32(std::vector<std::uint8_t>& out, std::uint32_t v)
{
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
}
void PutU64(std::vector<std::uint8_t>& out, std::uint64_t v)
{
    for (int i = 0; i < 8; ++i) out.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
}
void SetU32(std::vector<std::uint8_t>& out, std::size_t at, std::uint32_t v)
{
    for (int i = 0; i < 4; ++i) out[at + static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(v >> (8 * i));
}
std::uint32_t GetU32(const std::uint8_t* p)
{
    return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) | (static_cast<std::uint32_t>(p[2]) << 16)
         | (static_cast<std::uint32_t>(p[3]) << 24);
}
std::uint64_t GetU64(const std::uint8_t* p)
{
    return static_cast<std::uint64_t>(GetU32(p)) | (static_cast<std::uint64_t>(GetU32(p + 4)) << 32);
}

// ---- BC1 colour block ---------------------------------------------------------------------------------------------------

std::uint16_t To565(float r, float g, float b)
{
    const auto q = [](float v, int bits) {
        const int top = (1 << bits) - 1;
        return std::clamp(static_cast<int>(std::lround(v / 255.0f * static_cast<float>(top))), 0, top);
    };
    return static_cast<std::uint16_t>((q(r, 5) << 11) | (q(g, 6) << 5) | q(b, 5));
}

std::array<int, 3> From565(std::uint16_t c)
{
    const int r = (c >> 11) & 31, g = (c >> 5) & 63, b = c & 31;
    return { (r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 3) };
}

// The four (or three) colours a BC1 block decodes to. `alwaysFour` is the BC3 colour block, which never uses the three-colour
// mode.
std::array<std::array<int, 3>, 4> Palette(std::uint16_t c0, std::uint16_t c1, bool alwaysFour)
{
    const auto a = From565(c0), b = From565(c1);
    std::array<std::array<int, 3>, 4> p{};
    p[0] = a;
    p[1] = b;
    if (alwaysFour || c0 > c1) {
        for (int k = 0; k < 3; ++k) {
            p[2][static_cast<std::size_t>(k)] = (2 * a[static_cast<std::size_t>(k)] + b[static_cast<std::size_t>(k)]) / 3;
            p[3][static_cast<std::size_t>(k)] = (a[static_cast<std::size_t>(k)] + 2 * b[static_cast<std::size_t>(k)]) / 3;
        }
    } else {
        for (int k = 0; k < 3; ++k) p[2][static_cast<std::size_t>(k)] = (a[static_cast<std::size_t>(k)] + b[static_cast<std::size_t>(k)]) / 2;
        p[3] = { 0, 0, 0 };
    }
    return p;
}

// Principal-axis fit: the block's colours projected onto their main direction of variation, endpoints at the extremes pulled
// in by 1/16 of the range (a standard inset that lowers the error of the interpolated colours), then every pixel takes the
// nearest of the four colours the quantised endpoints decode to.
void EncodeColourBlock(const std::uint8_t block[16][4], std::uint8_t out[8])
{
    float mean[3] = { 0, 0, 0 };
    for (int i = 0; i < 16; ++i)
        for (int k = 0; k < 3; ++k) mean[k] += block[i][k];
    for (float& m : mean) m /= 16.0f;
    float cov[6] = { 0, 0, 0, 0, 0, 0 };
    for (int i = 0; i < 16; ++i) {
        const float r = block[i][0] - mean[0], g = block[i][1] - mean[1], b = block[i][2] - mean[2];
        cov[0] += r * r; cov[1] += r * g; cov[2] += r * b; cov[3] += g * g; cov[4] += g * b; cov[5] += b * b;
    }
    float axis[3] = { 1.0f, 1.0f, 1.0f };
    for (int iteration = 0; iteration < 8; ++iteration) {
        const float x = cov[0] * axis[0] + cov[1] * axis[1] + cov[2] * axis[2];
        const float y = cov[1] * axis[0] + cov[3] * axis[1] + cov[4] * axis[2];
        const float z = cov[2] * axis[0] + cov[4] * axis[1] + cov[5] * axis[2];
        const float length = std::sqrt(x * x + y * y + z * z);
        if (length < 1e-6f) break;
        axis[0] = x / length; axis[1] = y / length; axis[2] = z / length;
    }
    float low = 1e30f, high = -1e30f;
    for (int i = 0; i < 16; ++i) {
        const float t = (block[i][0] - mean[0]) * axis[0] + (block[i][1] - mean[1]) * axis[1] + (block[i][2] - mean[2]) * axis[2];
        low = std::min(low, t);
        high = std::max(high, t);
    }
    const float inset = (high - low) / 16.0f;
    low += inset;
    high -= inset;
    const auto at = [&](float t, int k) { return std::clamp(mean[k] + axis[k] * t, 0.0f, 255.0f); };
    std::uint16_t c0 = To565(at(high, 0), at(high, 1), at(high, 2));
    std::uint16_t c1 = To565(at(low, 0), at(low, 1), at(low, 2));
    if (c0 < c1) std::swap(c0, c1);
    std::uint32_t indices = 0;
    if (c0 != c1) {
        const auto palette = Palette(c0, c1, true);
        for (int i = 0; i < 16; ++i) {
            int best = 0, bestError = 1 << 30;
            for (int p = 0; p < 4; ++p) {
                int error = 0;
                for (int k = 0; k < 3; ++k) {
                    const int d = block[i][k] - palette[static_cast<std::size_t>(p)][static_cast<std::size_t>(k)];
                    error += d * d;
                }
                if (error < bestError) { bestError = error; best = p; }
            }
            indices |= static_cast<std::uint32_t>(best) << (2 * i);
        }
    }
    out[0] = static_cast<std::uint8_t>(c0 & 0xFF); out[1] = static_cast<std::uint8_t>(c0 >> 8);
    out[2] = static_cast<std::uint8_t>(c1 & 0xFF); out[3] = static_cast<std::uint8_t>(c1 >> 8);
    for (int i = 0; i < 4; ++i) out[4 + i] = static_cast<std::uint8_t>(indices >> (8 * i));
}

void DecodeColourBlock(const std::uint8_t in[8], bool alwaysFour, std::uint8_t block[16][4])
{
    const std::uint16_t c0 = static_cast<std::uint16_t>(in[0] | (in[1] << 8));
    const std::uint16_t c1 = static_cast<std::uint16_t>(in[2] | (in[3] << 8));
    const auto palette = Palette(c0, c1, alwaysFour);
    const std::uint32_t indices = GetU32(in + 4);
    for (int i = 0; i < 16; ++i) {
        const int p = static_cast<int>((indices >> (2 * i)) & 3);
        for (int k = 0; k < 3; ++k) block[i][k] = static_cast<std::uint8_t>(palette[static_cast<std::size_t>(p)][static_cast<std::size_t>(k)]);
        block[i][3] = (!alwaysFour && c0 <= c1 && p == 3) ? 0 : 255;
    }
}

// ---- BC4 / BC3 alpha block (one channel, eight levels between the block's extremes) -------------------------------------

std::array<int, 8> ChannelPalette(int a0, int a1)
{
    std::array<int, 8> p{};
    p[0] = a0;
    p[1] = a1;
    if (a0 > a1) {
        for (int i = 2; i < 8; ++i) p[static_cast<std::size_t>(i)] = ((8 - i) * a0 + (i - 1) * a1) / 7;
    } else {
        for (int i = 2; i < 6; ++i) p[static_cast<std::size_t>(i)] = ((6 - i) * a0 + (i - 1) * a1) / 5;
        p[6] = 0;
        p[7] = 255;
    }
    return p;
}

void EncodeChannelBlock(const std::uint8_t values[16], std::uint8_t out[8])
{
    int low = 255, high = 0;
    for (int i = 0; i < 16; ++i) { low = std::min<int>(low, values[i]); high = std::max<int>(high, values[i]); }
    out[0] = static_cast<std::uint8_t>(high);
    out[1] = static_cast<std::uint8_t>(low);
    std::uint64_t bits = 0;
    if (high > low) {
        const auto palette = ChannelPalette(high, low);
        for (int i = 0; i < 16; ++i) {
            int best = 0, bestError = 1 << 30;
            for (int p = 0; p < 8; ++p) {
                const int d = values[i] - palette[static_cast<std::size_t>(p)];
                if (d * d < bestError) { bestError = d * d; best = p; }
            }
            bits |= static_cast<std::uint64_t>(best) << (3 * i);
        }
    }
    for (int i = 0; i < 6; ++i) out[2 + i] = static_cast<std::uint8_t>(bits >> (8 * i));
}

void DecodeChannelBlock(const std::uint8_t in[8], std::uint8_t values[16])
{
    const auto palette = ChannelPalette(in[0], in[1]);
    std::uint64_t bits = 0;
    for (int i = 0; i < 6; ++i) bits |= static_cast<std::uint64_t>(in[2 + i]) << (8 * i);
    for (int i = 0; i < 16; ++i) values[i] = static_cast<std::uint8_t>(palette[static_cast<std::size_t>((bits >> (3 * i)) & 7)]);
}

// ---- levels -------------------------------------------------------------------------------------------------------------

void CompressLevel(const std::vector<std::uint8_t>& rgba, int width, int height, GpuTextureFormat format, std::vector<std::uint8_t>& out)
{
    const int bx = (width + 3) / 4, by = (height + 3) / 4;
    for (int y = 0; y < by; ++y)
        for (int x = 0; x < bx; ++x) {
            std::uint8_t block[16][4];
            for (int j = 0; j < 4; ++j)
                for (int i = 0; i < 4; ++i) {
                    // Edge blocks of a level that is not a multiple of four repeat the last row and column.
                    const int px = std::min(x * 4 + i, width - 1), py = std::min(y * 4 + j, height - 1);
                    std::memcpy(block[j * 4 + i], &rgba[(static_cast<std::size_t>(py) * static_cast<std::size_t>(width) + static_cast<std::size_t>(px)) * 4], 4);
                }
            std::uint8_t encoded[16];
            if (format == GpuTextureFormat::bc4) {
                std::uint8_t red[16];
                for (int i = 0; i < 16; ++i) red[i] = block[i][0];
                EncodeChannelBlock(red, encoded);
                out.insert(out.end(), encoded, encoded + 8);
            } else if (format == GpuTextureFormat::bc3) {
                std::uint8_t alpha[16];
                for (int i = 0; i < 16; ++i) alpha[i] = block[i][3];
                EncodeChannelBlock(alpha, encoded);
                EncodeColourBlock(block, encoded + 8);
                out.insert(out.end(), encoded, encoded + 16);
            } else {
                EncodeColourBlock(block, encoded);
                out.insert(out.end(), encoded, encoded + 8);
            }
        }
}

// The next level down: each texel the average of the (up to) four above it.
std::vector<std::uint8_t> HalfSize(const std::vector<std::uint8_t>& rgba, int width, int height, int& outWidth, int& outHeight)
{
    outWidth = std::max(1, width / 2);
    outHeight = std::max(1, height / 2);
    std::vector<std::uint8_t> half(static_cast<std::size_t>(outWidth) * static_cast<std::size_t>(outHeight) * 4);
    for (int y = 0; y < outHeight; ++y)
        for (int x = 0; x < outWidth; ++x) {
            const int x0 = std::min(x * 2, width - 1), x1 = std::min(x * 2 + 1, width - 1);
            const int y0 = std::min(y * 2, height - 1), y1 = std::min(y * 2 + 1, height - 1);
            for (int k = 0; k < 4; ++k) {
                const auto at = [&](int px, int py) {
                    return static_cast<int>(rgba[(static_cast<std::size_t>(py) * static_cast<std::size_t>(width) + static_cast<std::size_t>(px)) * 4 + static_cast<std::size_t>(k)]);
                };
                half[(static_cast<std::size_t>(y) * static_cast<std::size_t>(outWidth) + static_cast<std::size_t>(x)) * 4 + static_cast<std::size_t>(k)] =
                    static_cast<std::uint8_t>((at(x0, y0) + at(x1, y0) + at(x0, y1) + at(x1, y1) + 2) / 4);
            }
        }
    return half;
}
} // namespace

int BlockBytes(GpuTextureFormat format) { return format == GpuTextureFormat::bc3 ? 16 : 8; }

std::uint32_t LevelBytes(GpuTextureFormat format, int width, int height)
{
    return static_cast<std::uint32_t>((width + 3) / 4) * static_cast<std::uint32_t>((height + 3) / 4) * static_cast<std::uint32_t>(BlockBytes(format));
}

const char* FormatName(GpuTextureFormat format)
{
    switch (format) {
        case GpuTextureFormat::bc1: return "BC1";
        case GpuTextureFormat::bc3: return "BC3";
        case GpuTextureFormat::bc4: return "BC4";
    }
    return "?";
}

std::uint64_t UncompressedBytes(int width, int height, int channels)
{
    return static_cast<std::uint64_t>(width) * static_cast<std::uint64_t>(height) * static_cast<std::uint64_t>(std::max(1, channels)) * 4 / 3;
}

std::vector<std::uint8_t> CompressTexture(const std::uint8_t* pixels, int width, int height, int channels, std::uint32_t sourceRevision,
                                          std::uint32_t sourceCrc, std::uint64_t sourceBytes)
{
    if (pixels == nullptr || width <= 0 || height <= 0 || width > maximumSize || height > maximumSize || channels < 1 || channels > 4) return {};
    const std::size_t count = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
    std::vector<std::uint8_t> rgba(count * 4);
    bool translucent = false;
    for (std::size_t i = 0; i < count; ++i) {
        const auto* p = pixels + i * static_cast<std::size_t>(channels);
        std::uint8_t* q = &rgba[i * 4];
        switch (channels) {
            case 1: q[0] = p[0]; q[1] = 0; q[2] = 0; q[3] = 255; break;   // sampled as red only, as the image uploads today
            case 2: q[0] = q[1] = q[2] = p[0]; q[3] = p[1]; break;
            case 3: q[0] = p[0]; q[1] = p[1]; q[2] = p[2]; q[3] = 255; break;
            default: std::memcpy(q, p, 4); break;
        }
        translucent = translucent || q[3] != 255;
    }
    const auto format = channels == 1 ? GpuTextureFormat::bc4 : (translucent || channels == 2) ? GpuTextureFormat::bc3 : GpuTextureFormat::bc1;

    int levelCount = 1;
    for (int w = width, h = height; w > 1 || h > 1; w = std::max(1, w / 2), h = std::max(1, h / 2)) ++levelCount;

    std::vector<std::uint8_t> out;
    out.insert(out.end(), magic, magic + 4);
    PutU32(out, payloadVersion);
    PutU32(out, static_cast<std::uint32_t>(format));
    PutU32(out, static_cast<std::uint32_t>(width));
    PutU32(out, static_cast<std::uint32_t>(height));
    PutU32(out, static_cast<std::uint32_t>(levelCount));
    PutU32(out, sourceRevision);
    PutU32(out, sourceCrc);
    PutU32(out, static_cast<std::uint32_t>(channels));
    PutU64(out, sourceBytes);
    const std::size_t table = out.size();
    out.resize(out.size() + levelRecordBytes * static_cast<std::size_t>(levelCount));

    int w = width, h = height;
    for (int level = 0; level < levelCount; ++level) {
        const std::size_t offset = out.size();
        CompressLevel(rgba, w, h, format, out);
        const std::size_t record = table + levelRecordBytes * static_cast<std::size_t>(level);
        SetU32(out, record, static_cast<std::uint32_t>(w));
        SetU32(out, record + 4, static_cast<std::uint32_t>(h));
        SetU32(out, record + 8, static_cast<std::uint32_t>(offset));
        SetU32(out, record + 12, static_cast<std::uint32_t>(out.size() - offset));
        if (level + 1 < levelCount) {
            int nw = 0, nh = 0;
            rgba = HalfSize(rgba, w, h, nw, nh);
            w = nw;
            h = nh;
        }
    }
    return out;
}

bool IsGpuTexturePayload(const void* data, std::size_t size)
{
    return data != nullptr && size >= 4 && std::memcmp(data, magic, 4) == 0;
}

std::optional<std::uint32_t> PeekGpuTextureSourceRevision(const void* data, std::size_t size)
{
    if (!IsGpuTexturePayload(data, size) || size < fixedHeaderBytes) return std::nullopt;
    const auto* p = static_cast<const std::uint8_t*>(data);
    if (GetU32(p + 4) != payloadVersion) return std::nullopt;
    return GetU32(p + 24);
}

std::optional<GpuTextureHeader> ParseGpuTexture(const void* data, std::size_t size, std::string* error)
{
    const auto fail = [error](const char* why) -> std::optional<GpuTextureHeader> {
        if (error) *error = why;
        return std::nullopt;
    };
    if (!IsGpuTexturePayload(data, size) || size < fixedHeaderBytes) return fail("not a compressed texture");
    const auto* p = static_cast<const std::uint8_t*>(data);
    if (GetU32(p + 4) != payloadVersion) return fail("compressed texture of an unknown version");
    GpuTextureHeader header;
    const auto format = GetU32(p + 8);
    if (format != 1 && format != 3 && format != 4) return fail("unknown block format");
    header.format = static_cast<GpuTextureFormat>(format);
    header.width = static_cast<int>(GetU32(p + 12));
    header.height = static_cast<int>(GetU32(p + 16));
    const auto levelCount = GetU32(p + 20);
    header.sourceRevision = GetU32(p + 24);
    header.sourceCrc = GetU32(p + 28);
    header.sourceChannels = static_cast<int>(GetU32(p + 32));
    header.sourceBytes = GetU64(p + 36);
    if (header.width <= 0 || header.height <= 0 || header.width > maximumSize || header.height > maximumSize || levelCount == 0 || levelCount > 16)
        return fail("bad size");
    if (size < fixedHeaderBytes + levelRecordBytes * levelCount) return fail("truncated level table");
    int w = header.width, h = header.height;
    for (std::uint32_t level = 0; level < levelCount; ++level) {
        const auto* record = p + fixedHeaderBytes + levelRecordBytes * level;
        GpuTextureLevel entry{ static_cast<int>(GetU32(record)), static_cast<int>(GetU32(record + 4)), GetU32(record + 8), GetU32(record + 12) };
        if (entry.width != w || entry.height != h || entry.size != LevelBytes(header.format, w, h)
            || static_cast<std::uint64_t>(entry.offset) + entry.size > size)
            return fail("bad level");
        header.levels.push_back(entry);
        w = std::max(1, w / 2);
        h = std::max(1, h / 2);
    }
    return header;
}

std::vector<std::uint8_t> DecodeLevel(const GpuTextureHeader& header, const void* payload, std::size_t size, int level)
{
    if (level < 0 || level >= static_cast<int>(header.levels.size())) return {};
    const auto& entry = header.levels[static_cast<std::size_t>(level)];
    if (static_cast<std::uint64_t>(entry.offset) + entry.size > size) return {};
    const auto* data = static_cast<const std::uint8_t*>(payload) + entry.offset;
    std::vector<std::uint8_t> rgba(static_cast<std::size_t>(entry.width) * static_cast<std::size_t>(entry.height) * 4);
    const int bx = (entry.width + 3) / 4, by = (entry.height + 3) / 4;
    const int stride = BlockBytes(header.format);
    for (int y = 0; y < by; ++y)
        for (int x = 0; x < bx; ++x) {
            const auto* in = data + static_cast<std::size_t>(y * bx + x) * static_cast<std::size_t>(stride);
            std::uint8_t block[16][4];
            if (header.format == GpuTextureFormat::bc4) {
                std::uint8_t red[16];
                DecodeChannelBlock(in, red);
                for (int i = 0; i < 16; ++i) { block[i][0] = red[i]; block[i][1] = 0; block[i][2] = 0; block[i][3] = 255; }
            } else if (header.format == GpuTextureFormat::bc3) {
                std::uint8_t alpha[16];
                DecodeChannelBlock(in, alpha);
                DecodeColourBlock(in + 8, true, block);
                for (int i = 0; i < 16; ++i) block[i][3] = alpha[i];
            } else {
                DecodeColourBlock(in, false, block);
            }
            for (int j = 0; j < 4; ++j)
                for (int i = 0; i < 4; ++i) {
                    const int px = x * 4 + i, py = y * 4 + j;
                    if (px >= entry.width || py >= entry.height) continue;
                    std::memcpy(&rgba[(static_cast<std::size_t>(py) * static_cast<std::size_t>(entry.width) + static_cast<std::size_t>(px)) * 4], block[j * 4 + i], 4);
                }
        }
    return rgba;
}

bool IsGpuTextureAsset(const creation::assets::AssetDescriptor& descriptor)
{
    return descriptor.mediaType == gpuTextureMediaType && descriptor.derivationKind == creation::assets::AssetDerivationKind::computed;
}

const creation::assets::AssetDescriptor* FindGpuTexture(const creation::assets::AssetCatalog& catalog, const creation::assets::AssetDescriptor& source)
{
    const creation::assets::AssetDescriptor* found = nullptr;
    for (const auto& descriptor : catalog.assets) {
        if (!IsGpuTextureAsset(descriptor)) continue;
        for (const auto& dependency : descriptor.dependencies)
            if (dependency.assetId == source.id && (dependency.versionId.isEmpty() || dependency.versionId == source.versionId)
                && (found == nullptr || descriptor.revision > found->revision))
                found = &descriptor;
    }
    return found;
}

juce::String GpuTextureLogicalPath(const juce::String& root, const juce::String& sourceAssetId)
{
    // Asset ids may carry "asset:"; a logical path keeps letters, digits and '-' only.
    juce::String stem;
    for (const auto c : sourceAssetId)
        if (juce::CharacterFunctions::isLetterOrDigit(c) || c == '-') stem << juce::String::charToString(c);
    return root + "textures/" + stem + ".djgt";
}
} // namespace ce::material
