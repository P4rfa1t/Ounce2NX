#include <assert.h>
#include <pthread.h>
#include <stdint.h>

#include "nvn_range.h"
#include "o2n/blockkeep.h"
#include "nvn_push_buffers.h"
#include "o2n/nvn_guard.h"
#include "o2n/nvn_vmap.h"
#include "o2n/giveback.h"
#include "o2n/gpumap.h"
#include "o2n/gfx.h"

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

static void cut_edges(void)
{
    const uint64_t page = 4096;
    O2nNvnRangeBounds edges[2];
    /* Exercise every byte alignment, including a sub-page cut, a cut
       across a boundary and a cut with one or more whole chunks. */
    const uint64_t lengths[] = {1, page, 3 * page, CHUNK, CHUNK + page, 3 * CHUNK};
    for (uint64_t off = 0; off < CHUNK; off++) {
        for (unsigned k = 0; k < sizeof(lengths) / sizeof(lengths[0]); k++) {
            O2nNvnRangeBounds bytes = {BASE + off, BASE + off + lengths[k]};
            O2nNvnRangeBounds pages = o2n_nvn_range_full_chunks(bytes, page);
            O2nNvnRangeBounds whole = o2n_nvn_range_full_chunks(bytes, CHUNK);
            unsigned count = o2n_nvn_cut_edges(pages, whole, edges);
            uint64_t covered = whole.hi > whole.lo ? whole.hi - whole.lo : 0;
            for (unsigned i = 0; i < count; i++) {
                O2nNvnRangeBounds edge = edges[i];
                assert(o2n_nvn_range_contains(bytes, edge));
                assert(edge.lo < edge.hi && !(edge.lo % page) && !(edge.hi % page));
                assert(edge.lo / CHUNK == (edge.hi - 1) / CHUNK);
                assert(!o2n_nvn_range_overlaps(edge, whole));
                assert(!i || edges[i - 1].hi <= edge.lo);
                covered += edge.hi - edge.lo;
            }
            assert(covered == (pages.hi > pages.lo ? pages.hi - pages.lo : 0));
        }
    }
}

