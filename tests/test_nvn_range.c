#include <assert.h>
#include <stdint.h>

#include "nvn_range.h"
#include "o2n/giveback.h"

#define CHUNK O2N_GB_CHUNK
#define WINDOW (1ull << NVN_RANGE_SHIFT)
#define BASE 0x100000000ull

static uint64_t dropped;

static uint64_t uncommitted(uint64_t addr, uint64_t size)
{
    O2nNvnRangeBounds bytes = {addr, addr + size};
    O2nNvnRangeBounds hole = {dropped, dropped + CHUNK};
    return o2n_nvn_range_overlaps(bytes, hole) ? CHUNK : 0;
}

static void check(O2nNvnRangeBounds r, uint64_t lo, uint64_t hi)
{
    assert(r.lo == lo);
    assert(r.hi == hi);
}

static void cut_texture(void)
{
    const uint64_t base = BASE + 0x5000, off = 0x21000, lead = 0x350000, kept = 0x4b000;
    const uint64_t start = off + lead, end = start + kept;
    O2nNvnRangeBounds tight = o2n_nvn_range_bounds(base, 0x92d6000, start, kept, CHUNK);
    check(tight, 0x36b000, 0x3cb000);
    assert((base + tight.lo) % CHUNK == 0);
    assert((base + tight.hi) % CHUNK == 0);
    assert(tight.lo <= start && end <= tight.hi);

    /* Each complete discarded chunk before the kept mips stays outside the
       block. The first complete chunk of the next texture also stays out. */
    uint64_t first = (base + off + CHUNK - 1) & ~(CHUNK - 1);
    for (uint64_t a = first; a + CHUNK <= base + start; a += CHUNK) {
        assert(!o2n_nvn_range_overlaps(tight, (O2nNvnRangeBounds){a - base, a + CHUNK - base}));
    }
    uint64_t next = (base + end + CHUNK - 1) & ~(CHUNK - 1);
    assert(!o2n_nvn_range_overlaps(tight, (O2nNvnRangeBounds){next - base, next + CHUNK - base}));

    /* Lazy chunks can be larger than a 64 KiB giveback chunk. */
    check(o2n_nvn_range_bounds(base, 0x92d6000, start, kept, 4 * CHUNK), 0x33b000, 0x3fb000);
}

static void pool_neighbors(void)
{
    const uint64_t off = 0x220000, size = 0x4000, pool = 0xb57000;
    O2nNvnRangeBounds window = o2n_nvn_range_bounds(0, pool, off, size, WINDOW);
    O2nNvnRangeBounds tight = o2n_nvn_range_bounds(BASE, pool, off, size, CHUNK);
    O2nNvnRangeBounds cuts = {0x240000, 0x270000}, no_cuts = {0, 0};
    check(window, 0x200000, 0x400000);
    check(tight, 0x220000, 0x230000);

    /* Cut history is enough even if the bytes have already been faulted in. */
    dropped = 0;
    assert(o2n_nvn_range_prefer_tight(BASE, window, tight, cuts, uncommitted));
    assert(!o2n_nvn_range_overlaps(tight, cuts));

    /* Giveback without cut history also prevents gratuitous recommit. */
    dropped = BASE + cuts.lo;
    assert(o2n_nvn_range_prefer_tight(BASE, window, tight, no_cuts, uncommitted));
    assert(uncommitted(BASE + tight.lo, tight.hi - tight.lo) == 0);

    /* A dropped chunk the request itself needs costs the same either way. */
    dropped = BASE + off;
    assert(!o2n_nvn_range_prefer_tight(BASE, window, tight, no_cuts, uncommitted));
    dropped = 0;
    assert(!o2n_nvn_range_prefer_tight(BASE, window, tight, no_cuts, uncommitted));
}

static void pool_edges(void)
{
    /* Ordinary windows are still pool-relative, including spanning requests. */
    check(o2n_nvn_range_bounds(0, 0xb57000, 0x2000, 0x3000, WINDOW), 0, 0x200000);
    check(o2n_nvn_range_bounds(0, 0xb57000, 0x3ff000, 0x2000, WINDOW), 0x200000, 0x600000);
    check(o2n_nvn_range_bounds(0, 0xb57000, 0xb56000, 0x1000, WINDOW), 0xa00000, 0xb57000);
    check(o2n_nvn_range_bounds(0, 0x92d6000, 0x92d5000, 0x1000, WINDOW), 0x9200000, 0x92d6000);

    /* A tight range stops at the 4 KiB pool edges, even with an off-page base. */
    check(o2n_nvn_range_bounds(BASE + 0x5000, 0xb57000, 0, 0x1000, CHUNK), 0, 0xb000);
    check(o2n_nvn_range_bounds(BASE + 0x5000, 0xb57000, 0xb56000, 0x1000, CHUNK),
          0xb4b000, 0xb57000);
    check(o2n_nvn_range_bounds(BASE, 0x92d6000, 0x92d5000, 0x1000, CHUNK), 0x92d0000, 0x92d6000);
}

static void texture_pool_windows(void)
{
    const uint32_t flags = NVN_POOL_CPU_NO_ACCESS | NVN_POOL_GPU_CACHED;
    uint64_t window = o2n_nvn_range_window(flags, false, 512);
    assert(window == 0x40000);
    assert(o2n_nvn_range_window(flags, false, 0) == WINDOW);
    assert(o2n_nvn_range_window(flags, true, 512) == WINDOW);
    assert(o2n_nvn_range_window(flags | NVN_POOL_SHADER_CODE, false, 512) == WINDOW);
    assert(o2n_nvn_range_window(flags | NVN_POOL_VIRTUAL, false, 512) == WINDOW);
    assert(o2n_nvn_range_window(NVN_POOL_CPU_CACHED | NVN_POOL_GPU_CACHED, false, 512) == WINDOW);

    O2nNvnRangeBounds small = o2n_nvn_range_bounds(0, WINDOW, 0x21000, 0x4000, window);
    O2nNvnRangeBounds neighbor = o2n_nvn_range_bounds(0, WINDOW, 0x81000, 0x4000, window);
    check(small, 0, 0x40000);
    check(neighbor, 0x80000, 0xc0000);
    assert(!o2n_nvn_range_overlaps(small, neighbor));
    assert((small.lo >> NVN_RANGE_SHIFT) == (neighbor.lo >> NVN_RANGE_SHIFT));

    O2nNvnRangeBounds tight = o2n_nvn_range_bounds(BASE, WINDOW, 0x81000, 0x4000, CHUNK);
    O2nNvnRangeBounds cuts = {0x90000, 0xc0000};
    assert(o2n_nvn_range_prefer_tight(BASE, neighbor, tight, cuts, uncommitted));
    assert(!o2n_nvn_range_overlaps(tight, cuts));
}

int main(void)
{
    cut_texture();
    pool_neighbors();
    pool_edges();
    texture_pool_windows();
    return 0;
}
