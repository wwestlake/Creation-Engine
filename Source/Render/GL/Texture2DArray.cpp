#include "Render/GL/Texture2DArray.h"
#include "Render/GL/Retirement.h"

#include <algorithm>
#include <cmath>
#include <iostream>

#include <stb_image.h>

using namespace juce::gl;

namespace ce::gl {

namespace {
// Bilinear resample of an RGBA8 image.
std::vector<std::uint8_t> Resample(const std::uint8_t* source, int sourceWidth, int sourceHeight, int width, int height)
{
    std::vector<std::uint8_t> out(static_cast<std::size_t>(width) * height * 4);
    for (int y = 0; y < height; ++y) {
        const float fy = (y + 0.5f) * sourceHeight / height - 0.5f;
        const int y0 = std::clamp(static_cast<int>(std::floor(fy)), 0, sourceHeight - 1);
        const int y1 = std::min(y0 + 1, sourceHeight - 1);
        const float ty = std::clamp(fy - y0, 0.0f, 1.0f);
        for (int x = 0; x < width; ++x) {
            const float fx = (x + 0.5f) * sourceWidth / width - 0.5f;
            const int x0 = std::clamp(static_cast<int>(std::floor(fx)), 0, sourceWidth - 1);
            const int x1 = std::min(x0 + 1, sourceWidth - 1);
            const float tx = std::clamp(fx - x0, 0.0f, 1.0f);
            for (int c = 0; c < 4; ++c) {
                const auto at = [&](int px, int py) { return static_cast<float>(source[(static_cast<std::size_t>(py) * sourceWidth + px) * 4 + c]); };
                const float top = at(x0, y0) + (at(x1, y0) - at(x0, y0)) * tx;
                const float bottom = at(x0, y1) + (at(x1, y1) - at(x0, y1)) * tx;
                out[(static_cast<std::size_t>(y) * width + x) * 4 + c] = static_cast<std::uint8_t>(top + (bottom - top) * ty + 0.5f);
            }
        }
    }
    return out;
}
} // namespace

Texture2DArray::~Texture2DArray() { Release(); }

Texture2DArray::Texture2DArray(Texture2DArray&& other) noexcept : id_(other.id_), owner_(other.owner_), layers_(other.layers_)
{
    other.id_ = 0;
    other.layers_ = 0;
}

Texture2DArray& Texture2DArray::operator=(Texture2DArray&& other) noexcept
{
    if (this != &other) {
        Release();
        id_ = other.id_;
        owner_ = other.owner_;
        layers_ = other.layers_;
        other.id_ = 0;
        other.layers_ = 0;
    }
    return *this;
}

void Texture2DArray::Release()
{
    if (id_ != 0) {
        Delete(Kind::texture, owner_, id_);
        id_ = 0;
        layers_ = 0;
    }
}

namespace {
// Decodes layers one at a time through `decode` (returns stb pixels or null), resampling to the first layer's size.
template <typename Decode>
bool BuildLayers(std::size_t count, Decode&& decode, std::vector<std::uint8_t>& pixels, int& width, int& height)
{
    for (std::size_t layer = 0; layer < count; ++layer) {
        int w = 0, h = 0;
        stbi_uc* decoded = decode(layer, w, h);
        if (decoded == nullptr) return false;
        if (layer == 0) {
            width = w;
            height = h;
            if (width > Texture2DArray::maximumSize || height > Texture2DArray::maximumSize) {
                stbi_image_free(decoded);
                std::cout << "[texture array] the first image is larger than " << Texture2DArray::maximumSize << " pixels" << std::endl;
                return false;
            }
            pixels.reserve(static_cast<std::size_t>(width) * height * 4 * count);
        }
        if (w == width && h == height) pixels.insert(pixels.end(), decoded, decoded + static_cast<std::size_t>(w) * h * 4);
        else {
            const auto resampled = Resample(decoded, w, h, width, height);
            pixels.insert(pixels.end(), resampled.begin(), resampled.end());
        }
        stbi_image_free(decoded);
    }
    return true;
}
} // namespace

bool Texture2DArray::LoadFromFiles(const std::vector<juce::File>& files)
{
    if (files.empty() || files.size() > static_cast<std::size_t>(maximumLayers)) {
        std::cout << "[texture array] a layer set needs 1 to " << maximumLayers << " images" << std::endl;
        return false;
    }
    std::vector<std::uint8_t> pixels;
    int width = 0, height = 0;
    const bool decoded = BuildLayers(files.size(), [&](std::size_t layer, int& w, int& h) -> stbi_uc* {
        if (!files[layer].existsAsFile()) {
            std::cout << "[texture array] file not found: " << files[layer].getFullPathName() << std::endl;
            return nullptr;
        }
        int channels = 0;
        stbi_uc* result = stbi_load(files[layer].getFullPathName().toRawUTF8(), &w, &h, &channels, 4);
        if (result == nullptr)
            std::cout << "[texture array] failed to decode " << files[layer].getFullPathName() << ": " << stbi_failure_reason() << std::endl;
        return result;
    }, pixels, width, height);
    return decoded && CreateFromPixels(width, height, static_cast<int>(files.size()), pixels.data());
}

bool Texture2DArray::LoadFromMemory(const std::vector<juce::MemoryBlock>& images, const std::vector<juce::String>& names)
{
    if (images.empty() || images.size() > static_cast<std::size_t>(maximumLayers)) {
        std::cout << "[texture array] a layer set needs 1 to " << maximumLayers << " images" << std::endl;
        return false;
    }
    std::vector<std::uint8_t> pixels;
    int width = 0, height = 0;
    const auto nameOf = [&](std::size_t layer) { return layer < names.size() ? names[layer] : juce::String("layer ") + juce::String(static_cast<int>(layer)); };
    const bool decoded = BuildLayers(images.size(), [&](std::size_t layer, int& w, int& h) -> stbi_uc* {
        int channels = 0;
        stbi_uc* result = stbi_load_from_memory(static_cast<const stbi_uc*>(images[layer].getData()), static_cast<int>(images[layer].getSize()), &w, &h, &channels, 4);
        if (result == nullptr)
            std::cout << "[texture array] failed to decode " << nameOf(layer) << ": " << stbi_failure_reason() << std::endl;
        return result;
    }, pixels, width, height);
    return decoded && CreateFromPixels(width, height, static_cast<int>(images.size()), pixels.data());
}

bool Texture2DArray::CreateFromPixels(int width, int height, int layers, const std::uint8_t* rgba)
{
    if (rgba == nullptr || width < 1 || height < 1 || width > maximumSize || height > maximumSize || layers < 1 || layers > maximumLayers
        || static_cast<std::size_t>(width) * height * layers * 4 > (std::size_t{256} << 20)) {
        std::cout << "[texture array] invalid layer set dimensions" << std::endl;
        return false;
    }
    Release();
    glGenTextures(1, &id_);
    owner_ = CurrentOwner();
    glBindTexture(GL_TEXTURE_2D_ARRAY, id_);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA8, width, height, layers, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glGenerateMipmap(GL_TEXTURE_2D_ARRAY);
    glBindTexture(GL_TEXTURE_2D_ARRAY, 0);
    layers_ = layers;
    return true;
}

void Texture2DArray::Bind(unsigned int textureUnit) const
{
    glActiveTexture(GL_TEXTURE0 + textureUnit);
    glBindTexture(GL_TEXTURE_2D_ARRAY, OwnerGone(owner_) ? 0 : id_);
}

} // namespace ce::gl
