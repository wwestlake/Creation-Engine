#include "Render/GL/InstanceRingCursor.h"
#include <cstdio>
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); return 1; } } while (0)
int main() {
    using ce::gl::InstanceRingCursor;
    InstanceRingCursor ring(1024, 64);
    auto a = ring.Place(100);              // first use creates the storage
    CHECK(a.offset == 0 && a.orphan && a.capacity == 1024);
    auto b = ring.Place(100);              // aligned to 64, no orphan
    CHECK(b.offset == 128 && !b.orphan);
    auto c = ring.Place(64);
    CHECK(c.offset == 256 && !c.orphan);
    // 240 draws of 100 bytes per frame: orphans must be far fewer than draws (was one per draw).
    InstanceRingCursor many(8 * 1024 * 1024, 64);
    for (int i = 0; i < 240 * 3; ++i) many.Place(64 * 40);
    CHECK(many.OrphanCount() <= 2);
    // wrap: orphan once and restart at 0
    InstanceRingCursor small(256, 64);
    small.Place(200);
    auto w = small.Place(100);
    CHECK(w.orphan && w.offset == 0);
    // oversize request grows capacity
    auto g = small.Place(1000);
    CHECK(g.orphan && g.capacity >= 1000 && g.offset == 0);
    std::printf("instance ring smoke OK\n");
    return 0;
}
