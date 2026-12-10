#include <assert.h>
#include <stdio.h>

#include "o2n/giveback.h"

#define BASE (64ull << 20)
#define CHUNK O2N_GB_CHUNK
#define PAGE O2N_COMMIT_PAGE
#define RESERVE O2N_GB_FAULT_RESERVE
#define SIZE (256ull << 20)
#define WORDS (SIZE / CHUNK / 64)

static O2nGiveback gb;
static uint64_t bits[WORDS], kept[WORDS], reused[WORDS], lost[WORDS];
static O2nGbKeep keep;
static bool resident[SIZE / PAGE];
static unsigned maps, unmaps, fail_map_at;
static bool fail_unmap;

static void set_resident(uint64_t addr, uint64_t size, bool value)
{
    assert(addr >= BASE && size && addr + size <= BASE + SIZE);
    assert(!((addr | size) & (PAGE - 1)));
    for (uint64_t at = addr; at < addr + size; at += PAGE) {
        resident[(at - BASE) / PAGE] = value;
    }
}

static bool is_resident(uint64_t addr)
{
    return resident[(addr - BASE) / PAGE];
}

static uint32_t map(uint64_t addr, uint64_t size)
{
    if (++maps == fail_map_at) {
        return O2N_COMMIT_RC_LIMIT;
    }
    set_resident(addr, size, true);
    return 0;
}

static uint32_t unmap(uint64_t addr, uint64_t size)
{
    unmaps++;
    if (fail_unmap) {
        return O2N_COMMIT_RC_NOMEM;
    }
    set_resident(addr, size, false);
    return 0;
}

static const O2nGbOps ops = {unmap, map, NULL};

static void reset(void)
{
    for (size_t i = 0; i < WORDS; i++) {
        bits[i] = kept[i] = reused[i] = lost[i] = 0;
    }
    set_resident(BASE, SIZE, false);
    assert(o2n_gb_init(&gb, BASE, SIZE, bits));
    keep = (O2nGbKeep){.bits = kept, .reused = reused, .lost = lost};
    gb.own = 1;
    maps = unmaps = fail_map_at = 0;
    fail_unmap = false;
}

static void scene_spike(void)
{
    const uint64_t start = BASE + 15 * PAGE, small = 17288ull << 10, large = 230976ull << 10;
    const uint64_t free = 178ull << 20;
    O2nGbLazyMap p;
    uint64_t deferred = 0, total = 0;
    uint32_t undo_rc = 0;
    assert(!o2n_gb_phys_fits(free, small + large));
    assert(o2n_gb_lazy_plan(&gb, start + small, large, free, &p));
    assert(!o2n_gb_apply_lazy(&gb, &p, &ops, &deferred, &undo_rc));
    total += deferred;
    assert(o2n_gb_lazy_plan(&gb, start, small, free - (large - deferred), &p));
    assert(!o2n_gb_apply_lazy(&gb, &p, &ops, &deferred, &undo_rc));
    total += deferred;
    assert(!undo_rc && maps == 4 && unmaps == 0 && gb.out == total);
    assert(small + large - total == CHUNK + 2 * PAGE);
    assert(o2n_gb_phys_fits(free, small + large - total));
}

static void plan_ranges(void)
{
    O2nGbLazyMap p;
    assert(o2n_gb_phys_fits(0, 0));
    assert(!o2n_gb_phys_fits(RESERVE - 1, 1));
    assert(!o2n_gb_phys_fits(RESERVE, PAGE));
    assert(o2n_gb_phys_fits(RESERVE + PAGE, PAGE));
    assert(!o2n_gb_phys_fits(UINT64_MAX, UINT64_MAX));

    gb.own = 0;
    assert(!o2n_gb_lazy_plan(&gb, BASE, O2N_GB_LAZY_MIN, 0, &p));
    gb.own = 1;
    assert(!o2n_gb_lazy_plan(&gb, BASE + 1, O2N_GB_LAZY_MIN, 0, &p));
    assert(!o2n_gb_lazy_plan(&gb, BASE, O2N_GB_LAZY_MIN + 1, 0, &p));
    assert(!o2n_gb_lazy_plan(&gb, BASE - PAGE, O2N_GB_LAZY_MIN, 0, &p));
    assert(!o2n_gb_lazy_plan(&gb, BASE + SIZE - CHUNK, 2 * CHUNK, 0, &p));
    assert(!o2n_gb_lazy_plan(&gb, BASE + PAGE, UINT64_MAX, 0, &p));
    assert(!o2n_gb_lazy_plan(&gb, BASE + PAGE, CHUNK, 0, &p));
    assert(!o2n_gb_lazy_plan(&gb, BASE, CHUNK, RESERVE + CHUNK, &p));
    assert(o2n_gb_lazy_plan(&gb, BASE, CHUNK, RESERVE, &p));
    assert(p.lo == BASE && p.hi == BASE + CHUNK && !p.head && !p.tail);

    uint64_t addr = BASE + PAGE, size = O2N_GB_LAZY_MIN;
    assert(!o2n_gb_lazy_plan(&gb, addr, size, RESERVE + CHUNK - 1, &p));
    assert(o2n_gb_lazy_plan(&gb, addr, size, RESERVE + CHUNK, &p));
    assert(p.lo == BASE + CHUNK && p.hi == BASE + size);
    assert(p.head == CHUNK - PAGE && p.tail == PAGE);
}

