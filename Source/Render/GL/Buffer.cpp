#include "Render/GL/Buffer.h"
#include "Diagnostics/RenderDiagnostics.h"
#include "Render/GL/Retirement.h"

using namespace juce::gl;

namespace ce::gl {

Buffer::~Buffer() {
    Release();
}

Buffer::Buffer(Buffer&& other) noexcept : id_(other.id_), owner_(other.owner_), sizeBytes_(other.sizeBytes_), streaming_(other.streaming_) {
    other.id_ = 0;
    other.sizeBytes_ = 0;
}

Buffer& Buffer::operator=(Buffer&& other) noexcept {
    if (this != &other) {
        Release();
        id_ = other.id_;
        owner_ = other.owner_;
        sizeBytes_ = other.sizeBytes_;
        streaming_ = other.streaming_;
        other.id_ = 0;
        other.sizeBytes_ = 0;
    }
    return *this;
}

void Buffer::Release() {
    if (id_ != 0) {
        ce::diagnostics::RenderDiagnostics::Instance().Alloc(streaming_ ? "buffer-stream" : "buffer", -static_cast<std::int64_t>(sizeBytes_));
        Delete(Kind::buffer, owner_, id_);
        id_ = 0;
        sizeBytes_ = 0;
    }
}

void Buffer::Upload(GLenum target, const void* data, std::size_t sizeBytes, GLenum usage) {
    if (id_ != 0 && OwnerGone(owner_)) Release();   // the context that made it closed; this is a new one
    if (id_ == 0) {
        glGenBuffers(1, &id_);
        owner_ = CurrentOwner();
    }
    glBindBuffer(target, id_);
    glBufferData(target, static_cast<GLsizeiptr>(sizeBytes), data, usage);
    // A re-upload replaces the old storage: count the difference (in the kind it was counted under), and name streaming buffers
    // apart from static geometry. Counting the full size on every streaming re-upload made "buffer-stream" grow by one upload per
    // frame although the driver's storage did not (free VRAM stayed flat), which read as a leak.
    auto& diagnostics = ce::diagnostics::RenderDiagnostics::Instance();
    const bool streaming = usage != GL_STATIC_DRAW;
    if (streaming != streaming_ && sizeBytes_ != 0) {
        diagnostics.Alloc(streaming_ ? "buffer-stream" : "buffer", -static_cast<std::int64_t>(sizeBytes_));
        sizeBytes_ = 0;
    }
    diagnostics.Alloc(streaming ? "buffer-stream" : "buffer", static_cast<std::int64_t>(sizeBytes) - static_cast<std::int64_t>(sizeBytes_));
    streaming_ = streaming;
    sizeBytes_ = sizeBytes;
}

void Buffer::Bind(GLenum target) const {
    glBindBuffer(target, OwnerGone(owner_) ? 0 : id_);
}

} // namespace ce::gl
