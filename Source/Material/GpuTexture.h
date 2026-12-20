#pragma once

#include <creation/assets/AssetCatalog.h>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace ce::material
{
// GPU-compressed textures (docs/ASSET_PIPELINE.md).
//
// A texture asset's image is block-compressed once, when it is imported (or when the Engine is asked to build what is
// missing), into a *computed* asset of the project: a full mip chain in BC1 (opaque colour), BC3 (colour with alpha) or BC4
// (one channel). Games read and upload that instead of decoding the PNG or JPEG every time, which is faster to load, takes
// four to eight times less video memory, and is what lets textures stream by mip level. The source image stays the asset
// every material, decal and particle references: the compressed asset depends on it and is found through it.
//
// The payload ("DJGT") is self-describing: format, size, the source's revision it was made from, and every level's offset.

enum class GpuTextureFormat : std::uint32_t { bc1 = 1, bc3 = 3, bc4 = 4 };

inline constexpr const char* gpuTextureMediaType = "application/x-djehuti-gpu-texture";
inline constexpr const char* gpuTextureCategory = "Compressed texture";

struct GpuTextureLevel
{
    int width = 0, height = 0;
    std::uint32_t offset = 0, size = 0;   // into the payload
};

struct GpuTextureHeader
{
    GpuTextureFormat format = GpuTextureFormat::bc1;
    int width = 0, height = 0;
    int sourceChannels = 0;
    std::uint32_t sourceRevision = 0;
    std::uint32_t sourceCrc = 0;
    std::uint64_t sourceBytes = 0;
    std::vector<GpuTextureLevel> levels;
};

// Block bytes of a format (8 or 16), a level's compressed size, and the format's name ("BC1", "BC3", "BC4").
[[nodiscard]] int BlockBytes(GpuTextureFormat format);
[[nodiscard]] std::uint32_t LevelBytes(GpuTextureFormat format, int width, int height);
[[nodiscard]] const char* FormatName(GpuTextureFormat format);
// What the same image costs uncompressed with a full mip chain (width x height x channels x 4/3), for reports.
[[nodiscard]] std::uint64_t UncompressedBytes(int width, int height, int channels);

// Compresses tightly packed 8-bit pixels (1 to 4 channels, top row first) into a DJGT payload with every mip level down to
// 1 x 1. One channel becomes BC4; two channels (grey and alpha) and four channels with any alpha below 255 become BC3; the rest
// BC1. Returns an empty payload for bad input.
[[nodiscard]] std::vector<std::uint8_t> CompressTexture(const std::uint8_t* pixels, int width, int height, int channels,
                                                        std::uint32_t sourceRevision, std::uint32_t sourceCrc,
                                                        std::uint64_t sourceBytes);

[[nodiscard]] bool IsGpuTexturePayload(const void* data, std::size_t size);
// The revision of the image a compressed texture was made from, read from the first bytes only (enough: the fixed header).
// Lets a caller ask "is this derived texture current?" with a tiny ranged read instead of downloading every mip level.
inline constexpr std::size_t gpuTexturePeekBytes = 64;
[[nodiscard]] std::optional<std::uint32_t> PeekGpuTextureSourceRevision(const void* data, std::size_t size);
// Parses and checks a payload: every level inside it and of the right size. A truncated or foreign file gives nothing.
[[nodiscard]] std::optional<GpuTextureHeader> ParseGpuTexture(const void* data, std::size_t size, std::string* error = nullptr);
// Decodes one level to RGBA8 (for checks, reports and a GPU without S3TC). Empty on a bad level.
[[nodiscard]] std::vector<std::uint8_t> DecodeLevel(const GpuTextureHeader& header, const void* payload, std::size_t size, int level);

// The compressed asset made from `source`, when the catalog has one whose dependency is this version of it. It may still be
// stale (the source re-saved under the same version id): its header's sourceRevision says which revision it was made from.
[[nodiscard]] const creation::assets::AssetDescriptor* FindGpuTexture(const creation::assets::AssetCatalog& catalog,
                                                                      const creation::assets::AssetDescriptor& source);
// Whether a descriptor is a compressed texture (a computed asset of this pipeline).
[[nodiscard]] bool IsGpuTextureAsset(const creation::assets::AssetDescriptor& descriptor);
// Where the compressed form of a source asset is kept: `<root>textures/<source id>.djgt` (the Engine uses the root "Derived/").
// One per source, replaced when the source changes.
[[nodiscard]] juce::String GpuTextureLogicalPath(const juce::String& root, const juce::String& sourceAssetId);
} // namespace ce::material