static void deferral(void)
{
    const uint64_t addr = BASE + PAGE, size = O2N_GB_LAZY_MIN;
    O2nGbLazyMap p;
    uint64_t deferred = 0;
    uint32_t undo_rc = 0;
    assert(o2n_gb_lazy_plan(&gb, addr, size, RESERVE + CHUNK, &p));
    fail_map_at = 2;
    assert(o2n_gb_apply_lazy(&gb, &p, &ops, &deferred, &undo_rc) == O2N_COMMIT_RC_LIMIT);
    assert(!undo_rc && !deferred && !gb.out && unmaps == 1 && !is_resident(addr));
    assert(!o2n_gb_apply_lazy(&gb, &p, &ops, &deferred, &undo_rc));
    assert(deferred == size - CHUNK && gb.deferred == deferred && gb.out == deferred);
    assert(!gb.given && !gb.taken);
    assert(!is_resident(BASE) && is_resident(addr) && !is_resident(p.lo));
    assert(is_resident(p.hi) && !is_resident(p.hi + PAGE));

    /* Overlapping calls leave existing reservations and their counts intact. */
    assert(o2n_gb_lazy_plan(&gb, p.lo + PAGE, 3 * CHUNK - 2 * PAGE, 0, &p));
    assert(!p.head && !p.tail);
    assert(!o2n_gb_apply_lazy(&gb, &p, &ops, &deferred, &undo_rc));
    assert(!deferred && gb.out == size - CHUNK && maps == 4);
    assert(o2n_gb_coverage(&gb, BASE + CHUNK - PAGE, CHUNK + 2 * PAGE) == CHUNK + PAGE);
}

static void query_and_unmap(void)
{
    const uint64_t first = BASE + 62 * CHUNK, end = BASE + 130 * CHUNK;
    O2nGbLazyMap p;
    assert(o2n_gb_lazy_plan(&gb, first, end - first, 0, &p));
    assert(o2n_gb_defer(&gb, &p) == end - first);
    uint64_t lo = BASE - CHUNK, hi = BASE + SIZE + CHUNK;
    assert(!o2n_gb_query(&gb, BASE - PAGE, &lo, &hi) && hi == first);
    lo = BASE;
    hi = BASE + SIZE;
    assert(o2n_gb_query(&gb, BASE + 64 * CHUNK, &lo, &hi) && lo == first && hi == end);
    lo = BASE;
    hi = BASE + SIZE + CHUNK;
    assert(!o2n_gb_query(&gb, BASE + SIZE, &lo, &hi) && lo == end);

    fail_unmap = true;
    assert(o2n_gb_phys_unmap(&gb, first, 2 * CHUNK, &ops) == O2N_COMMIT_RC_NOMEM);
    assert(gb.out == end - first && !maps);
    fail_unmap = false;
    assert(!o2n_gb_phys_unmap(&gb, first, 2 * CHUNK, &ops));
    assert(!o2n_gb_is_out(&gb, first) && !is_resident(first) && !maps);
    assert(gb.out == end - first - 2 * CHUNK);
    lo = BASE;
    hi = BASE + SIZE;
    assert(!o2n_gb_query(&gb, first, &lo, &hi) && hi == first + 2 * CHUNK);

    /* Only the live fragments of each boundary chunk survive a partial unmap. */
    uint64_t partial = first + 2 * CHUNK + PAGE;
    fail_map_at = 1;
    assert(o2n_gb_phys_unmap(&gb, partial, CHUNK, &ops) == O2N_COMMIT_RC_LIMIT);
    assert(!is_resident(partial) && o2n_gb_is_out(&gb, partial));
    assert(!o2n_gb_phys_unmap(&gb, partial, CHUNK, &ops));
    assert(maps == 3 && gb.taken == 2 * CHUNK);
    assert(!o2n_gb_is_out(&gb, partial) && !o2n_gb_is_out(&gb, partial + CHUNK));
    assert(is_resident(partial - PAGE) && !is_resident(partial));
    assert(!is_resident(partial + CHUNK - PAGE) && is_resident(partial + CHUNK));
    assert(o2n_gb_is_out(&gb, partial + 2 * CHUNK));
}

static uint64_t fake_hash(const void *p, size_t n)
{
    return (uintptr_t)p ^ n;
}

static void finalized_pool(void)
{
    assert(o2n_gb_keep(&keep, &gb, BASE, 2 * CHUNK, fake_hash) == 2 * CHUNK);
    assert(o2n_gb_kept_valid(&keep, &gb, BASE, 2 * CHUNK));
    assert(o2n_gb_keep_made_over(&keep, &gb, BASE, CHUNK, NULL) == CHUNK);
    o2n_gb_keep_forget(&keep, &gb, BASE + CHUNK + PAGE, PAGE);
    assert(!o2n_gb_kept_valid(&keep, &gb, BASE, 2 * CHUNK));
    o2n_gb_keep_remove(&keep, &gb, 0);
    assert(!keep.n && !keep.bytes && o2n_gb_kept_reused(&keep, &gb, BASE, CHUNK));
    o2n_gb_keep_forget(&keep, &gb, BASE, CHUNK);
    assert(!o2n_gb_kept_reused(&keep, &gb, BASE, CHUNK));
    assert(o2n_gb_keep(&keep, &gb, BASE, 2 * CHUNK, fake_hash) == 2 * CHUNK);
    assert(o2n_gb_keep_made_over(&keep, &gb, BASE, CHUNK, NULL) == CHUNK);
    o2n_gb_keep_retire(&keep, &gb, 0);
    assert(o2n_gb_kept_reused(&keep, &gb, BASE + CHUNK, CHUNK));
    assert(!o2n_gb_keep(&keep, &gb, BASE, 2 * CHUNK, fake_hash));
}

int main(void)
{
    reset();
    plan_ranges();
    reset();
    deferral();
    reset();
    scene_spike();
    reset();
    query_and_unmap();
    reset();
    finalized_pool();
    puts("test_gb_lazy_phys passed");
    return 0;
}
