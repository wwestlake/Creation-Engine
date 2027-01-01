#include "Render/GL/Texture2D.h"
#include "Diagnostics/StartupCost.h"
#include "Render/GL/Retirement.h"
#include "Diagnostics/RenderDiagnostics.h"

#include "Material/GpuTexture.h"

#include <algorithm>
#include <cstring>
#include <iostream>

#define STB_IMAGE_IMPLEMENTATION
#include <stb_image.h>

using namespace juce::gl;

namespace ce::gl {

namespace {
constexpr GLenum kBc1 = 0x83F0;   // GL_COMPRESSED_RGB_S3TC_DXT1_EXT
constexpr GLenum kBc3 = 0x83F3;   // GL_COMPRESSED_RGBA_S3TC_DXT5_EXT
constexpr GLenum kBc4 = 0x8DBB;   // GL_COMPRESSED_RED_RGTC1 (core since OpenGL 3.0)

// S3TC is an extension (universal on desktop drivers, but not core): look once per process, on the GL thread.
bool HasS3tc() {
    static const bool has = [] {
        GLint count = 0;
        glGetIntegerv(GL_NUM_EXTENSIONS, &count);
        for (GLint i = 0; i < count; ++i) {
            const auto* name = reinterpret_cast<const char*>(glGetStringi(GL_EXTENSIONS, static_cast<GLuint>(i)));
            if (name != nullptr && (std::strcmp(name, "GL_EXT_texture_compression_s3tc") == 0 || std::strcmp(name, "GL_NV_texture_compression_s3tc") == 0))
                return true;
        }
        std::cout << "[texture] the GPU driver has no S3TC: compressed colour textures are decoded on the CPU" << std::endl;
        return false;
    }();
    return has;
}
} // namespace

std::shared_ptr<CompressedLevels> SliceCompressed(const void* payload, std::size_t size, int firstLevel) {
    const auto header = material::ParseGpuTexture(payload, size);
    if (!header) return nullptr;
    auto out = std::make_shared<CompressedLevels>();
    out->format = static_cast<std::uint32_t>(header->format);
    out->fullWidth = header->width;
    out->fullHeight = header->height;
    out->totalLevels = static_cast<int>(header->levels.size());
    out->firstLevel = std::clamp(firstLevel, 0, out->totalLevels - 1);
    const auto* bytes = static_cast<const std::uint8_t*>(payload);
    for (int level = out->firstLevel; level < out->totalLevels; ++level) {
        const auto& entry = header->levels[static_cast<std::size_t>(level)];
        out->levels.emplace_back(bytes + entry.offset, bytes + entry.offset + entry.size);
        out->sizes.emplace_back(entry.width, entry.height);
    }
    return out;
}

Texture2D::~Texture2D() {
    Release();
}

Texture2D::Texture2D(Texture2D&& other) noexcept
    : id_(other.id_), owner_(other.owner_), width_(other.width_), height_(other.height_), deferred_(std::move(other.deferred_)) {
    other.id_ = 0;
}

Texture2D& Texture2D::operator=(Texture2D&& other) noexcept {
    if (this != &other) {
        Release();
        id_ = other.id_;
        owner_ = other.owner_;
        width_ = other.width_;
        height_ = other.height_;
        deferred_ = std::move(other.deferred_);
        other.id_ = 0;
    }
    return *this;
}

void Texture2D::Release() {
    if (id_ != 0) {
        Delete(Kind::texture, owner_, id_);
        id_ = 0;
    }
}

bool Texture2D::LoadFromFile(const juce::File& file, bool generateMipmaps) {
    if (!file.existsAsFile()) {
        std::cout << "[texture] file not found: " << file.getFullPathName() << std::endl;
        return false;
    }

    int width = 0;
    int height = 0;
    int channelsInFile = 0;
    // Request the file's native channel count (0) rather than forcing
    // RGBA, so a 3-channel source stays 3-channel on upload.
    stbi_uc* pixels = stbi_load(file.getFullPathName().toRawUTF8(), &width, &height, &channelsInFile, 0);
    if (pixels == nullptr) {
        std::cout << "[texture] failed to decode " << file.getFullPathName() << ": " << stbi_failure_reason()
                   << std::endl;
        return false;
    }

    UploadCurrent(width, height, channelsInFile, pixels, generateMipmaps);
    stbi_image_free(pixels);

    std::cout << "[texture] loaded " << file.getFullPathName() << " (" << width << "x" << height << ", "
               << channelsInFile << " channels)" << std::endl;
    return true;
}

bool Texture2D::LoadFromMemory(const void* data, std::size_t sizeBytes, const juce::String& debugName,
                                bool generateMipmaps) {
    if (material::IsGpuTexturePayload(data, sizeBytes)) {
        const auto levels = SliceCompressed(data, sizeBytes, 0);
        if (levels == nullptr) {
            std::cout << "[texture] " << (debugName.isNotEmpty() ? debugName : juce::String("<memory>")) << ": damaged compressed texture" << std::endl;
            return false;
        }
        UploadCompressed(*levels);
        return id_ != 0;
    }
    int width = 0;
    int height = 0;
    int channelsInFile = 0;
    stbi_uc* pixels = stbi_load_from_memory(static_cast<const stbi_uc*>(data), static_cast<int>(sizeBytes), &width,
                                             &height, &channelsInFile, 0);
    if (pixels == nullptr) {
        std::cout << "[texture] failed to decode " << (debugName.isNotEmpty() ? debugName : juce::String("<memory>"))
                   << ": " << stbi_failure_reason() << std::endl;
        return false;
    }

    UploadCurrent(width, height, channelsInFile, pixels, generateMipmaps);
    stbi_image_free(pixels);

    std::cout << "[texture] loaded " << (debugName.isNotEmpty() ? debugName : juce::String("<memory>")) << " ("
               << width << "x" << height << ", " << channelsInFile << " channels, from memory)" << std::endl;
    return true;
}

void Texture2D::CreateFromPixels(int width, int height, int channels, const std::uint8_t* pixels,
                                  bool generateMipmaps) {
    UploadCurrent(width, height, channels, pixels, generateMipmaps);
}

void Texture2D::UploadCurrent(int width, int height, int channels, const std::uint8_t* pixels,
                               bool generateMipmaps) {
    const diagnostics::StartupCost::Scope startupCost("texture upload");
    GLenum format = GL_RGB;
    switch (channels) {
        case 1:
            format = GL_RED;
            break;
        case 3:
            format = GL_RGB;
            break;
        case 4:
            format = GL_RGBA;
            break;
        default:
            std::cout << "[texture] unsupported channel count: " << channels << std::endl;
            return;
    }

    if (id_ != 0 && OwnerGone(owner_)) Release();   // made by a context that closed
    if (id_ == 0) {
        glGenTextures(1, &id_);
        owner_ = CurrentOwner();
    }

    glBindTexture(GL_TEXTURE_2D, id_);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    {
        diagnostics::RenderDiagnostics::ScopedBlock diagBlock("glTexImage2D upload", 2.0);
        glTexImage2D(GL_TEXTURE_2D, 0, static_cast<GLint>(format), width, height, 0, format, GL_UNSIGNED_BYTE, pixels);
        diagBlock.Detail(juce::String(width) + "x" + juce::String(height) + " x" + juce::String(channels) + (generateMipmaps ? " +mipmaps" : ""));
    }
    diagnostics::RenderDiagnostics::Instance().CountTextureUpload(static_cast<std::int64_t>(width) * height * channels);
    width_ = width;
    height_ = height;
    compressedFormat_ = 0;
    residentLevel_ = 0;
    residentLevels_ = 1;
    {
        const auto base = static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * static_cast<std::size_t>(channels);
        gpuBytes_ = generateMipmaps ? base * 4 / 3 : base;
    }

    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);

