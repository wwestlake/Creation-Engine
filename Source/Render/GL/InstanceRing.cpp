#include "Render/GL/InstanceRing.h"
#include "Diagnostics/RenderDiagnostics.h"

#include <atomic>
#include <map>
#include <memory>

using namespace juce::gl;

namespace ce::gl {

namespace {
struct Ring {
    GLuint id = 0;
    std::size_t capacity = 0;
    InstanceRingCursor cursor;
};
std::atomic<std::uint64_t> gOrphans{ 0 };
// Rings are keyed by the current GL context. GL objects die with their context, so the map is
// intentionally leaked (a Buffer destructor at static teardown would call GL with no context).
std::map<const void*, std::unique_ptr<Ring>>& Rings() {
    static auto* rings = new std::map<const void*, std::unique_ptr<Ring>>();
    return *rings;
}
} // namespace

InstanceRing::Slice InstanceRing::Write(const void* data, std::size_t bytes) {
    const void* key = juce::OpenGLContext::getCurrentContext();
    auto& slot = Rings()[key];
    if (!slot) slot = std::make_unique<Ring>();
    auto& ring = *slot;
    if (ring.id != 0 && glIsBuffer(ring.id) == GL_FALSE) { ring.id = 0; ring.capacity = 0; ring.cursor = InstanceRingCursor(); } // a new context reused the address
    if (ring.id == 0) glGenBuffers(1, &ring.id);

    const auto placement = ring.cursor.Place(bytes);
    glBindBuffer(GL_ARRAY_BUFFER, ring.id);
    if (placement.orphan || ring.capacity != placement.capacity) {
        const auto before = static_cast<std::int64_t>(ring.capacity);
        glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(placement.capacity), nullptr, GL_STREAM_DRAW);
        ring.capacity = placement.capacity;
        ++gOrphans;
        diagnostics::RenderDiagnostics::Instance().Alloc("instance-ring", static_cast<std::int64_t>(ring.capacity) - before, "orphan");
    }
    glBufferSubData(GL_ARRAY_BUFFER, static_cast<GLintptr>(placement.offset), static_cast<GLsizeiptr>(bytes), data);
    return { ring.id, placement.offset };
}

std::uint64_t InstanceRing::TotalOrphans() { return gOrphans.load(); }

} // namespace ce::gl
