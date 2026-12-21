#pragma once

#include "Render/GL/Retirement.h"
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

#include <JuceHeader.h>

namespace ce::gl {

// Some or all mip levels of a block-compressed image (Material/GpuTexture.h), ready to upload. `firstLevel` is the level of the
// full image that `levels[0]` is: a streamed texture holds levels firstLevel .. last.
struct CompressedLevels {
    std::uint32_t format = 0;          // material::GpuTextureFormat
    int fullWidth = 0, fullHeight = 0, totalLevels = 0, firstLevel = 0;
    std::vector<std::vector<std::uint8_t>> levels;
    std::vector<std::pair<int, int>> sizes;
    [[nodiscard]] std::size_t Bytes() const { std::size_t n = 0; for (const auto& l : levels) n += l.size(); return n; }
};
// Every level from `firstLevel` down of a DJGT payload, or null when the payload is not one.
std::shared_ptr<CompressedLevels> SliceCompressed(const void* payload, std::size_t size, int firstLevel);

// RAII wrapper around a single GL_TEXTURE_2D object. Two ways in: decode
// a real image file from disk (stb_image — exercised for real starting
// with M4's glTF-embedded/external textures), or upload raw pixel data
// already in memory (used for procedurally generated textures, and for
// this milestone's demo checker texture).
class Texture2D final {
public:
    Texture2D() = default;
    ~Texture2D();

    Texture2D(const Texture2D&) = delete;
    Texture2D& operator=(const Texture2D&) = delete;
    Texture2D(Texture2D&& other) noexcept;
    Texture2D& operator=(Texture2D&& other) noexcept;

    // Decodes an image file (PNG/JPG/TGA/BMP/...) via stb_image and
    // uploads it. Returns false (and logs why) on failure — the texture
    // is left unchanged.
    bool LoadFromFile(const juce::File& file, bool generateMipmaps = true);

    // Decodes an image already in memory (e.g. read from a VirtualFileSystem
    // mount) via stb_image's memory-buffer path — no disk I/O. `debugName`
    // is only used in log messages on failure. A compressed (DJGT) payload is uploaded as it is, every level.
    bool LoadFromMemory(const void* data, std::size_t sizeBytes, const juce::String& debugName = {},
                         bool generateMipmaps = true);

    // Uploads raw pixel data already in memory. `channels` must be 1
    // (R), 3 (RGB), or 4 (RGBA); data is tightly packed, row-major,
    // top-to-bottom.
    void CreateFromPixels(int width, int height, int channels, const std::uint8_t* pixels,
                           bool generateMipmaps = true);

    // Replaces the image from any thread: the pixels are kept and uploaded the next time the texture is bound, on the GL
    // thread. Used for textures a game generates while it runs (docs/RUNTIME_TEXTURES.md). `revision` counts replacements.
    void SetPixelsDeferred(int width, int height, int channels, std::vector<std::uint8_t> pixels, bool generateMipmaps = true);
    [[nodiscard]] std::uint64_t Revision() const noexcept { return deferred_ ? deferred_->revision.load() : 0; }
    [[nodiscard]] int Width() const noexcept { return width_; }
    [[nodiscard]] int Height() const noexcept { return height_; }

    // Uploads compressed levels now (GL thread) or when the texture is next bound (any thread). Replaces whatever the
    // texture held: a streamed texture moves between detail levels this way.
    void UploadCompressed(const CompressedLevels& levels);
    void SetCompressedDeferred(std::shared_ptr<const CompressedLevels> levels);

    // Streaming requests (Render/TextureStreamer): the renderer notes how many pixels across the largest object drawn with
    // this texture covered this frame; the streamer takes the largest since its last look.
    void RequestScreenSize(float pixels) const;
    [[nodiscard]] float TakeRequestedScreenSize() const { return requestedPixels_.exchange(0.0f); }

    // What is in video memory: block format (0 for plain RGBA/RGB/R), the full image level the GL texture starts at, and its bytes.
    [[nodiscard]] std::uint32_t CompressedFormat() const noexcept { return compressedFormat_.load(); }
    [[nodiscard]] int ResidentLevel() const noexcept { return residentLevel_.load(); }
    [[nodiscard]] int ResidentLevels() const noexcept { return residentLevels_.load(); }
    [[nodiscard]] std::size_t GpuBytes() const noexcept { return gpuBytes_.load(); }
    [[nodiscard]] bool UploadPending() const noexcept { return pendingWaiting_.load(); }

    // Uploads deferred pixels, if any are waiting. GL thread only.
    void Bind(unsigned int textureUnit) const;

    GLuint Id() const { return id_; }
    bool IsValid() const { return id_ != 0 || pendingWaiting_.load() || (deferred_ && deferred_->waiting.load()); }

private:
    void UploadCurrent(int width, int height, int channels, const std::uint8_t* pixels, bool generateMipmaps);
    void Release();
    void UploadDeferred() const;

    struct Deferred {
        std::mutex mutex;
        std::vector<std::uint8_t> pixels;
        int width = 0, height = 0, channels = 4;
        bool mipmaps = true;
        std::atomic<bool> waiting{ false };
        std::atomic<std::uint64_t> revision{ 0 };
    };

    mutable GLuint id_ = 0;
    mutable Owner owner_ = 0;   // the context whose name id_ is (see Retirement.h)
    mutable int width_ = 0;
    mutable int height_ = 0;
    std::shared_ptr<Deferred> deferred_;

    mutable std::atomic<float> requestedPixels_{ 0.0f };
    std::atomic<std::uint32_t> compressedFormat_{ 0 };
    std::atomic<int> residentLevel_{ 0 };
    std::atomic<int> residentLevels_{ 0 };
    std::atomic<std::size_t> gpuBytes_{ 0 };
    mutable std::mutex pendingMutex_;
    mutable std::shared_ptr<const CompressedLevels> pendingCompressed_;
    mutable std::atomic<bool> pendingWaiting_{ false };
};

} // namespace ce::gl