static void cut_texture(void)
{
    cut_edges();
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

static void bounded_coalescing(void)
{
    const uint64_t cap = NVN_RANGE_COALESCE_CAP;
    const uint64_t capped = 1ull << NVN_RANGE_TEXTURE_SHIFT;
    const O2nNvnRangeBounds need = {2 * CHUNK, 3 * CHUNK}, none = {0, 0};
    const O2nNvnRangeBounds pool = {0, 3 * cap};
    check(o2n_nvn_range_coalesce(need, pool, none, cap, CHUNK), need.lo, need.lo + cap);
    check(o2n_nvn_range_coalesce(need, pool, none, capped, CHUNK), need.lo, need.lo + capped);

    /* Unbacked neighbours and pool edges bound the verified run. */
    const O2nNvnRangeBounds resident = {CHUNK, 4 * CHUNK + 0x1000};
    check(o2n_nvn_range_coalesce(need, resident, none, cap, CHUNK), CHUNK, 4 * CHUNK + 0x1000);
    check(o2n_nvn_range_coalesce(need, (O2nNvnRangeBounds){0, 0}, none, cap, CHUNK),
          need.lo, need.hi);
    check(o2n_nvn_range_coalesce(need, pool, (O2nNvnRangeBounds){CHUNK, 2 * CHUNK}, cap, CHUNK),
          need.lo, need.lo + cap);
    check(o2n_nvn_range_coalesce(need, pool, (O2nNvnRangeBounds){cap, cap + CHUNK}, cap, CHUNK),
          0, cap);
    check(o2n_nvn_range_coalesce(need, pool, need, cap, CHUNK),
          need.lo, need.hi); /* cut bytes can still be resident */
    const O2nNvnRangeBounds cross = {cap - CHUNK, cap + CHUNK};
    check(o2n_nvn_range_coalesce(cross, pool, none, cap, CHUNK), cross.lo, cross.lo + cap);
    const O2nNvnRangeBounds large = {0, cap + CHUNK};
    check(o2n_nvn_range_coalesce(large, pool, none, cap, CHUNK), large.lo, large.hi);

    const O2nNvnRangeBounds off_page = {2 * CHUNK + 0x5000, 3 * CHUNK + 0x5000};
    check(o2n_nvn_range_coalesce(off_page, pool, none, cap, CHUNK), off_page.lo, off_page.lo + cap);
}

static void captured_pool_cluster(void)
{
    /* The frame 490 capture had both of these overlapping partial blocks
       in a 0x21 pool. A capped 256 KiB window covers both, across the old
       bucket boundary, even with the pool's 4 KiB-aligned tail. */
    const O2nNvnRangeBounds first = {0x31000, 0x61000}, next = {0x40000, 0x6f000};
    const O2nNvnRangeBounds resident = {0, 0x6f000}, none = {0, 0};
    const uint64_t cap = 1ull << NVN_RANGE_TEXTURE_SHIFT;
    uint32_t texture = o2n_nvn_range_texture_class(0x21, false, 0);
    assert(texture == NVN_RANGE_TEXTURE_CLASS);
    assert(o2n_nvn_range_texture_class(0x24, false, 0) == texture);
    assert(o2n_nvn_range_texture_class(0xa1, true, 0) == 0);
    assert(o2n_nvn_range_texture_class(0xa1, true, 42) == 42);
    assert(o2n_nvn_range_texture_class(0x22, false, 0) == 0);
    O2nNvnRangeBounds block = o2n_nvn_range_coalesce(first, resident, none, cap, 0x1000);
    assert(block.hi - block.lo <= cap && block.lo <= next.lo && next.hi <= block.hi);
    assert(o2n_nvn_range_class_matches(texture, texture));
    assert(!o2n_nvn_range_class_matches(texture, 0));
    assert(!o2n_nvn_range_class_matches(texture, 42));

    const O2nNvnRangeBounds hole = {0x65000, 0x6f000};
    block = o2n_nvn_range_coalesce(first, (O2nNvnRangeBounds){0x31000, hole.lo}, none, cap, 0x1000);
    assert(!o2n_nvn_range_overlaps(block, hole) && block.hi < next.hi);
    block = o2n_nvn_range_coalesce(first, resident, hole, cap, 0x1000);
    assert(!o2n_nvn_range_overlaps(block, hole) && block.hi < next.hi);
}

typedef struct {
    O2nNvnRangeBounds first, tail;
} ResidentRuns;

static O2nNvnRangeBounds resident_run(void *ctx, uint64_t off, bool padding)
{
    const ResidentRuns *runs = ctx;
    if (runs->first.lo <= off && off < runs->first.hi) {
        return runs->first;
    }
    if (padding && runs->tail.lo <= off && off < runs->tail.hi) {
        return runs->tail;
    }
    return (O2nNvnRangeBounds){0};
}

static void captured_pool_1084(void)
{
    O2nNvnSeedEdges edges = {0};
    O2nNvnRangeBounds cached;
    assert(!o2n_nvn_padding_cached(&edges, 0, &cached));
    o2n_nvn_seed_note(&edges, (O2nNvnRangeBounds){0, 4096}, false);
    assert(o2n_nvn_padding_cached(&edges, 4095, &cached));
    check(cached, 0, 4096);
    o2n_nvn_seed_note(&edges, (O2nNvnRangeBounds){4096, 8192}, true);
    assert(o2n_nvn_padding_cached(&edges, 4096, &cached));
    check(cached, 0, 0);
    assert(o2n_nvn_padding_cached(&edges, 0, &cached));
    check(cached, 0, 4096);
    assert(!o2n_nvn_padding_cached(&edges, 8192, &cached));
    const O2nNvnRangeBounds pool = {0, 0x6f000}, none = {0, 0};
    const O2nNvnRangeBounds first = {0x35000, 0x55000}, second = {0x40000, 0x6f000};
    const uint32_t flags = 0x21, texture = o2n_nvn_range_texture_class(flags, false, 0);
    const uint64_t cap = o2n_nvn_range_window(flags, false, 512), align = 0x1000;
    assert(texture && cap == 0x40000);
    assert(!o2n_nvn_range_covers(first, second, align));

    /* The resident tail is in a separate kernel query region. */
    ResidentRuns runs = {first, {0x55000, 0x6f000}};
    O2nNvnRangeBounds block = o2n_nvn_range_resident(first, pool, none, cap, align,
                                                   resident_run, &runs);
    check(block, 0x35000, 0x6f000);
    assert(!o2n_nvn_range_contains(first, block));
    /* A cap-sized ordinary block of the same size could also miss the tail. */
    assert(!o2n_nvn_range_contains((O2nNvnRangeBounds){0x15000, 0x55000}, block));
    unsigned blocks = 1, hits = 0;
    if (o2n_nvn_range_covers(block, second, align) &&
        o2n_nvn_range_class_matches(texture, texture)) {
        hits++;
    } else {
        blocks++;
    }
    assert(blocks == 1 && hits == 1);

    O2nNvnRangeBounds hole = {0x55000, 0x56000};
    runs.tail.lo = hole.hi;
    block = o2n_nvn_range_resident(first, pool, none, cap, align, resident_run, &runs);
    check(block, first.lo, first.hi);
    assert(!o2n_nvn_range_covers(block, second, align));

    /* A cut remains off-limits when its pages are still mapped. */
    runs.tail.lo = hole.lo;
    O2nNvnRangeBounds cut = {0x60000, 0x61000};
    block = o2n_nvn_range_resident(first, pool, cut, cap, align, resident_run, &runs);
    check(block, first.lo, cut.lo);
    assert(!o2n_nvn_range_overlaps(block, cut));
    assert(!o2n_nvn_range_covers(block, second, align));
}

static void coalesced_retirement(void)
{
    const O2nNvnRangeBounds merged = {0, 4 * CHUNK}, first = {0, CHUNK},
                           next = {2 * CHUNK, 3 * CHUNK};
    uint64_t returnable[1] = {0};
    assert(o2n_nvn_range_coalesce_lifetime(NULL, BASE, merged, CHUNK));
    assert(o2n_nvn_range_coalesce_lifetime(returnable, BASE, merged, CHUNK));
    o2n_nvn_range_mark(returnable, BASE, next, CHUNK);
    assert(!o2n_nvn_range_coalesce_lifetime(returnable, BASE, merged, CHUNK));
    assert(o2n_nvn_range_coalesce_lifetime(returnable, BASE, first, CHUNK));

    const uint32_t format = 1, other_format = 2;
    assert(o2n_nvn_range_class_matches(format, format));
    assert(!o2n_nvn_range_class_matches(format, 0)); /* buffer or keep_data */
    assert(!o2n_nvn_range_class_matches(format, other_format));
    assert(o2n_nvn_range_class_matches(0, format)); /* existing ordinary blocks */

    const uint64_t gpu = BASE, span = merged.hi - merged.lo;
    assert(o2n_nvn_range_owns_gpu(gpu, span, gpu + first.lo));
    assert(o2n_nvn_range_owns_gpu(gpu, span, gpu + next.lo));
    assert(!o2n_nvn_range_owns_gpu(gpu, span, gpu - 1));
    assert(!o2n_nvn_range_owns_gpu(gpu, span, gpu + span));
    O2nNvnRangeUsers users = {0};
    o2n_nvn_range_ref(&users, merged, first, true);
    o2n_nvn_range_ref(&users, merged, next, true);
    o2n_nvn_range_ref(&users, merged, first, false);
    assert(!o2n_nvn_range_unused(users));
    o2n_nvn_range_ref(&users, merged, next, false);
    assert(o2n_nvn_range_unused(users)); /* eligible for the usual idle-fence retirement */
}

static void backed_premap(void)
{
    ResidentRuns runs = {{0, CHUNK}, {CHUNK, 2 * CHUNK}};
    assert(o2n_nvn_premap_backed(2 * CHUNK, resident_run, &runs));
    runs.tail.lo += 4096;
    assert(!o2n_nvn_premap_backed(2 * CHUNK, resident_run, &runs));
    runs.tail.lo = CHUNK;
    runs.tail.hi -= 4096;
    assert(!o2n_nvn_premap_backed(2 * CHUNK, resident_run, &runs));
    assert(!o2n_nvn_premap_candidate(0x24, UINT64_MAX - 4095, 4096, CHUNK));

    O2nPremapPins pins = {0};
    for (unsigned full = 0; full < 2; full++) {
        unsigned a = o2n_nvn_pin(&pins, BASE, 2 * CHUNK);
        unsigned b = o2n_nvn_pin(&pins, BASE + 2 * CHUNK, CHUNK);
        assert(a != b && b < O2N_NVN_PREMAP_COUNT);
        assert(o2n_nvn_pinned(&pins, BASE, 4096));
        assert(!o2n_nvn_pinned(&pins, BASE - CHUNK, CHUNK));
        pins.unmapping++;
        assert(o2n_nvn_pin(&pins, BASE, CHUNK) == O2N_NVN_PREMAP_COUNT);
        uint64_t addr = full ? BASE : BASE + CHUNK;
        uint64_t size = full ? 2 * CHUNK : 4096;
        assert(o2n_nvn_pinned(&pins, addr, size));
        /* Even a partial unmap retires the entire speculative block. */
        o2n_nvn_unpin(&pins, a);
        assert(!o2n_nvn_pinned(&pins, BASE, 2 * CHUNK));
        assert(o2n_nvn_pinned(&pins, BASE + 2 * CHUNK, 4096));
        pins.unmapping--;
        o2n_nvn_unpin(&pins, b);
        assert(!o2n_nvn_pinned(&pins, BASE, 3 * CHUNK));
    }
}

static void whole_pool_premap(void)
{
    const uint64_t cap = 512u << 10;
    assert(o2n_nvn_premap_candidate(O2N_NVN_PREMAP_FLAGS, BASE, cap, cap));
    assert(!o2n_nvn_premap_candidate(O2N_NVN_LARGE_POOL_FLAGS, BASE, cap, cap));
    assert(!o2n_nvn_premap_candidate(O2N_NVN_PREMAP_FLAGS, BASE, cap + 4096, cap));
    assert(!o2n_nvn_premap_candidate(O2N_NVN_PREMAP_FLAGS, BASE + 1, cap, cap));
    assert(!o2n_nvn_premap_candidate(O2N_NVN_PREMAP_FLAGS, BASE, cap, 0));

    O2nNvnPremapBudget budget = {0};
    assert(!o2n_nvn_premap_begin(&budget, 1, 0, true));
    assert(budget.attempts == 0);
    assert(o2n_nvn_premap_limit(&budget, O2N_NVN_PREMAP_COUNT) == O2N_PM_PENDING);
    assert(o2n_nvn_premap_limit(&budget, 0) == O2N_PM_COUNT);
    assert(!o2n_nvn_premap_begin(&budget, 1, O2N_NVN_PREMAP_COUNT, false));
    for (uint32_t i = 0; i < O2N_NVN_PREMAP_COUNT; i++) {
        assert(o2n_nvn_premap_begin(&budget, 1, 0, false));
    }
    assert(!o2n_nvn_premap_begin(&budget, 1, 0, false));
    assert(o2n_nvn_premap_limit(&budget, 0) == O2N_PM_ATTEMPTS);
    assert(o2n_nvn_premap_begin(&budget, 2, 0, false));
    budget.ns = O2N_NVN_PREMAP_NS;
    assert(o2n_nvn_premap_limit(&budget, 0) == O2N_PM_TIME);
    assert(!o2n_nvn_premap_begin(&budget, 2, 0, false));
    assert(o2n_nvn_premap_begin(&budget, 3, 0, false));

    /* One published 512 KiB block covers the first small request and a
       later request that crosses the first request's end. */
    assert(o2n_nvn_premap_reusable(cap, 0, 4096, false));
    assert(o2n_nvn_premap_reusable(cap, 4096, cap - 4096, false));
    assert(!o2n_nvn_premap_reusable(cap, 4096, cap, false));
    assert(!o2n_nvn_premap_reusable(cap, cap, 1, false));
    assert(!o2n_nvn_premap_reusable(cap, 0, 4096, true));
}

static void copy_and_buffer_ranges(void)
{
    O2nNvnPinnedBuffer pin = {4096, 8192};
    assert(o2n_nvn_pinned_gpu(pin, CHUNK, BASE, CHUNK + 4096, 8192) == BASE + 4096);
    assert(o2n_nvn_pinned_gpu(pin, CHUNK, BASE, CHUNK + 12287, 1) == BASE + 12287);
    assert(!o2n_nvn_pinned_gpu(pin, CHUNK, BASE, CHUNK + 4095, 1));
    assert(!o2n_nvn_pinned_gpu(pin, CHUNK, BASE, CHUNK + 12287, 2));
    assert(!o2n_nvn_pinned_gpu(pin, CHUNK, BASE, CHUNK + 4096, UINT64_MAX));
    assert(!o2n_nvn_pinned_gpu(pin, CHUNK, BASE, UINT64_MAX, 1));
    assert(!o2n_nvn_pinned_gpu(pin, CHUNK, BASE, 0, 1));
    assert(!o2n_nvn_pinned_gpu(pin, CHUNK, BASE, CHUNK + 4096, 0));

    NvnView v = {.set = NVN_VIEW_LEVELS | NVN_VIEW_LAYERS | NVN_VIEW_FORMAT | NVN_VIEW_TARGET,
                 .nlevels = 1, .nlayers = 1, .format = NVN_FORMAT_RGBA8, .target = NVN_TARGET_2D};
    assert(o2n_nvn_copy_base_view(&v, NVN_FORMAT_RGBA8));
    v.nlevels = 0;
    assert(o2n_nvn_copy_base_view(&v, NVN_FORMAT_RGBA8));
    v.nlayers = 0;
    assert(o2n_nvn_copy_base_view(&v, NVN_FORMAT_RGBA8_SRGB));
    v.format = NVN_FORMAT_RGBA8_SRGB;
    assert(o2n_nvn_copy_base_view(&v, NVN_FORMAT_RGBA8));
    assert(!o2n_nvn_copy_base_view(&v, NVN_FORMAT_DEPTH32F));
    v.base_level = 1;
    assert(!o2n_nvn_copy_base_view(&v, NVN_FORMAT_RGBA8));
    v.base_level = 0;
    v.nlevels = 2;
    assert(!o2n_nvn_copy_base_view(&v, NVN_FORMAT_RGBA8));
    v.nlevels = 1;
    assert(o2n_nvn_copy_base_view(&v, NVN_FORMAT_RGBA8));
    v.nlayers = 2;
    assert(!o2n_nvn_copy_base_view(&v, NVN_FORMAT_RGBA8));
    v.nlayers = 1;
    v.target = NVN_TARGET_3D;
    assert(!o2n_nvn_copy_base_view(&v, NVN_FORMAT_RGBA8));
    v.target = NVN_TARGET_2D;
    v.format = NVN_FORMAT_RGBA8;
    v.min_layer = 1;
    assert(!o2n_nvn_copy_base_view(&v, NVN_FORMAT_RGBA8));
    v.min_layer = 0;
    v.set |= NVN_VIEW_SWIZZLE;
    assert(!o2n_nvn_copy_base_view(&v, NVN_FORMAT_RGBA8));
    NvnCopyRegion src = {0, 0, 0, 64, 16, 1}, dst = {0, 0, 0, 128, 32, 1};
    assert(o2n_nvn_depth_copy_step(&src, &src));
    assert(o2n_nvn_depth_copy_step(&src, &dst));
    assert(!o2n_nvn_depth_copy_step(&dst, &src));
    src.width = 96;
    assert(!o2n_nvn_depth_copy_step(&src, &dst));
    src.height = 24;
    assert(o2n_nvn_depth_copy_step(&src, &dst));
    src = (NvnCopyRegion){0, 0, 0, 960, 540, 1};
    dst = (NvnCopyRegion){0, 0, 0, 1280, 720, 1};
    assert(o2n_nvn_depth_copy_step(&src, &dst));
    for (unsigned mask = 0; mask < 16; mask++) {
        assert(o2n_nvn_depth_draw_ok(&src, &dst, mask & 1, !(mask & 2), mask & 4, mask & 8) ==
               (mask == 0));
    }
    assert(!o2n_nvn_depth_draw_ok(&src, &dst, NVN_COPY_ENGINE_2D, true, false, false));
    assert(!o2n_nvn_depth_draw_ok(&src, &dst, NVN_COPY_MIRROR_Y, true, false, false));
    dst.height++;
    assert(!o2n_nvn_depth_copy_step(&src, &dst));
    assert(!o2n_nvn_depth_draw_ok(&src, &dst, 0, true, false, false));
    src.width = src.height = 256;
    assert(o2n_nvn_depth_draw_ok(&src, &src, 0, true, false, false));

    NvnCopyRegion wide = {0, 0, 0, 348, 28, 1};
    assert(o2n_nvn_copy_2d_side(0x25, NVN_TARGET_2D, 1, 1, 1, 348, 28, &wide));
    wide.x++;
    assert(!o2n_nvn_copy_2d_side(0x25, NVN_TARGET_2D, 1, 1, 1, 348, 28, &wide));
    NvnCopyRegion r = {0, 0, 0, 41, 53, 1};
    bool verified[NVN_FORMAT_COUNT] = {0};
    for (unsigned f = 0; f < 256; f++) {
        bool allowed = f == 1 || f == 5 || f == 0x25 || f == 0x29 || f == 0x34 || f == 0x38;
        bool side = allowed || f == 0x3f;
        assert(o2n_nvn_copy_2d_side(f, NVN_TARGET_2D, 0, 1, 1, 41, 53, &r) == side);
        assert(o2n_nvn_copy_format(f) == allowed);
        assert(!o2n_nvn_copy_pair(f, f, verified));
        if (!allowed) {
            continue;
        }
        verified[f] = true;
        v.set &= ~NVN_VIEW_SWIZZLE;
        v.format = f;
        assert(o2n_nvn_copy_base_view(&v, f));
        assert(!o2n_nvn_copy_base_view(&v, f + 1));
        for (unsigned other = 0; other < 256; other++) {
            assert(o2n_nvn_copy_pair(f, other, verified) == (f == other));
            assert(o2n_nvn_copy_pair(other, other, verified) == (f == other));
        }
        verified[f] = false;
    }
    verified[NVN_FORMAT_RGBA8] = verified[NVN_FORMAT_DEPTH32F] = true;
    assert(o2n_nvn_copy_pair(NVN_FORMAT_RGBA8, NVN_FORMAT_RGBA8, verified));
    assert(o2n_nvn_copy_pair(NVN_FORMAT_DEPTH32F, NVN_FORMAT_DEPTH32F, verified));
    assert(!o2n_nvn_copy_pair(NVN_FORMAT_RGBA16F, NVN_FORMAT_RGBA16F, verified));
    assert(o2n_nvn_rgba16f_raw(&r, &r, 0));
    assert(!o2n_nvn_rgba16f_raw(&r, &r, NVN_COPY_ENGINE_2D));
    assert(!o2n_nvn_rgba16f_raw(&r, &r, NVN_COPY_LINEAR_FILTER));
    assert(!o2n_nvn_rgba16f_raw(&r, &wide, 0));
    assert(o2n_nvn_copy_2d_side(0x25, NVN_TARGET_2D, 1, 1, 1, 41, 53, &r));
    assert(!o2n_nvn_copy_2d_side(0x25, NVN_TARGET_3D, 1, 1, 1, 41, 53, &r));
    assert(!o2n_nvn_copy_2d_side(0x25, NVN_TARGET_2D, 2, 1, 1, 41, 53, &r));
    assert(!o2n_nvn_copy_2d_side(0x25, NVN_TARGET_2D, 1, 2, 1, 41, 53, &r));
    assert(!o2n_nvn_copy_2d_side(0x25, NVN_TARGET_2D, 1, 1, 2, 41, 53, &r));
    assert(!o2n_nvn_copy_2d_side(0x25, NVN_TARGET_2D, 1, 1, 1, 42, 53, &r));
    r.z = 1;
    assert(!o2n_nvn_copy_2d_side(0x25, NVN_TARGET_2D, 1, 1, 1, 41, 53, &r));

    const uint64_t small = 1ull << NVN_RANGE_TEXTURE_SHIFT;
    assert(o2n_nvn_buffer_growth(small, small, true, true) == WINDOW);
    assert(o2n_nvn_buffer_growth(0, small, true, true) == 0);
    assert(o2n_nvn_buffer_growth(small, small, false, true) == small);
    assert(o2n_nvn_buffer_growth(small, small, true, false) == small);
    assert(o2n_nvn_buffer_growth(small, WINDOW, true, true) == small);

    /* Consecutive buffer requests from a capped pool. A hole before
       the tail must stop growth even when the rest is resident. */
    const O2nNvnRangeBounds pool = {0, 3 * WINDOW}, none = {0};
    ResidentRuns runs = {{0, small}, {small, 3 * WINDOW}};
    uint64_t cap = o2n_nvn_buffer_growth(small, small, true, true);
    check(o2n_nvn_range_resident(runs.first, pool, none, cap, 4096, resident_run, &runs),
          0, WINDOW);
    runs.tail.lo += 4096;
    check(o2n_nvn_range_resident(runs.first, pool, none, cap, 4096, resident_run, &runs),
          0, small);

    uint64_t bits[2] = {0};
    O2nNvnRangeBounds span = {63 * CHUNK, 64 * CHUNK};
    assert(o2n_nvn_range_mark(bits, BASE + 4096, span, CHUNK));
    assert(bits[0] == (1ull << 63) && bits[1] == 1);
    assert(!o2n_nvn_range_mark(bits, BASE + 4096, span, CHUNK));
    span.hi += CHUNK;
    assert(o2n_nvn_range_mark(bits, BASE + 4096, span, CHUNK));
    assert(bits[1] == 3);
}

static void permanent_blocks(void)
{
    O2nNvnWindowPins pins = {0};
    O2nNvnRangeBounds b = {WINDOW - 4096, WINDOW + 65536};
    uint64_t off = WINDOW - 128;
    o2n_nvn_pin_block(&pins, b, BASE, off, 256, true);
    assert(o2n_nvn_window_gpu(&pins, off, 256) == BASE + 3968);
    for (unsigned i = 0; i < 256; i++) {
        uint64_t start = WINDOW + i * 256;
        o2n_nvn_pin_block(&pins, b, BASE, start, 128, true);
        assert(o2n_nvn_window_gpu(&pins, start, 128) == BASE + 4096 + i * 256);
    }
    assert(!pins.gpu[1]);
    assert(!o2n_nvn_window_gpu(&pins, b.lo - 1, 1));
    assert(!o2n_nvn_window_gpu(&pins, b.hi - 1, 2));
    assert(!o2n_nvn_window_gpu(&pins, off, 0));
    assert(!o2n_nvn_window_gpu(&pins, off, UINT64_MAX));
    pins = (O2nNvnWindowPins){0};
    o2n_nvn_pin_block(&pins, b, 0, off, 256, true);
    o2n_nvn_pin_block(&pins, b, UINT64_MAX, off, 256, true);
    o2n_nvn_pin_block(&pins, b, BASE, b.lo - 1, 1, true);
    o2n_nvn_pin_block(&pins, b, BASE, b.hi - 1, 2, true);
    o2n_nvn_pin_block(&pins, b, BASE, off, 0, true);
    assert(!pins.gpu[0]);
    o2n_nvn_pin_block(&pins, b, BASE, off, 256, false);
    assert(!o2n_nvn_window_gpu(&pins, off - 1, 1));
    assert(!o2n_nvn_window_gpu(&pins, off, 257));
    assert(o2n_nvn_window_gpu(&pins, off, 256) == BASE + 3968);
    o2n_nvn_pin_block(&pins, b, BASE * 2, off + 256, 64, false);
    assert(!o2n_nvn_window_gpu(&pins, off, 320));
    assert(o2n_nvn_window_gpu(&pins, off + 256, 64) == BASE * 2 + 4224);
}

static bool low_span(uint64_t addr)
{
    return addr >= WINDOW && addr < WINDOW + CHUNK;
}

static void export_recovery(void)
{
    O2nNvnExportFailures a = {0}, b = {0};
    o2n_nvn_export_result(&a, O2N_NVN_EXPORT_POOL, false);
    o2n_nvn_export_result(&a, O2N_NVN_EXPORT_POOL, false);
    assert(a.pending == 1);
    uint64_t range = o2n_nvn_buffer_export(4096, 8192);
    o2n_nvn_export_result(&b, range, false);
    o2n_nvn_export_mapped(&a, 0, 0x200000, 0x200000);
    assert(!a.pending && b.pending == 1);
    o2n_nvn_export_mapped(&b, 4096, 8192, 0x200000);
    assert(b.pending == 1);
    o2n_nvn_export_mapped(&b, 0, 12288, 0x200000);
    assert(!b.pending);
    o2n_nvn_export_result(&a, o2n_nvn_texture_export(5, 1), false);
    o2n_nvn_export_result(&a, o2n_nvn_texture_export(5, 2), true);
    o2n_nvn_export_mapped(&a, 0, 0x200000, 0x200000);
    assert(a.pending == 1);
    o2n_nvn_export_result(&b, O2N_NVN_EXPORT_POOL, false);
    o2n_nvn_export_finish(&a);
    assert(!a.pending && b.pending == 1);
    o2n_nvn_export_finish(&b);
    assert(!b.pending);

    /* Epoch changes invalidate the old query, including a previous miss. */
    for (unsigned i = 0; i < 6; i++) {
        assert(!o2n_nvn_pool_export_result(&a, 0x1759, true, false));
        assert(!a.pending);
    }
    assert(o2n_nvn_pool_export_result(&a, 0x1759, false, false));
    assert(a.pending == 1);
    assert(!o2n_nvn_pool_export_result(&a, 0x1759, true, false));
    assert(!a.pending);

    /* Pool 820 recovered through a range block, not a whole-block retry. */
    assert(o2n_nvn_pool_export_result(&a, 0x10801, false, false));
    o2n_nvn_export_result(&a, o2n_nvn_buffer_export(0x1000, 0x155000), false);
    o2n_nvn_export_mapped(&a, 0, 0x155000, 0x156000);
    assert(a.pending == 2);
    o2n_nvn_export_mapped(&a, 0x1000, 0x156000, 0x156000);
    assert(a.pending == 1);
    o2n_nvn_export_mapped(&a, 0, 0x156000, 0x156000);
    assert(!a.pending);
}

static void compressed_mip_copy(void)
{
    /* BC5 1024x1024 L4..10 into 64x64 L0..6 at the end of a 2 MiB pool. */
    const uint64_t offsets[] = {0, 0x1000, 0x1400, 0x1600, 0x1800, 0x1a00, 0x1c00};
    for (unsigned i = 0; i < 7; i++) {
        NvnCopyRegion r = {0, 0, 0, 64 >> i, 64 >> i, 1};
        O2nNvnCopyMip src, dst;
        assert(o2n_nvn_copy_mip(&src, 1024, 1024, i + 4, 4, 4, 16, 4, 0x155e00, &r));
        assert(o2n_nvn_copy_mip(&dst, 64, 64, i, 4, 4, 16, 1, 0x1e00, &r));
        assert(dst.offset == offsets[i]);
        assert(dst.offset + dst.bytes <= 0x1e00);
        assert(0x1fc600 + dst.offset + dst.bytes <= 0x200000);
        assert(o2n_nvn_copy_whole_mip(&src, &dst, &r, &r, 4, 4));
        assert(!o2n_nvn_copy_mip(&dst, 64, 64, i, 4, 4, 16, 1, offsets[i] + dst.bytes - 1, &r));
        r.height++;
        assert(!o2n_nvn_copy_mip(&dst, 64, 64, i, 4, 4, 16, 1, 0x1e00, &r));
    }
    NvnCopyRegion partial = {4, 0, 0, 60, 64, 1};
    O2nNvnCopyMip m;
    assert(o2n_nvn_copy_mip(&m, 64, 64, 0, 4, 4, 8, 1, 0x800, &partial));
    assert(!o2n_nvn_copy_whole_mip(&m, &m, &partial, &partial, 4, 4));
    partial.x = -1;
    assert(!o2n_nvn_copy_mip(&m, 64, 64, 0, 4, 4, 8, 1, 0x800, &partial));
}

static void failed_offsets(void)
{
    uint64_t limit = 4 * WINDOW;
    /* After a failed pool, only ResetCounter may carry a dummy zero address. */
    assert(!(o2n_nvn_report_writes(true, 1) && o2n_nvn_bad_offset(0, limit, low_span)));
    assert(o2n_nvn_report_writes(true, 0) && o2n_nvn_bad_offset(0, limit, low_span));
    assert(o2n_nvn_report_writes(false, 1) && o2n_nvn_bad_offset(0, limit, low_span));
    assert(!o2n_nvn_bad_offset(17, 0, low_span));
    assert(o2n_nvn_bad_offset(0, limit, low_span));
    assert(o2n_nvn_bad_offset(limit - 1, limit, low_span));
    assert(!o2n_nvn_bad_offset(limit, limit, low_span));
    assert(!o2n_nvn_bad_offset(BASE, limit, low_span));
    assert(!o2n_nvn_bad_offset(WINDOW, limit, low_span));
    assert(!o2n_nvn_bad_offset(WINDOW + CHUNK - 1, limit, low_span));
    assert(o2n_nvn_bad_offset(WINDOW + CHUNK, limit, low_span));

    O2nNvnInvalid s = {0};
    o2n_nvn_invalid_vertex(&s, 15, true);
    assert(o2n_nvn_skip_work(&s, false, false));
    assert(!o2n_nvn_skip_work(&s, true, false));
    o2n_nvn_invalid_buffer(&s, 4, 15, true, true);
    assert(!o2n_nvn_invalid_used(&s, 4, 1u << 16));
    assert(o2n_nvn_invalid_used(&s, 4, 1u << 31));
    o2n_nvn_invalid_buffer(&s, 4, 15, false, true);
    o2n_nvn_invalid_vertex(&s, 15, false);
    o2n_nvn_invalid_buffer(&s, 4, 15, false, false);
    assert(o2n_nvn_skip_work(&s, false, false));
    o2n_nvn_invalid_buffer(&s, 5, 0, false, true);
    o2n_nvn_invalid_buffer(&s, 4, 15, true, o2n_nvn_bad_offset(BASE, limit, low_span));
    assert(!o2n_nvn_skip_work(&s, false, false));
    assert(o2n_nvn_skip_work(&s, true, false));
    o2n_nvn_invalid_buffer(&s, 5, 0, false, false);
    assert(!o2n_nvn_skip_work(&s, true, false));
    assert(o2n_nvn_skip_work(&s, false, true));
    assert(!o2n_nvn_skip_work(&s, false, false));
}

static void low_compute_reads(void)
{
    const uint64_t failed = 0x780000, dummy = BASE + 0x2000;
    uint64_t binding[2] = {0, 0};
    assert(!o2n_nvn_bad_compute_buffer(binding, failed, low_span));
    binding[1] = 48;
    assert(o2n_nvn_bad_compute_buffer(binding, 0, low_span));
    binding[0] = 0x1000;
    assert(!o2n_nvn_bad_compute_buffer(binding, 0, low_span));
    assert(o2n_nvn_bad_compute_buffer(binding, failed, low_span));
    binding[0] = WINDOW;
    assert(!o2n_nvn_bad_compute_buffer(binding, failed, low_span));
    binding[0] = BASE;
    assert(!o2n_nvn_bad_compute_buffer(binding, failed, low_span));

    /* Only declared rows have address semantics. A missing base with
       nonzero size must fail without calling the resolver. */
    uint64_t push[64] = {0};
    push[1] = 48;
    assert(o2n_push_buffers((uint8_t *)push, sizeof(push), 0x11, NULL, NULL));
    push[O2N_PUSH_BUFFER_BLOCK / 8 + 1] = 48;
    assert(!o2n_push_buffers((uint8_t *)push, sizeof(push), 0x11, NULL, NULL));
    /* Buffer and layered TICs share the same address bits. */
    for (unsigned image = 0; image < 2; image++) {
        O2nNvnInvalid state = {0};
        uint32_t tic[8] = {0, 0x1000, 0xffe00000u};
        assert(o2n_nvn_tic_address(tic) == 0x1000);
        assert(o2n_nvn_bad_binding(1, image, dummy, tic, 0, low_span));
        bool bad = o2n_nvn_bad_binding(1, image, dummy, tic, failed, low_span);
        assert(o2n_nvn_skip_work(&state, true, bad));
        assert(o2n_nvn_skip_work(&state, false, bad));
        tic[1] = failed - 1;
        assert(o2n_nvn_bad_binding(1, image, dummy, tic, failed, low_span));
        tic[1] = WINDOW + 0x1000;
        assert(!o2n_nvn_bad_binding(1, image, dummy, tic, failed, low_span));
        tic[1] = 0x1000;
        tic[2] |= 1;
        assert(!o2n_nvn_bad_binding(1, image, dummy, tic, failed, low_span));
    }
    for (unsigned storage = 0; storage < 2; storage++) {
        O2nNvnInvalid state = {0};
        o2n_nvn_invalid_buffer(&state, 5, 3, storage, o2n_nvn_bad_offset(0x1000, failed, low_span));
        assert(o2n_nvn_skip_work(&state, true, false));
        assert(!o2n_nvn_skip_work(&state, false, false));
        o2n_nvn_invalid_buffer(&state, 5, 3, storage,
                               o2n_nvn_bad_offset(BASE + 0x1000, failed, low_span));
        assert(!o2n_nvn_skip_work(&state, true, false));
    }
}

static void cleared_descriptors(void)
{
    const uint64_t dummy = BASE + 0x2000;
    uint32_t tic[8] = {0};
    assert(!o2n_nvn_tic_empty(NULL));
    assert(o2n_nvn_tic_empty(tic));
    assert(o2n_nvn_bad_binding(0, false, dummy, tic, 0, low_span));
    for (unsigned i = 0; i < 8; i++) {
        tic[i] = 1;
        assert(!o2n_nvn_tic_empty(tic));
        tic[i] = 0;
    }
    /* Restored slot zero may be sampled with any sampler, never stored to. */
    tic[1] = (uint32_t)dummy;
    tic[2] = (uint32_t)(dummy >> 32);
    assert(!o2n_nvn_tic_empty(tic));
    assert(!o2n_nvn_bad_binding(0, false, dummy, tic, 0, low_span));
    assert(!o2n_nvn_bad_binding(7u << 20, false, dummy, tic, 0, low_span));
    assert(o2n_nvn_bad_binding(0, true, dummy, tic, 0, low_span));
    assert(o2n_nvn_bad_binding(524287, false, dummy, tic, 0, low_span));
    /* A healed image with a zero low word is live. */
    tic[1] = 0;
    assert(!o2n_nvn_tic_empty(tic));
    assert(!o2n_nvn_bad_binding(524287, true, dummy, tic, 0, low_span));
}

static void missing_images(void)
{
    O2nNvnInvalid state = {0};
    const uint64_t dummy = BASE + 0x2000;
    const uint64_t handle = (17u << 20) | 579u;
    uint32_t tic[8] = {0};
    assert(o2n_nvn_bad_binding(handle, true, dummy, NULL, 0, low_span));
    assert(o2n_nvn_bad_binding(handle, true, dummy, tic, 0, low_span));
    tic[1] = 0x2000;
    tic[2] = 1;
    assert(o2n_nvn_bad_binding(0, true, dummy, tic, 0, low_span));
    assert(!o2n_nvn_bad_binding(0, false, dummy, tic, 0, low_span));
    assert(o2n_nvn_bad_binding(handle, false, dummy, tic, 0, low_span));
    /* Compute and fragment stores must both reject a placeholder. */
    for (unsigned compute = 0; compute < 2; compute++) {
        assert(o2n_nvn_skip_work(&state, compute, o2n_nvn_bad_binding(handle, true, dummy, tic, 0, low_span)));
    }
    /* Same handle, healed descriptor. Layout bits do not form an address. */
    tic[1] = 0;
    tic[2] = 0xffe00000u;
    assert(o2n_nvn_bad_binding(handle, true, dummy, tic, 0, low_span));
    tic[2] |= 1;
    assert(o2n_nvn_tic_address(tic) == BASE);
    assert(!o2n_nvn_bad_binding(handle, false, 0, tic, 0, low_span));
    assert(!o2n_nvn_bad_binding(handle, true, dummy, tic, 0, low_span));
    assert(!o2n_nvn_bad_binding(handle, false, dummy, tic, 0, low_span));
    tic[1] = tic[2] = UINT32_MAX;
    assert(o2n_nvn_bad_binding(handle, true, dummy, tic, 0, low_span));
}

static void virtual_extent(void)
{
    const uint64_t page = O2N_VMAP_PAGE, lo = 1, hi = 2 * page - 1;
    O2nVmapRun a = {.size = page, .pslot = 1};
    O2nVmapRun b = {.voff = page, .size = page, .pslot = 2};
    uint64_t covered = 0;
    assert(o2n_vmap_image_part(&b, lo, hi, false, true, 2, 2, page, &covered));
    assert(covered == page - 1);
    assert(o2n_vmap_image_part(&a, lo, hi, false, true, 1, 1, page, &covered));
    assert(covered == hi - lo);
    covered = 0;
    assert(o2n_vmap_image_part(&a, lo, hi, false, true, 1, 1, page, &covered));
    assert(covered < hi - lo); /* copied TIC, second page removed */
    assert(!o2n_vmap_image_part(&b, lo, hi, false, false, 2, 2, page, &covered));
    assert(!o2n_vmap_image_part(&b, lo, hi, true, true, 2, 2, page, &covered));
    assert(!o2n_vmap_image_part(&b, lo, hi, false, true, 2, 3, page, &covered));
    assert(!o2n_vmap_image_part(&b, lo, hi, false, true, 2, 2, page - 1, &covered));
    assert(covered == page - 1);
}

/* Hold both claims until both contenders have reported their result.
   A failed pin can transiently veto retirement, but both cannot succeed. */
enum { WINREL_ROUNDS = 4096 };
typedef struct {
    O2nPremapPins pins;
    atomic_uint start, ready, release, done;
    bool pinned;
} PinRace;

static void *window_lookup(void *arg)
{
    PinRace *r = arg;
    for (unsigned i = 1; i <= WINREL_ROUNDS; i++) {
        while (atomic_load(&r->start) != i) {
        }
        unsigned pin = o2n_nvn_pin(&r->pins, BASE, CHUNK);
        r->pinned = pin != O2N_NVN_PREMAP_COUNT;
        atomic_store(&r->ready, i);
        while (atomic_load(&r->release) != i) {
        }
        if (r->pinned) {
            o2n_nvn_unpin(&r->pins, pin);
        }
        atomic_store(&r->done, i);
    }
    return NULL;
}

static void overlapping_lookups(void)
{
    PinRace r = {0};
    pthread_t thread;
    O2nNvnRangeBounds bytes = {BASE, BASE + WINDOW};
    assert(!pthread_create(&thread, NULL, window_lookup, &r));
    for (unsigned i = 1; i <= WINREL_ROUNDS; i++) {
        atomic_store(&r.start, i);
        unsigned adjacent = o2n_nvn_pin(&r.pins, bytes.hi, CHUNK);
        while (atomic_load(&r.ready) != i) {
        }
        assert(r.pinned && adjacent < O2N_NVN_PREMAP_COUNT);
        assert(o2n_nvn_pinned(&r.pins, bytes.hi, CHUNK));
        o2n_nvn_unpin(&r.pins, adjacent);
        /* Releasing the adjacent claim must leave the first lookup intact. */
        assert(!o2n_nvn_winrel_begin(&r.pins, bytes, (O2nNvnRangeUsers){0}, false, true));
        atomic_store(&r.release, i);
        while (atomic_load(&r.done) != i) {
        }
        assert(o2n_nvn_winrel_begin(&r.pins, bytes, (O2nNvnRangeUsers){0}, false, true));
        o2n_nvn_winrel_end(&r.pins);
    }
    assert(!pthread_join(thread, NULL));
}

static void window_pin_race(void)
{
    PinRace r = {0};
    pthread_t thread;
    O2nNvnRangeBounds bytes = {BASE, BASE + WINDOW};
    assert(!pthread_create(&thread, NULL, window_lookup, &r));
    for (unsigned i = 1; i <= WINREL_ROUNDS; i++) {
        atomic_store(&r.start, i);
        bool claimed = o2n_nvn_winrel_begin(&r.pins, bytes, (O2nNvnRangeUsers){0}, false, true);
        while (atomic_load(&r.ready) != i) {
        }
        assert(!claimed || !r.pinned);
        if (claimed) {
            o2n_nvn_winrel_end(&r.pins);
        }
        atomic_store(&r.release, i);
        while (atomic_load(&r.done) != i) {
        }
        assert(!r.pins.unmapping && !o2n_nvn_pinned(&r.pins, BASE, WINDOW));
    }
    assert(!pthread_join(thread, NULL));
}

static void pool_failure_safety(void)
{
    const uint64_t end = 1ull << 40;
    /* Elliot map load: reject a missing base even before failed_pool()
       publishes its high-water mark. Preserve a real low mapping. */
    const uint32_t tic[8] = {0, 0x525000};
    assert(!o2n_nvn_image_address(0, tic[1], CHUNK));
    assert(!o2n_nvn_tic_valid(o2n_nvn_tic_address(tic), o2n_nvn_tic_limit(0), low_span));
    assert(o2n_nvn_bad_binding(1, false, 0, tic, o2n_nvn_tic_limit(2 * WINDOW), low_span));
    assert(o2n_nvn_tic_valid(WINDOW, o2n_nvn_tic_limit(0), low_span));
    assert(!o2n_nvn_image_address(0, 0xd0000, CHUNK));
    assert(!o2n_nvn_image_address(UINT64_MAX, 0xd0000, CHUNK));
    assert(!o2n_nvn_image_address(end - CHUNK, CHUNK, CHUNK));
    assert(!o2n_nvn_image_address(end - CHUNK, 1, CHUNK));
    assert(o2n_nvn_image_address(BASE, 0xd0000, CHUNK) == BASE + 0xd0000);
    assert(o2n_nvn_image_address(end - CHUNK, 0, CHUNK) == end - CHUNK);
    assert(o2n_nvn_tic_limit(0) == 1ull << 32);
    assert(o2n_nvn_tic_limit(2 * WINDOW) > 0xd0000);
    assert(!o2n_nvn_pool_retry_due(0, UINT64_MAX));
    for (uint32_t call = 0; call < 2964; call++) {
        assert(!o2n_nvn_pool_retry_due(3000, call));
    }
    assert(o2n_nvn_pool_retry_due(3000, 3000));
    assert(o2n_nvn_opaque_texture_op(0xdeb80000));
    assert(o2n_nvn_opaque_texture_op(0xddb80000));
    assert(o2n_nvn_opaque_texture_op(0xdf500000));
    assert(o2n_nvn_opaque_texture_op(0xeb100000));
    assert(!o2n_nvn_opaque_texture_op(0xeb180000));
    assert(!o2n_nvn_opaque_texture_op(0xdf480000));
    assert(!o2n_nvn_opaque_texture_op(0xc0380000));
}

static void mip_and_inline_copies(void)
{
    const NvnCopyRegion whole = {.width = 128, .height = 128, .depth = 1};
    O2nNvnCopyMip src, dst;
    assert(o2n_nvn_copy_mip(&src, 128, 128, 0, 4, 4, 8, 2, 1u << 20, &whole));
    assert(o2n_nvn_copy_mip(&dst, 256, 256, 1, 4, 4, 8, 3, 1u << 20, &whole));
    assert(src.offset == 0 && dst.offset == 32768 && src.bytes == 8192);
    assert(o2n_nvn_copy_whole_mip(&src, &dst, &whole, &whole, 4, 4));
    assert(o2n_nvn_copy_inline_fill(BASE, 20u << 10));
    assert(o2n_nvn_copy_inline_fill(BASE, O2N_COPY_INLINE_FILL_MAX));
    assert(!o2n_nvn_copy_inline_fill(BASE, O2N_COPY_INLINE_FILL_MAX + 4));
    assert(!o2n_nvn_copy_inline_fill(0, 4));
    assert(!o2n_nvn_copy_inline_fill(BASE + 1, 4));
    assert(!o2n_nvn_copy_inline_fill(BASE, 0));
    assert(!o2n_nvn_copy_inline_fill(BASE, 6));
}

static void private_compression(void)
{
    const uint32_t flags = NVN_POOL_GPU_CACHED | NVN_POOL_CPU_NO_ACCESS | NVN_POOL_COMPRESSIBLE;
    /* The original allocation fits exactly. Its offset and size need
       not accommodate a compressed 64 KiB page in the pool. */
    assert(o2n_nvn_own_candidate(HW_SIZE, flags, 4096, 61440, 65536));
    assert(o2n_nvn_own_candidate(HW_MAPPING, flags, 0, 65536, 65536));
    assert(!o2n_nvn_own_candidate(HW_CPU, flags, 0, 65536, 65536));
    assert(!o2n_nvn_own_candidate(HW_STORE, flags, 0, 65536, 65536));
    assert(!o2n_nvn_own_candidate(HW_FORMAT, flags, 0, 65536, 65536));
    assert(!o2n_nvn_own_candidate(HW_SIZE, flags | NVN_POOL_CPU_CACHED, 0, 65536, 65536));
    assert(!o2n_nvn_own_candidate(HW_SIZE, flags | NVN_POOL_VIRTUAL, 0, 65536, 65536));
    assert(!o2n_nvn_own_candidate(HW_SIZE, flags, 4097, 61440, 65536));
    assert(!o2n_nvn_own_candidate(HW_SIZE, flags, UINT64_MAX, 1, 65536));

    /* A cached or uncached pointer can outlive initialization. Neither
       an untouched range nor a later layout failure grants exclusivity. */
    const uint32_t cpu[] = {NVN_POOL_CPU_CACHED, NVN_POOL_CPU_UNCACHED, 0};
    for (unsigned i = 0; i < sizeof(cpu) / sizeof(cpu[0]); ++i) {
        uint32_t pool = (flags & ~NVN_POOL_CPU_NO_ACCESS) | cpu[i];
        assert(!o2n_nvn_own_candidate(HW_CPU, pool, 0, CHUNK, CHUNK));
        assert(!o2n_nvn_own_candidate(HW_SIZE, pool, 0, CHUNK, CHUNK));
        assert(!o2n_nvn_own_candidate(HW_MAPPING, pool, 0, CHUNK, CHUNK));
    }
    assert(!o2n_nvn_own_conflict(4096, 4096, 0, 4096));
    assert(!o2n_nvn_own_conflict(4096, 4096, 8192, 4096));
    assert(o2n_nvn_own_conflict(4096, 4096, 4096, 4096));
    assert(o2n_nvn_own_conflict(4096, 4096, 0, 4097));
    assert(o2n_nvn_own_conflict(4096, 4096, 8191, 1));
    assert(o2n_nvn_own_conflict(4096, 4096, -1, 1));
    assert(o2n_nvn_own_conflict(4096, 4096, 0, 0));

    const uint32_t mib = 1u << 20;
    assert(o2n_nvn_own_room(mib, 15 * mib, 16 * mib, 129 * mib));
    assert(!o2n_nvn_own_room(mib, 15 * mib + 1, 16 * mib, 129 * mib));
    assert(!o2n_nvn_own_room(mib, 15 * mib, 16 * mib, 129 * mib - 1));
    assert(!o2n_nvn_own_room(mib, 0, 0, 129 * mib));
}

int main(void)
{
    private_compression();
    /* The CPU-pool reclaim path must still see speculative GPU pins. */
    O2nPremapPins pool_pins = {0};
    unsigned pin = o2n_nvn_pin(&pool_pins, BASE, WINDOW);
    assert(pin < O2N_NVN_PREMAP_COUNT);
    assert(o2n_nvn_pinned(&pool_pins, BASE + CHUNK, CHUNK));
    assert(!o2n_nvn_pinned(&pool_pins, BASE + WINDOW, CHUNK));
    o2n_nvn_unpin(&pool_pins, pin);
    assert(!o2n_nvn_pinned(&pool_pins, BASE + CHUNK, CHUNK));
    pool_failure_safety();
    window_pin_race();
    overlapping_lookups();
    virtual_extent();
    export_recovery();
    compressed_mip_copy();
    assert(!o2n_bk_in_heap(BASE, 0, BASE, 4096));
    assert(!o2n_bk_in_heap(BASE, 8192, BASE - 1, 4096));
    assert(o2n_bk_in_heap(BASE, 8192, BASE + 4096, 4096));
    assert(!o2n_bk_in_heap(BASE, 8192, BASE + 4096, 4097));
    assert(!o2n_bk_in_heap(BASE, 8192, UINT64_MAX, 4096));
    O2nBlockKeep cache = {0};
    int index = o2n_bk_add(&cache, BASE, 4096, 3, &cache, BASE);
    assert(index >= 0 && o2n_bk_find(&cache, BASE, 4096, 3) == index);
    assert(o2n_bk_find(&cache, BASE, 4096, 2) < 0);
    assert(o2n_bk_find(&cache, BASE + 4096, 4096, 3) < 0);
    assert(o2n_bk_find(&cache, BASE, 8192, 3) < 0);
    assert(!o2n_bk_room(&cache, 4096, 4096));
    o2n_bk_remove(&cache, index);
    assert(!cache.n && !cache.bytes);
    uint32_t dirty = 0x80000003u;
    assert(o2n_nvn_observe_slots(0x80000006u, &dirty, false) == 0x80000002u);
    assert(!o2n_nvn_observe_slots(UINT32_MAX, &dirty, false));
    assert(o2n_nvn_observe_slots(7, &dirty, true) == 7 && !dirty);
    mip_and_inline_copies();
    failed_offsets();
    assert(o2n_nvn_batch_cap(0, 32, 32, true, true) == 0);
    assert(o2n_nvn_batch_cap(524288, 32, 32, true, true) == 1048576);
    assert(o2n_nvn_batch_cap(524288, 32, 32, true, false) == 524288);
    assert(o2n_nvn_batch_cap(524288, 33, 32, true, true) == 524288);
    assert(o2n_nvn_batch_cap(524288, 0, 65537, true, true) == 524288);
    permanent_blocks();
    /* Repeated GetAddress and uniform sub-binds in one retired-pool
       window. Never authorize a gap, a stand-in or a stale pool. */
    O2nNvnWindowPins pins = {0};
    unsigned calls = 0;
    NvnPool pool = {.size = WINDOW, .flags = NVN_POOL_CPU_UNCACHED | NVN_POOL_GPU_CACHED};
    uint8_t storage[1];
    pool.mem = storage;
    for (unsigned frame = 0; frame < 1000; frame++) {
        for (unsigned i = 0; i < 32; i++) {
            uint64_t off = 65536 * i, gpu = BASE + i * 131072;
            NvnBuf b = {.pool = &pool, .off = off, .size = 512};
            uint64_t addr = o2n_nvn_window_gpu(&pins, off, b.size);
            if (!addr) {
                calls++;
                o2n_nvn_window_pin(&pins, off, b.size, gpu);
                addr = gpu;
            }
            assert(o2n_nvn_buffer_address(&b, addr, false) == gpu);
            assert(o2n_nvn_window_gpu(&pins, off + 256, 48) == gpu + 256);
            assert(!o2n_nvn_window_gpu(&pins, off + 511, 2));
            assert(!o2n_nvn_window_gpu(&pins, off, UINT64_MAX));
        }
    }
    assert(calls == 32);
    for (unsigned i = 32; i < O2N_NVN_WINDOW_PINS; i++) {
        o2n_nvn_window_pin(&pins, 1024 * i + 512, 512, BASE + 1024 * i + 512);
    }
    o2n_nvn_window_pin(&pins, 2048, 512, BASE + 2048);
    assert(!o2n_nvn_window_gpu(&pins, 2048, 1));
    assert(o2n_nvn_window_gpu(&pins, 0, 512) == BASE);
    pins = (O2nNvnWindowPins){0};
    o2n_nvn_window_pin(&pins, 0, 512, 0);
    assert(!o2n_nvn_window_gpu(&pins, 0, 1));
    missing_images();
    cleared_descriptors();
    low_compute_reads();
    copy_and_buffer_ranges();
    const uint64_t mib = 1ull << 20;
    assert(o2n_gpu_map_admission(0, 6304 * 1024, CHUNK, 32 * mib, 4 * mib, true) == 4 * mib);
    assert(o2n_gpu_map_admission(0, 12 * mib, 8 * mib, 32 * mib, 4 * mib, true) == 4 * mib);
    assert(o2n_gpu_map_admission(1, 12 * mib, 8 * mib, 32 * mib, 4 * mib, true) == 32 * mib);
    assert(o2n_gpu_map_admission(0, 16 * mib, 9 * mib, 32 * mib, 4 * mib, true) == 32 * mib);
    assert(o2n_gpu_map_admission(0, 16 * mib, CHUNK, 32 * mib, 4 * mib, false) == 32 * mib);
    assert(o2n_gpu_map_admission(0, 40 * mib, CHUNK, 32 * mib, 4 * mib, true) == 32 * mib);
    assert(o2n_gpu_map_admission(1, 0, CHUNK, 32 * mib, 4 * mib, true) == 32 * mib);
    O2nGpuMapBurst burst = {0};
    assert(o2n_gpu_map_pass_more(&burst, 0, 4 * mib) == 4 * mib);
    assert(o2n_gpu_map_pass_more(&burst, 249999999, 4 * mib) == 16 * mib);
    assert(o2n_gpu_map_pass_more(&burst, 400000000, 4 * mib) == 32 * mib);
    assert(o2n_gpu_map_pass_more(&burst, 400000000, 4 * mib) == 32 * mib);
    assert(o2n_gpu_map_pass_more(&burst, 650000000, 4 * mib) == 4 * mib);
    assert(o2n_gpu_map_pass_more(&burst, 650000001, 4 * mib) == 16 * mib);
    assert(o2n_gpu_map_keep(128 * mib, 0, true) == 16 * mib);
    assert(o2n_gpu_map_keep(8 * mib, 0, true) == 8 * mib);
    assert(o2n_gpu_map_keep(128 * mib, 4 * mib, true) == 12 * mib);
    assert(o2n_gpu_map_keep(128 * mib, 0, false) == 128 * mib);
    assert(o2n_gpu_map_keep(32 * mib, 16 * mib, false) == 16 * mib);
    assert(!o2n_gpu_map_keep(16 * mib, 32 * mib, false));
    check(o2n_nvn_range_bounds(0, WINDOW, 0x3ffff, 2, NVN_BUF_GRAIN), 0, 0x80000);
    check(o2n_nvn_range_bounds(0, 0x51000, 0x50000, 1, NVN_BUF_GRAIN), 0x40000, 0x51000);
    assert(o2n_nvn_premap_bucket(512u << 10) == O2N_PM_SMALL);
    assert(o2n_nvn_premap_bucket(2u << 20) == O2N_PM_MEDIUM);
    assert(o2n_nvn_premap_bucket(8u << 20) == O2N_PM_LARGE);
    assert(o2n_nvn_premap_bucket((8u << 20) + 1) == O2N_PM_HUGE);
    backed_premap();
    whole_pool_premap();
    cut_texture();
    pool_neighbors();
    pool_edges();
    texture_pool_windows();
    bounded_coalescing();
    captured_pool_cluster();
    captured_pool_1084();
    coalesced_retirement();
    return 0;
}
