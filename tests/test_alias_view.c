#include "o2n/alias_view.h"

#include <assert.h>

int main(void)
{
    const uint64_t gib = 1ull << 30;
    uint64_t base = 5 * gib, size = 64 * gib;
    uint64_t heap = base + size - (9728ull << 20);
    uint64_t side = heap - (512ull << 20);
    uint64_t arena = side - (256ull << 20);
    assert(o2n_alias_end(heap, 0, 0) == heap);
    assert(o2n_alias_end(heap, side, 0) == side);
    uint64_t visible = o2n_alias_end(heap, side, arena) - base;
    assert(visible == arena - base);
    assert(visible < 62 * gib && visible > 32 * gib);
    assert(o2n_alias_extra(size, visible, 0) == 0);
    assert(o2n_alias_extra(size, visible, gib) == 0);
    assert(o2n_alias_extra(size, visible, size - visible) == 0);
    assert(visible - o2n_alias_extra(size, visible, 16 * gib) == 48 * gib);
    assert(o2n_alias_extra(size, visible, size) == visible);
    return 0;
}