    if (generateMipmaps) {
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        glGenerateMipmap(GL_TEXTURE_2D);
    } else {
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    }

    glBindTexture(GL_TEXTURE_2D, 0);
}

void Texture2D::SetPixelsDeferred(int width, int height, int channels, std::vector<std::uint8_t> pixels, bool generateMipmaps) {
    if (width <= 0 || height <= 0 || (channels != 1 && channels != 3 && channels != 4)
        || pixels.size() != static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * static_cast<std::size_t>(channels))
        return;
    if (!deferred_) deferred_ = std::make_shared<Deferred>();
    const std::lock_guard<std::mutex> lock(deferred_->mutex);
    deferred_->pixels = std::move(pixels);
    deferred_->width = width;
    deferred_->height = height;
    deferred_->channels = channels;
    deferred_->mipmaps = generateMipmaps;
    deferred_->waiting = true;
    ++deferred_->revision;
}

void Texture2D::UploadDeferred() const {
    const diagnostics::StartupCost::Scope startupCost("texture upload");
    if (!deferred_ || !deferred_->waiting.load()) return;
    std::vector<std::uint8_t> pixels;
    int width = 0, height = 0, channels = 4;
    bool mipmaps = true;
    {
        const std::lock_guard<std::mutex> lock(deferred_->mutex);
        pixels.swap(deferred_->pixels);
        width = deferred_->width;
        height = deferred_->height;
        channels = deferred_->channels;
        mipmaps = deferred_->mipmaps;
        deferred_->waiting = false;
    }
    if (pixels.empty()) return;
    const_cast<Texture2D*>(this)->UploadCurrent(width, height, channels, pixels.data(), mipmaps);
}

