#include <assert.h>
#include <stdint.h>

#include "romfs_ahead.h"

#define PAGE O2N_ROMFS_AHEAD_SMALL

static O2nRomfsAhead cache;

static O2nRomfsReadPlan read_page(uint32_t chunk, uint64_t off)
{
    O2nRomfsReadPlan p = o2n_romfs_ahead_plan(&cache, chunk, off, PAGE * 4 - off, 16384);
    if (p.refill) {
        cache.pages[p.slot].stamp = ++cache.clock;
    }
    return p;
}

int main(void)
{
    for (unsigned i = 0; i < O2N_RA_PAGES; i++) {
        assert(read_page(i, 0).refill == PAGE);
    }
    assert(read_page(0, 16384).hit);
    assert(read_page(3, 0).hit);
    uint64_t clock = cache.clock;
    assert(o2n_romfs_ahead_plan(&cache, 8, 0, 12, PAGE + 1).reason == O2N_RA_LARGE);
    assert(cache.clock == clock);
    assert(read_page(16, 0).refill == PAGE);
    assert(read_page(0, 0).hit);
    assert(!read_page(1, 0).hit);
    O2nRomfsReadPlan p = read_page(0, PAGE - 3);
    assert(p.hit && p.size == 3 && p.skip == PAGE - 3);
    assert(read_page(0, PAGE).refill == PAGE);
    p = o2n_romfs_ahead_plan(&cache, 18, PAGE + 12, 7, 32);
    assert(p.size == 7 && p.refill == 19 && p.skip == 12);
    /* No publication on short refill. */
    assert(!o2n_romfs_ahead_plan(&cache, 18, PAGE + 12, 7, 32).hit);
    assert(read_page(19, 0).refill == PAGE);
    return 0;
}
