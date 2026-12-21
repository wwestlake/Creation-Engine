#pragma once

#include <JuceHeader.h>
#include "Render/GL/InstanceRingCursor.h"

#include <cstddef>
#include <cstdint>

namespace ce::gl {

// One shared GL buffer per GL context that holds every mesh's per-instance matrices.
// Replaces a glBufferData orphan per draw call (per mesh, per pass) with one orphan per
// ring wrap. GL thread only.
class InstanceRing final {
public:
    struct Slice { GLuint buffer = 0; std::size_t offset = 0; };
    // Uploads `bytes` of data and returns where it lives; the caller binds `buffer` and offsets its attribute pointers.
    static Slice Write(const void* data, std::size_t bytes);
    static std::uint64_t TotalOrphans();
    // Deletes the current context's ring. Call from the context's closing callback: a later context created at the same
    // address would otherwise find this one's buffer number and adopt (and orphan) an unrelated buffer of its own.
    static void ReleaseCurrentContext();
};

} // namespace ce::gl