void Texture2D::UploadCompressed(const CompressedLevels& levels) {
    const diagnostics::StartupCost::Scope startupCost("texture upload");
    if (levels.levels.empty()) return;
    const auto format = static_cast<material::GpuTextureFormat>(levels.format);
    const bool native = format == material::GpuTextureFormat::bc4 || HasS3tc();
    // A new texture object each time: redefining fewer, smaller levels in place would keep the old ones' memory.
    Release();
    glGenTextures(1, &id_);
    owner_ = CurrentOwner();
    glBindTexture(GL_TEXTURE_2D, id_);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    std::size_t bytes = 0;
    const GLenum internal = format == material::GpuTextureFormat::bc1 ? kBc1 : format == material::GpuTextureFormat::bc3 ? kBc3 : kBc4;
    for (std::size_t i = 0; i < levels.levels.size(); ++i) {
        const auto [w, h] = levels.sizes[i];
        const auto& data = levels.levels[i];
        if (native) {
            glCompressedTexImage2D(GL_TEXTURE_2D, static_cast<GLint>(i), internal, w, h, 0, static_cast<GLsizei>(data.size()), data.data());
            bytes += data.size();
        } else {
            material::GpuTextureHeader header;
            header.format = format;
            header.width = w;
            header.height = h;
            header.levels.push_back({ w, h, 0, static_cast<std::uint32_t>(data.size()) });
            const auto rgba = material::DecodeLevel(header, data.data(), data.size(), 0);
            glTexImage2D(GL_TEXTURE_2D, static_cast<GLint>(i), GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
            bytes += rgba.size();
        }
    }
    diagnostics::RenderDiagnostics::Instance().CountTextureUpload(static_cast<std::int64_t>(bytes));
    diagnostics::RenderDiagnostics::Instance().Event("texture-upload", { { "format", static_cast<int>(levels.format) }, { "native", native },
        { "levels", static_cast<int>(levels.levels.size()) }, { "fullWidth", levels.fullWidth }, { "fullHeight", levels.fullHeight },
        { "bytes", static_cast<juce::int64>(bytes) } });
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, static_cast<GLint>(levels.levels.size()) - 1);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glBindTexture(GL_TEXTURE_2D, 0);
    width_ = levels.fullWidth;
    height_ = levels.fullHeight;
    compressedFormat_ = native ? levels.format : 0;
    residentLevel_ = levels.firstLevel;
    residentLevels_ = static_cast<int>(levels.levels.size());
    gpuBytes_ = bytes;
}

void Texture2D::SetCompressedDeferred(std::shared_ptr<const CompressedLevels> levels) {
    if (levels == nullptr || levels->levels.empty()) return;
    const std::lock_guard<std::mutex> lock(pendingMutex_);
    pendingCompressed_ = std::move(levels);
    pendingWaiting_ = true;
}

void Texture2D::RequestScreenSize(float pixels) const {
    float seen = requestedPixels_.load();
    while (pixels > seen && !requestedPixels_.compare_exchange_weak(seen, pixels)) {}
}

void Texture2D::Bind(unsigned int textureUnit) const {
    UploadDeferred();
    if (pendingWaiting_.load()) {
        std::shared_ptr<const CompressedLevels> levels;
        {
            const std::lock_guard<std::mutex> lock(pendingMutex_);
            levels = std::move(pendingCompressed_);
            pendingCompressed_.reset();
            pendingWaiting_ = false;
        }
        if (levels) const_cast<Texture2D*>(this)->UploadCompressed(*levels);
    }
    glActiveTexture(GL_TEXTURE0 + textureUnit);
    glBindTexture(GL_TEXTURE_2D, OwnerGone(owner_) ? 0 : id_);
}

} // namespace ce::gl
