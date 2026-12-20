#pragma once

#include <cstddef>
#include <cstdint>

namespace ce::gl {

// Pure sub-allocation cursor for a ring of instance data (no GL calls, unit-testable).
// A request is placed at the next aligned offset. When it no longer fits, the whole
// buffer is orphaned once (`orphan` = true) and the cursor restarts at 0; a request
// larger than the buffer grows it (`capacity` changes, `orphan` = true).
class InstanceRingCursor final {
public:
    struct Placement { std::size_t offset = 0; bool orphan = false; std::size_t capacity = 0; };

    explicit InstanceRingCursor(std::size_t capacity = 8u * 1024u * 1024u, std::size_t alignment = 64)
        : capacity_(capacity), alignment_(alignment) {}

    Placement Place(std::size_t bytes) {
        Placement placement;
        bool orphan = capacity_ == 0 || !initialised_;
        if (bytes > capacity_) { while (capacity_ < bytes) capacity_ *= 2; orphan = true; }
        std::size_t start = Align(cursor_);
        if (start + bytes > capacity_) { orphan = true; }
        if (orphan) start = 0;
        cursor_ = start + bytes;
        initialised_ = true;
        placement.offset = start;
        placement.orphan = orphan;
        placement.capacity = capacity_;
        if (orphan) ++orphanCount_;
        return placement;
    }

    [[nodiscard]] std::size_t Capacity() const noexcept { return capacity_; }
    [[nodiscard]] std::uint64_t OrphanCount() const noexcept { return orphanCount_; }

private:
    [[nodiscard]] std::size_t Align(std::size_t v) const noexcept { return (v + alignment_ - 1) / alignment_ * alignment_; }
    std::size_t capacity_;
    std::size_t alignment_;
    std::size_t cursor_ = 0;
    bool initialised_ = false;
    std::uint64_t orphanCount_ = 0;
};

} // namespace ce::gl
