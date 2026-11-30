#pragma once

#include <cstdint>
#include <vector>

#include <JuceHeader.h>

namespace ce::gl {

// RAII wrapper around a GL_TEXTURE_2D_ARRAY: several images of one size, one per layer, sampled by a material's
// Layer Texture Sample / Triplanar Sample nodes (a sampler2DArray). Images of a different size from the first are
// resampled to it; every layer is stored as RGBA8 with mipmaps and repeat wrapping.
class Texture2DArray final {
public:
    static constexpr int maximumLayers = 64;
    static constexpr int maximumSize = 4096;

    Texture2DArray() = default;
    ~Texture2DArray();

    Texture2DArray(const Texture2DArray&) = delete;
    Texture2DArray& operator=(const Texture2DArray&) = delete;
    Texture2DArray(Texture2DArray&& other) noexcept;
    Texture2DArray& operator=(Texture2DArray&& other) noexcept;

    // Decodes each file (one layer each, in order). Returns false and logs why on failure; the array is unchanged.
    bool LoadFromFiles(const std::vector<juce::File>& files);

    // Uploads tightly packed RGBA8 layers already in memory: `layers` images of width x height, one after another.
    bool CreateFromPixels(int width, int height, int layers, const std::uint8_t* rgba);

    void Bind(unsigned int textureUnit) const;

    GLuint Id() const { return id_; }
    int LayerCount() const { return layers_; }
    bool IsValid() const { return id_ != 0; }

private:
    void Release();

    GLuint id_ = 0;
    int layers_ = 0;
};

} // namespace ce::gl
