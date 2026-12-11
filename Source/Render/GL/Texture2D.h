#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

#include <JuceHeader.h>

namespace ce::gl {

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
    // is only used in log messages on failure.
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

    // Uploads deferred pixels, if any are waiting. GL thread only.
    void Bind(unsigned int textureUnit) const;

    GLuint Id() const { return id_; }
    bool IsValid() const { return id_ != 0 || (deferred_ && deferred_->waiting.load()); }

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
    mutable int width_ = 0;
    mutable int height_ = 0;
    std::shared_ptr<Deferred> deferred_;
};

} // namespace ce::gl
