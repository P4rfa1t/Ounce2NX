#include <assert.h>
#include <stdio.h>

#include "o2n/giveback.h"
#include "o2n/zram.h"

#define BASE 0x2fa0000000ull
#define CHUNK O2N_GB_CHUNK
#define PAGE O2N_COMMIT_PAGE
#define RESERVE O2N_GB_FAULT_RESERVE
#define SIZE (256ull << 20)
#define WORDS (SIZE / CHUNK / 64)

static O2nGiveback gb;
static uint64_t bits[WORDS], dropped[WORDS], kept[WORDS], reused[WORDS], lost[WORDS];
static O2nGbKeep keep;
static bool resident[SIZE / PAGE];
static unsigned maps, unmaps, fail_map_at, fail_unmap_at;
static bool fail_unmap, map_needs_unmap;
static uint64_t query_split, fail_query_at;
static struct {
    uint64_t addr, size;
} unmap_calls[8];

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
    if (++maps == fail_map_at || (map_needs_unmap && !unmaps)) {
        return O2N_COMMIT_RC_LIMIT;
    }
    set_resident(addr, size, true);
    return 0;
}

static uint32_t unmap(uint64_t addr, uint64_t size)
{
    assert(addr >= BASE && size && addr + size <= BASE + SIZE);
    assert(!((addr | size) & (PAGE - 1)));
    for (uint64_t at = addr; at < addr + size; at += PAGE) {
        assert(is_resident(at) && "svcUnmapPhysicalMemory received an unmapped page");
    }
    assert(unmaps < sizeof(unmap_calls) / sizeof(unmap_calls[0]));
    unmap_calls[unmaps].addr = addr;
    unmap_calls[unmaps].size = size;
    if (++unmaps == fail_unmap_at || fail_unmap) {
        return O2N_COMMIT_RC_NOMEM;
    }
    set_resident(addr, size, false);
    return 0;
}

static const O2nGbOps ops = {unmap, map, NULL};

static uint32_t query(uint64_t addr, uint64_t *end, bool *backed)
{
    if (addr == fail_query_at) {
        return O2N_COMMIT_RC_LIMIT;
    }
    *backed = is_resident(addr);
    uint64_t hi = addr + PAGE;
    while (hi < BASE + SIZE && hi != query_split && is_resident(hi) == *backed) {
        hi += PAGE;
    }
    *end = hi;
    return 0;
}

static O2nGbUnmapResult phys_unmap(uint64_t addr, uint64_t size)
{
    return o2n_gb_phys_unmap(&gb, &keep, addr, size, &ops, query);
}

static void expect_run(unsigned i, uint64_t addr, uint64_t size)
{
    assert(i < unmaps && unmap_calls[i].addr == addr && unmap_calls[i].size == size);
}

static void reset(void)
{
    for (size_t i = 0; i < WORDS; i++) {
        bits[i] = dropped[i] = kept[i] = reused[i] = lost[i] = 0;
    }
    set_resident(BASE, SIZE, false);
    assert(o2n_gb_init(&gb, BASE, SIZE, bits));
    gb.dropped = dropped;
    keep = (O2nGbKeep){.bits = kept, .reused = reused, .lost = lost};
    gb.own = 1;
    maps = unmaps = fail_map_at = fail_unmap_at = 0;
    fail_unmap = map_needs_unmap = false;
    query_split = fail_query_at = 0;
}

static uint32_t restore_rc;

static uint32_t materialize_retry(uint64_t addr, uint64_t size)
{
    assert(addr >= BASE && size);
    return restore_rc;
}

static void backing_retry_pressure(void)
{
    const uint64_t free = 1536ull << 20;
    const uint32_t retries[] = {O2N_COMMIT_RC_CARD, O2N_COMMIT_RC_LOCK,
                                O2N_COMMIT_RC_THREADS, O2N_COMMIT_RC_RESTORE,
                                O2N_COMMIT_RC_AGAIN};
    gb.materialize = materialize_retry;
    assert(o2n_gb_defer(&gb, &(O2nGbLazyMap){BASE, BASE + CHUNK, 0, 0}) == CHUNK);
    for (unsigned i = 0; i < sizeof(retries) / sizeof(retries[0]); ++i) {
        restore_rc = retries[i];
        uint32_t rc = o2n_gb_back(&gb, BASE, CHUNK, &ops);
        assert(rc == restore_rc && o2n_commit_rc_retry(rc));
        assert(!o2n_commit_rc_waits(rc) && !o2n_gb_back_pressure(rc, CHUNK, free));
        assert(!o2n_gb_back_pressure(rc, CHUNK, 0));
        assert(gb.out == CHUNK && !maps);
        O2nGbUnmapResult edge = phys_unmap(BASE + PAGE, PAGE);
        assert(edge.rc == rc && !edge.removed && gb.out == CHUNK && !unmaps);
    }
    restore_rc = O2N_COMMIT_RC_NOMEM;
    assert(o2n_gb_back(&gb, BASE, CHUNK, &ops) == restore_rc && !maps);
    assert(o2n_gb_back_pressure(restore_rc, CHUNK, free));
    restore_rc = 0;
    fail_map_at = 1;
    uint32_t rc = o2n_gb_back(&gb, BASE, CHUNK, &ops);
    assert(rc == O2N_COMMIT_RC_LIMIT && o2n_gb_back_pressure(rc, CHUNK, free));
    assert(gb.out == CHUNK);
    assert(!o2n_gb_back(&gb, BASE, CHUNK, &ops) && !gb.out);
    assert(!o2n_gb_back_pressure(0, CHUNK, free));
    assert(o2n_gb_back_pressure(0, CHUNK, O2N_GB_RECLAIM_BELOW));
    assert(!o2n_gb_back_pressure(UINT32_MAX, CHUNK, 0));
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

    O2nGbUnmapResult result = phys_unmap(first, 2 * CHUNK);
    assert(!result.rc && result.removed == 2 * CHUNK);
    assert(!o2n_gb_is_out(&gb, first) && !is_resident(first) && !maps && !unmaps);
    assert(gb.out == end - first - 2 * CHUNK);
    lo = BASE;
    hi = BASE + SIZE;
    assert(!o2n_gb_query(&gb, first, &lo, &hi) && hi == first + 2 * CHUNK);

    /* Only the live fragments of each boundary chunk survive a partial unmap. */
    gb.own = 0; /* No sparse fault handler: exercise the eager fallback. */
    uint64_t partial = first + 2 * CHUNK + PAGE;
    fail_map_at = 1;
    result = phys_unmap(partial, CHUNK);
    assert(result.rc == O2N_COMMIT_RC_LIMIT && !result.removed && !unmaps);
    assert(!is_resident(partial) && o2n_gb_is_out(&gb, partial));
    fail_map_at = 3;
    result = phys_unmap(partial, CHUNK);
    assert(result.rc == O2N_COMMIT_RC_LIMIT && !result.removed && !unmaps);
    assert(is_resident(partial) && !o2n_gb_is_out(&gb, partial));
    assert(!is_resident(partial + CHUNK) && o2n_gb_is_out(&gb, partial + CHUNK));
    result = phys_unmap(partial, CHUNK);
    assert(!result.rc && result.removed == CHUNK);
    assert(maps == 4 && gb.taken == 2 * CHUNK && unmaps == 1);
    expect_run(0, partial, CHUNK);
    assert(!o2n_gb_is_out(&gb, partial) && !o2n_gb_is_out(&gb, partial + CHUNK));
    assert(is_resident(partial - PAGE) && !is_resident(partial));
    assert(!is_resident(partial + CHUNK - PAGE) && is_resident(partial + CHUNK));
    assert(o2n_gb_is_out(&gb, partial + 2 * CHUNK));
}

static uint64_t fake_hash(const void *p, size_t n)
{
    return (uintptr_t)p ^ n;
}

static void sparse_unmap_edges(void)
{
    assert(o2n_gb_defer(&gb, &(O2nGbLazyMap){BASE, BASE + 2 * CHUNK, 0, 0}) == 2 * CHUNK);
    fail_map_at = 1;
    O2nGbUnmapResult r = phys_unmap(BASE + PAGE, CHUNK);
    assert(!r.rc && r.removed == CHUNK && !maps && !unmaps && gb.out == CHUNK);
    assert(!phys_unmap(BASE + PAGE, CHUNK).removed && !maps);
    assert(o2n_gb_is_out(&gb, BASE) && !o2n_gb_is_out(&gb, BASE + PAGE));
    assert(!o2n_gb_is_out(&gb, BASE + CHUNK) && o2n_gb_is_out(&gb, BASE + CHUNK + PAGE));
    assert(phys_unmap(BASE, 2 * CHUNK).removed == CHUNK && !gb.out && !gb.fragments);
}

static void release_before_boundary(void)
{
    O2nGbLazyMap plan = {.lo = BASE, .hi = BASE + CHUNK};
    assert(o2n_gb_defer(&gb, &plan) == CHUNK);
    set_resident(BASE + CHUNK, 4 * CHUNK, true);
    gb.own = 0; /* Force restoration even for zero backing. */
    map_needs_unmap = true;
    fail_query_at = BASE + CHUNK;
    O2nGbUnmapResult result = phys_unmap(BASE + PAGE, 5 * CHUNK - PAGE);
    assert(result.rc == O2N_COMMIT_RC_LIMIT && !result.removed && !unmaps && !maps);
    fail_query_at = 0;
    fail_unmap_at = 1;
    result = phys_unmap(BASE + PAGE, 5 * CHUNK - PAGE);
    assert(result.rc == O2N_COMMIT_RC_NOMEM && !result.removed && !maps);
    fail_unmap_at = 0;
    unmaps = 0;
    fail_map_at = 1;
    result = phys_unmap(BASE + PAGE, 5 * CHUNK - PAGE);
    assert(result.rc == O2N_COMMIT_RC_LIMIT && result.removed == 4 * CHUNK);
    assert(unmaps == 1 && maps == 1);
    expect_run(0, BASE + CHUNK, 4 * CHUNK);
    fail_map_at = 0;
    result = phys_unmap(BASE + PAGE, 5 * CHUNK - PAGE);
    assert(!result.rc && result.removed == CHUNK - PAGE);
    assert(unmaps == 2 && maps == 2);
    expect_run(0, BASE + CHUNK, 4 * CHUNK);
    assert(is_resident(BASE) && !is_resident(BASE + PAGE));
}

static int probe_zero(const void *p, size_t n)
{
    uint64_t at = (uintptr_t)p;
    assert(n == CHUNK && is_resident(at));
    return at != BASE && at != BASE + (3u << 20);
}

/* Match the NVN boot probe, including early exit with sparse backing. */
static void gpu_pool_probe(bool restore)
{
    static O2nPhysLife life;
    const O2nGbOps probe = {unmap, map, probe_zero};
    const uint64_t size = 4u << 20;
    gb.life = &life;
    assert(!map(BASE, size));
    assert(!o2n_phys_covers(&life, life.serial, BASE, size));
    o2n_phys_mapped(&life, BASE, size, size);
    uint32_t epoch = life.serial;
    for (uint64_t off = 0; off < size; off += O2N_GB_KEEP_RUN) {
        assert(o2n_phys_covers(&life, epoch, BASE + off, O2N_GB_KEEP_RUN));
        o2n_gb_give(&gb, BASE + off, O2N_GB_KEEP_RUN, &probe);
    }
    assert(gb.out == size - 2 * CHUNK && o2n_phys_covers(&life, epoch, BASE, size));
    if (restore) {
        assert(!o2n_gb_back(&gb, BASE, size, &probe) && !gb.out);
    }
    O2nGbUnmapResult result = phys_unmap(BASE, size);
    assert(!result.rc && result.removed == size && !gb.out);
    assert(!life.count && !life.pages && !life.missed);
}

static void boot_probe_cleanup(bool fault_survivor)
{
    const uint64_t start = BASE + PAGE, size = 4 * CHUNK - 2 * PAGE;
    const uint64_t first = BASE + CHUNK, second = first + CHUNK;
    O2nGbLazyMap plan;
    uint64_t deferred = 0;
    uint32_t undo = 0;
    assert(o2n_gb_lazy_plan(&gb, start, size, RESERVE + 2 * CHUNK, &plan));
    assert(!o2n_gb_apply_lazy(&gb, &plan, &ops, &deferred, &undo));
    assert(deferred == 2 * CHUNK && !undo);
    assert(!o2n_gb_back(&gb, first, 1, &ops));
    O2nGbUnmapResult result = phys_unmap(second + PAGE, PAGE);
    assert(!result.rc && result.removed == PAGE && gb.out == CHUNK - PAGE);
    assert(maps == 3 && !unmaps && gb.fragments == 1);
    assert(!o2n_gb_full_out(&gb, second));
    for (uint64_t at = second; at < second + CHUNK; at += PAGE) {
        assert(o2n_gb_is_out(&gb, at) == (at != second + PAGE));
        assert(!is_resident(at));
    }
    uint64_t end;
    bool backed;
    assert(!query(second + PAGE, &end, &backed) && !backed);
    if (fault_survivor) {
        /* The boot probe now accesses the surviving sparse page before
           expecting physical backing. The released page must stay a hole. */
        uint64_t lo = second, hi = second + CHUNK;
        assert(o2n_gb_query(&gb, second, &lo, &hi) && hi == second + PAGE);
        assert(!o2n_gb_fragment_fault(&gb, second, &ops));
        assert(maps == 4 && gb.faults == 1 && gb.out == CHUNK - 2 * PAGE);
        assert(!o2n_gb_is_out(&gb, second));
        assert(!query(second, &end, &backed) && backed && end == second + PAGE);
        assert(!query(second + PAGE, &end, &backed) && !backed);
        assert(!o2n_gb_is_out(&gb, second + PAGE));
        assert(o2n_gb_fragment_fault(&gb, second + PAGE, &ops) == UINT32_MAX);
        assert(o2n_gb_is_out(&gb, second + 2 * PAGE) && !is_resident(second + 2 * PAGE));
    }

    /* With no survivor fault, these are exactly the two cleanup runs in
       the failed r4 boot log. Faulting the survivor extends the first run. */
    query_split = first; /* Split a resident run into adjacent query blocks. */
    result = phys_unmap(BASE, 4 * CHUNK);
    assert(!result.rc && result.removed == size - PAGE && unmaps == 2);
    expect_run(0, start, second - start + (fault_survivor ? PAGE : 0));
    expect_run(1, second + CHUNK, CHUNK - PAGE);
    for (uint64_t addr = BASE; addr < BASE + 4 * CHUNK; addr += PAGE) {
        assert(!is_resident(addr) && !o2n_gb_is_out(&gb, addr));
    }
    assert(!gb.out && !gb.fragments && !phys_unmap(BASE, 4 * CHUNK).removed && unmaps == 2);
}

static void sparse_reuse(void)
{
    set_resident(BASE, CHUNK, true);
    assert(o2n_gb_keep(&keep, &gb, BASE, CHUNK, fake_hash) == CHUNK);
    assert(o2n_gb_keep_made_over(&keep, &gb, BASE, CHUNK, NULL) == CHUNK);
    O2nGbUnmapResult result = phys_unmap(BASE + PAGE, PAGE);
    assert(!result.rc && result.removed == PAGE);
    assert(is_resident(BASE) && !is_resident(BASE + PAGE) && is_resident(BASE + 2 * PAGE));
    assert(!o2n_gb_kept_valid(&keep, &gb, BASE, CHUNK));
    assert(o2n_gb_kept_reused(&keep, &gb, BASE, CHUNK));

    /* Reuse protection survives a failed run in the same chunk. */
    fail_unmap_at = 3;
    result = phys_unmap(BASE, CHUNK);
    assert(result.rc == O2N_COMMIT_RC_NOMEM && result.removed == PAGE);
    assert(o2n_gb_kept_reused(&keep, &gb, BASE, CHUNK));
    assert(!is_resident(BASE) && is_resident(BASE + 2 * PAGE));
    result = phys_unmap(BASE, CHUNK);
    assert(!result.rc && result.removed == CHUNK - 2 * PAGE);
    assert(!o2n_gb_kept_reused(&keep, &gb, BASE, CHUNK) && unmaps == 4);
    expect_run(1, BASE, PAGE);
    expect_run(2, BASE + 2 * PAGE, CHUNK - 2 * PAGE);
    expect_run(3, BASE + 2 * PAGE, CHUNK - 2 * PAGE);
}

static void failure_and_retry(void)
{
    for (unsigned i = 0; i < 5; i++) {
        uint64_t addr = BASE + i * CHUNK;
        if (i % 2) {
            O2nGbLazyMap plan = {.lo = addr, .hi = addr + CHUNK};
            assert(o2n_gb_defer(&gb, &plan) == CHUNK);
            dropped[0] |= 1ull << i;
            lost[0] |= 1ull << i;
        } else {
            set_resident(addr, CHUNK, true);
        }
    }
    assert(o2n_gb_keep(&keep, &gb, BASE, 5 * CHUNK, fake_hash) == 3 * CHUNK);
    assert(o2n_gb_keep_made_over(&keep, &gb, BASE, 5 * CHUNK, NULL) == 3 * CHUNK);
    fail_unmap_at = 2;
    O2nGbUnmapResult result = phys_unmap(BASE, 5 * CHUNK);
    assert(result.rc == O2N_COMMIT_RC_NOMEM && result.removed == 2 * CHUNK && unmaps == 2);
    expect_run(0, BASE, CHUNK);
    expect_run(1, BASE + 2 * CHUNK, CHUNK);
    assert(!is_resident(BASE) && is_resident(BASE + 2 * CHUNK) && is_resident(BASE + 4 * CHUNK));
    assert(gb.out == CHUNK && !o2n_gb_is_out(&gb, BASE + CHUNK));
    assert(o2n_gb_is_out(&gb, BASE + 3 * CHUNK));
    assert(kept[0] == 0x14 && reused[0] == 0x1c && dropped[0] == 8 && lost[0] == 8);

    result = phys_unmap(BASE, 5 * CHUNK);
    assert(!result.rc && result.removed == 3 * CHUNK && unmaps == 4);
    expect_run(2, BASE + 2 * CHUNK, CHUNK);
    expect_run(3, BASE + 4 * CHUNK, CHUNK);
    assert(!gb.out && !kept[0] && !reused[0] && !dropped[0] && !lost[0]);
}

static void heap_probe_query_failure(void)
{
    set_resident(BASE, PAGE, true);
    set_resident(BASE + 2 * PAGE, PAGE, true);
    fail_query_at = BASE + PAGE;
    O2nGbUnmapResult result = o2n_gb_phys_unmap(NULL, NULL, BASE, CHUNK, &ops, query);
    assert(result.rc == O2N_COMMIT_RC_LIMIT && result.removed == PAGE && unmaps == 1);
    expect_run(0, BASE, PAGE);
    assert(is_resident(BASE + 2 * PAGE));
    fail_query_at = 0;
    result = o2n_gb_phys_unmap(NULL, NULL, BASE, CHUNK, &ops, query);
    assert(!result.rc && result.removed == PAGE && unmaps == 2);
    expect_run(1, BASE + 2 * PAGE, PAGE);
}

static bool readonly, fail_restore, zero;
static unsigned restores;

static bool plain(uint64_t addr, uint64_t size)
{
    assert(addr == BASE && size == CHUNK);
    return is_resident(addr) && !readonly;
}

static uint32_t protect(uint64_t addr, uint64_t size, bool writable)
{
    assert(addr == BASE && size == CHUNK);
    if (writable) {
        restores++;
        if (fail_restore) {
            return O2N_COMMIT_RC_LIMIT;
        }
    }
    readonly = !writable;
    return 0;
}

static int all_zero(const void *p, size_t n)
{
    assert((uintptr_t)p == BASE && n == CHUNK && readonly);
    return zero;
}

static uint64_t owner;

static uint32_t interleaved_unmap(uint64_t addr, uint64_t size)
{
    /* Simulate a service request between out publication and kernel unmap. */
    assert(o2n_gb_is_out(&gb, addr) && is_resident(addr));
    uint64_t none = 0;
    if (__atomic_compare_exchange_n(&owner, &none, 1, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
        assert(!o2n_gb_back(&gb, addr, size, &ops));
        __atomic_store_n(&owner, 0, __ATOMIC_RELEASE);
    }
    return unmap(addr, size);
}

static void concurrent_back(void)
{
    const O2nReclaimOps reclaim = {plain, protect, interleaved_unmap, all_zero};
    reset();
    set_resident(BASE, CHUNK, true);
    readonly = false;
    zero = true;
    owner = 1;
    assert(!o2n_gb_try_reclaim(&owner) && owner == 1);
    owner = 0;
    assert(o2n_gb_try_reclaim(&owner));
    assert(o2n_gb_reclaim(&gb, BASE, CHUNK, &reclaim) == O2N_RECLAIM_DONE);
    assert(!is_resident(BASE) && o2n_gb_is_out(&gb, BASE) && gb.out == CHUNK && !maps);
    __atomic_store_n(&owner, 0, __ATOMIC_RELEASE);
    assert(!o2n_gb_back(&gb, BASE, CHUNK, &ops));
    assert(is_resident(BASE) && !gb.out && maps == 1);
    readonly = zero = false;
}

static void permission_rollback(void)
{
    const O2nReclaimOps reclaim = {plain, protect, unmap, all_zero};
    const O2nGbKept current = {.addr = BASE, .size = CHUNK, .hash = BASE ^ CHUNK};
    O2nGbKept changed = current;
    changed.hash++;
    set_resident(BASE, CHUNK, true);
    for (unsigned fail = 0; fail < 2; fail++) {
        fail_restore = fail != 0;
        const O2nReclaimResult changed_rc = fail ? O2N_RECLAIM_RESTORE_FAILED : O2N_RECLAIM_NOT_ZERO;
        const O2nReclaimResult unmap_rc = fail ? O2N_RECLAIM_RESTORE_FAILED : O2N_RECLAIM_FAILED;

        readonly = zero = fail_unmap = false;
        unsigned before = unmaps;
        assert(o2n_gb_reclaim(&gb, BASE, CHUNK, &reclaim) == changed_rc);
        assert(readonly == fail_restore && unmaps == before);
        readonly = false;
        assert(o2n_gb_reclaim_kept(&keep, &gb, &changed, &reclaim, fake_hash) == changed_rc);
        assert(readonly == fail_restore && unmaps == before);

        readonly = false;
        zero = fail_unmap = true;
        assert(o2n_gb_reclaim(&gb, BASE, CHUNK, &reclaim) == unmap_rc);
        assert(readonly == fail_restore && unmaps == before + 1);
        assert(is_resident(BASE) && !o2n_gb_is_out(&gb, BASE) && !gb.out && !gb.given);
        readonly = false;
        assert(o2n_gb_reclaim_kept(&keep, &gb, &current, &reclaim, fake_hash) == unmap_rc);
        assert(readonly == fail_restore && unmaps == before + 2);
        assert(is_resident(BASE) && !o2n_gb_is_out(&gb, BASE) && !gb.out && !gb.given);
        assert(!o2n_gb_is_lost(&keep, &gb, BASE));
    }
    assert(restores == 8 && !gb.reclaimed && !gb.taken);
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
    o2n_gb_keep_remove(&keep, &gb, 0);
    assert(o2n_gb_kept_reused(&keep, &gb, BASE, CHUNK));
    assert(!o2n_gb_kept_reused(&keep, &gb, BASE + CHUNK, CHUNK));
    assert(!o2n_gb_kept_check(&keep, &gb, BASE + CHUNK, CHUNK));
    o2n_gb_keep_forget(&keep, &gb, BASE, CHUNK);
    assert(o2n_gb_keep(&keep, &gb, BASE, 2 * CHUNK, fake_hash) == 2 * CHUNK);
    assert(o2n_gb_keep_made_over(&keep, &gb, BASE, CHUNK, NULL) == CHUNK);
    o2n_gb_keep_retire(&keep, &gb, 0);
    assert(o2n_gb_kept_reused(&keep, &gb, BASE + CHUNK, CHUNK));
    assert(!o2n_gb_keep(&keep, &gb, BASE, 2 * CHUNK, fake_hash));
}

static bool kept_plain(uint64_t addr, uint64_t size)
{
    assert(addr >= BASE && addr < BASE + 4 * CHUNK);
    /* Simulate a split kernel mapping that cannot be protected as a run. */
    return size == CHUNK && is_resident(addr);
}

static uint32_t kept_protect(uint64_t addr, uint64_t size, bool writable)
{
    assert(kept_plain(addr, size));
    assert(readonly == writable);
    readonly = !writable;
    return 0;
}

static int kept_zero(const void *p, size_t size)
{
    assert(readonly && size == CHUNK);
    return (uintptr_t)p != BASE + 2 * CHUNK;
}

static uint32_t kept_unmap(uint64_t addr, uint64_t size)
{
    assert(readonly);
    uint32_t rc = unmap(addr, size);
    if (!rc) {
        readonly = false;
    }
    return rc;
}

static void finalized_pool_fragments(void)
{
    const O2nReclaimOps reclaim = {kept_plain, kept_protect, kept_unmap, kept_zero};
    reset();
    readonly = false;
    set_resident(BASE, 4 * CHUNK, true);
    assert(o2n_gb_keep(&keep, &gb, BASE, 4 * CHUNK, fake_hash) == 4 * CHUNK);
    /* A stale note can refer to a new mapping after part of the old pool
       was unmapped. Skip it even if it now looks like plain zero memory. */
    o2n_gb_keep_forget(&keep, &gb, BASE + CHUNK + PAGE, PAGE);
    fail_unmap_at = 2;
    O2nGbKeptZero r = o2n_gb_reclaim_kept_zero(&keep, &gb, &keep.e[0], &reclaim);
    assert(r.bytes == CHUNK && r.result == O2N_RECLAIM_FAILED);
    assert(!readonly && gb.out == CHUNK && gb.reclaimed == CHUNK);
    expect_run(0, BASE, CHUNK);
    expect_run(1, BASE + 3 * CHUNK, CHUNK);
    assert(!is_resident(BASE) && is_resident(BASE + CHUNK) && is_resident(BASE + 2 * CHUNK));
    assert(is_resident(BASE + 3 * CHUNK) && !o2n_gb_is_out(&gb, BASE + 3 * CHUNK));
    assert(!o2n_gb_kept_check(&keep, &gb, BASE, CHUNK));

    r = o2n_gb_reclaim_kept_zero(&keep, &gb, &keep.e[0], &reclaim);
    assert(r.bytes == CHUNK && r.result == O2N_RECLAIM_NOT_ZERO);
    expect_run(2, BASE + 3 * CHUNK, CHUNK);
    assert(gb.out == 2 * CHUNK && gb.reclaimed == 2 * CHUNK && !readonly);
    assert(is_resident(BASE + CHUNK) && is_resident(BASE + 2 * CHUNK));
    o2n_gb_keep_consume(&keep, &gb, 0, 2 * CHUNK);
    assert(keep.n == 1 && keep.bytes == 2 * CHUNK && keep.e[0].addr == BASE + 2 * CHUNK);
    assert(!keep.e[0].hash && o2n_gb_kept_check(&keep, &gb, BASE + 2 * CHUNK, CHUNK) == CHUNK);
    o2n_gb_keep_remove(&keep, &gb, 0);
    assert(!keep.n && !keep.bytes);
}

static uint32_t residency_query(uint64_t addr, uint64_t *end, bool *resident)
{
    *end = addr < 3 * PAGE ? 3 * PAGE : addr < 5 * PAGE ? 5 * PAGE : 12 * PAGE;
    *resident = addr < 3 * PAGE || addr >= 5 * PAGE;
    return addr == 13 * PAGE;
}

static void zero_backoff(void)
{
    O2nZeroRegion r = {0};
    unsigned pass = 1;
    for (unsigned i = 0; i < 5; i++) {
        assert(!o2n_zero_skip(&r, pass, 1, false));
        o2n_zero_sample(&r, false);
        o2n_zero_sample(&r, false);
        unsigned interval = i < 4 ? 2u << i : 16u;
        for (unsigned j = 0; j < interval; j++) {
            pass++;
            assert(o2n_zero_skip(&r, pass, 1, false));
            assert(o2n_zero_skip(&r, pass, 1, false));
            assert(!o2n_zero_skip(&r, pass, 1, true));
        }
        pass++;
    }
    assert(!o2n_zero_skip(&r, pass, 1, false));
    o2n_zero_sample(&r, true);
    o2n_zero_sample(&r, false);
    assert(!o2n_zero_skip(&r, ++pass, 1, false));
    o2n_zero_sample(&r, false);
    assert(o2n_zero_skip(&r, ++pass, 1, false));
    assert(!o2n_zero_skip(&r, pass, 2, false) && !r.delay);

    O2nZeroHeat h = {0};
    o2n_zero_return(&h, 7, 65530);
    assert(o2n_zero_cooling(&h, 7, 1));
    assert(!o2n_zero_cooling(&h, 8, 1));
    assert(o2n_zero_cooling(&h, 7, 30));
    assert(!o2n_zero_cooling(&h, 7, 31));
    o2n_zero_return(&h, 7, 32);
    assert(o2n_zero_cooling(&h, 7, 33));
    assert(o2n_zero_cooling(&h, 7, 92));
    assert(!o2n_zero_cooling(&h, 7, 93));
    o2n_zero_return(&h, 7, 94);
    assert(!o2n_zero_cooling(&h, 7, 125) && !h.heat);
}

/* A single mock page, accessible only after the physical map succeeds. */
static uint8_t *sparse_byte(uint64_t addr)
{
    static uint8_t bytes[PAGE];
    assert(is_resident(addr));
    return &bytes[addr % PAGE];
}

static void sparse_write_fault(void)
{
    const uint64_t page = BASE + 0x62fe000, far = page + 0x10;
    reset();
    assert(o2n_gb_defer_fresh(&gb, page, PAGE, 3948544));
    assert(o2n_gb_is_out(&gb, far) && !is_resident(far));
    assert(!o2n_gb_fragment_fault(&gb, far, &ops));
    assert(maps == 1 && is_resident(far) && !is_resident(page - PAGE) && !is_resident(page + PAGE));
    assert(!gb.out && !gb.fragments && gb.taken == PAGE && gb.faults == 1);
    assert(!o2n_gb_is_out(&gb, far));
    *sparse_byte(far) = 0xa5;
    assert(*sparse_byte(page + 16) == 0xa5);
    assert(o2n_gb_fragment_fault(&gb, far, &ops) == UINT32_MAX);
    O2nGbUnmapResult result = phys_unmap(page, PAGE);
    assert(!result.rc && result.removed == PAGE && unmaps == 1 && !is_resident(far));
    expect_run(0, page, PAGE);
    assert(o2n_gb_defer_fresh(&gb, page, PAGE, 0));
    assert(phys_unmap(page, PAGE).removed == PAGE && unmaps == 1 && !gb.out);
}

static void pressure_edges(void)
{
    const uint64_t size = 32536ull << 10, tail = BASE + 508 * CHUNK;
    assert(size == 0x1fc6000 && tail + 6 * PAGE == BASE + size);
    reset();
    O2nGbLazyMap plan;
    uint64_t deferred = 0;
    uint32_t undo = 0;
    assert(o2n_gb_lazy_plan(&gb, BASE, size, RESERVE + 6 * PAGE, &plan));
    assert(!o2n_gb_apply_lazy(&gb, &plan, &ops, &deferred, &undo));
    assert(deferred == 508 * CHUNK && is_resident(tail) && !is_resident(tail + 6 * PAGE));
    assert(!o2n_gb_back(&gb, tail - 1, 1, &ops) && is_resident(tail - CHUNK));
    assert(phys_unmap(tail - PAGE, 3 * PAGE).removed == 3 * PAGE);
    assert(is_resident(tail - 2 * PAGE) && !is_resident(tail) && is_resident(tail + 2 * PAGE));

    reset();
    assert(!o2n_gb_phys_fits(4042752, 6 * PAGE));
    assert(!o2n_gb_defer_fresh(&gb, BASE, size, RESERVE + 6 * PAGE));
    assert(!o2n_gb_defer_fresh(&gb, BASE, CHUNK, 0));
    assert(o2n_gb_defer_fresh(&gb, BASE, size, 4042752));
    assert(!maps && gb.out == size && gb.deferred == size && gb.fragments == 1);
    assert(o2n_gb_out(&gb, BASE, size + CHUNK) == size);
    assert(o2n_gb_coverage(&gb, tail - 7, 10 * PAGE) == 6 * PAGE + 7);
    assert(!o2n_gb_defer_fresh(&gb, tail, PAGE, 0));
    assert(!o2n_gb_lazy_plan(&gb, tail, 32 * CHUNK, UINT64_MAX, &plan));
    uint64_t lo = BASE, hi = BASE + SIZE;
    assert(o2n_gb_query(&gb, tail + 1, &lo, &hi) && lo == tail && hi == BASE + size);
    lo = BASE;
    hi = BASE + SIZE;
    assert(!o2n_gb_query(&gb, tail + 6 * PAGE, &lo, &hi) && lo == BASE + size);
    fail_map_at = 1;
    assert(o2n_gb_fragment_fault(&gb, tail + 5 * PAGE, &ops) == O2N_COMMIT_RC_LIMIT);
    assert(!gb.faults && gb.out == size);
    assert(!o2n_gb_fragment_fault(&gb, tail + 5 * PAGE + 42, &ops));
    assert(is_resident(tail + 5 * PAGE) && !is_resident(tail + 4 * PAGE));
    assert(gb.faults == 1 && gb.taken == PAGE && gb.out == size - PAGE);
    assert(o2n_gb_fragment_fault(&gb, tail + 6 * PAGE, &ops) == UINT32_MAX);
    O2nGbUnmapResult result = phys_unmap(tail - PAGE, 3 * PAGE);
    assert(!result.rc && result.removed == 3 * PAGE);
    assert(o2n_gb_is_out(&gb, tail - 2 * PAGE) && !o2n_gb_is_out(&gb, tail - 1));
    assert(!o2n_gb_is_out(&gb, tail) && o2n_gb_is_out(&gb, tail + 2 * PAGE));
    assert(phys_unmap(tail + 3 * PAGE, PAGE).removed == PAGE);
    lo = BASE;
    hi = BASE + SIZE;
    assert(!o2n_gb_query(&gb, tail + 3 * PAGE, &lo, &hi));
    assert(lo == tail + 3 * PAGE && hi == tail + 4 * PAGE);
    assert(!o2n_gb_back(&gb, tail, CHUNK, &ops));
    assert(gb.fragments == 1 && !is_resident(tail) && is_resident(tail + 2 * PAGE));
    assert(!is_resident(tail + 3 * PAGE) && is_resident(tail + 4 * PAGE));
    assert(phys_unmap(BASE, size).removed == size - 4 * PAGE && !gb.out);

    reset();
    assert(!o2n_gb_defer_fresh(&gb, BASE + 1, PAGE, 0));
    assert(!o2n_gb_defer_fresh(&gb, BASE + SIZE, PAGE, 0));
    assert(!o2n_gb_defer_fresh(&gb, BASE + PAGE, PAGE, RESERVE + PAGE));
    assert(o2n_gb_defer_fresh(&gb, BASE + PAGE, PAGE, 40960));
    assert(o2n_gb_defer_fresh(&gb, BASE + 3 * PAGE, PAGE, 0));
    assert(!o2n_gb_is_out(&gb, BASE) && gb.out == 2 * PAGE);
    assert(!o2n_gb_defer_fresh(&gb, BASE + O2N_GB_FRAGMENTS * CHUNK, PAGE, 0));
    assert(gb.out == 2 * PAGE);
    reset();
    assert(o2n_gb_defer_fresh(&gb, BASE + CHUNK + PAGE, PAGE, 0));
    uint64_t conflict = BASE + (O2N_GB_FRAGMENTS - 1) * CHUNK + PAGE;
    assert(!o2n_gb_defer_fresh(&gb, conflict, 2 * CHUNK, 0));
    assert(gb.out == PAGE && gb.fragments == 1 && !o2n_gb_is_out(&gb, conflict));
    assert(o2n_gb_defer_fresh(&gb, BASE + 4 * CHUNK + PAGE, 2 * CHUNK, 0));
    assert(gb.out == PAGE + 2 * CHUNK && gb.fragments == 3);
}

static void allocation_reuse(void)
{
    static O2nPhysLife life;
    reset();
    gb.life = &life;
    set_resident(BASE, 3 * CHUNK, true);
    o2n_phys_mapped(gb.life, BASE, 3 * CHUNK, 3 * CHUNK);
    assert(o2n_gb_keep(&keep, &gb, BASE, 3 * CHUNK, NULL) == 3 * CHUNK);
    O2nGbKept old = keep.e[0];
    assert(old.serial == 1 && !old.hash);
    fail_unmap = true;
    assert(phys_unmap(BASE + CHUNK, CHUNK).rc && life.pages == 48);
    fail_unmap = false;
    assert(phys_unmap(BASE + CHUNK, CHUNK).removed == CHUNK);
    assert(life.count == 2 && life.pages == 32);
    assert(life.ranges[1].root == BASE / PAGE && life.ranges[1].serial == 1);
    assert(!o2n_phys_serial(gb.life, BASE + CHUNK, CHUNK));
    set_resident(BASE + CHUNK, CHUNK, true);
    o2n_phys_mapped(gb.life, BASE, 3 * CHUNK, CHUNK);
    assert(!o2n_phys_covers(gb.life, old.serial, BASE, 3 * CHUNK));
    assert(o2n_gb_kept_current(&gb, &old, BASE + 2 * CHUNK, CHUNK));
    assert(o2n_gb_keep(&keep, &gb, BASE, 3 * CHUNK, NULL) == 3 * CHUNK);
    assert(keep.n == 3 && keep.e[1].serial == 2);
    assert(!o2n_gb_kept_current(&gb, &old, BASE + CHUNK, CHUNK));
    const O2nReclaimOps reclaim = {kept_plain, kept_protect, kept_unmap, kept_zero};
    O2nGbKeptZero result = o2n_gb_reclaim_kept_zero(&keep, &gb, &old, &reclaim);
    /* Third chunk has data, second is a new zero allocation, only the first is reclaimable. */
    assert(result.bytes == CHUNK && is_resident(BASE + CHUNK) && is_resident(BASE + 2 * CHUNK));
    assert(!o2n_gb_back(&gb, BASE, 3 * CHUNK, &ops));
    assert(life.pages == 48 && o2n_phys_serial(gb.life, BASE, CHUNK) == 1);
    assert(phys_unmap(BASE + PAGE, PAGE).removed == PAGE);
    assert(!o2n_phys_serial(gb.life, BASE, CHUNK) && life.pages == 47);
    assert(o2n_phys_serial(gb.life, BASE + 2 * PAGE, PAGE) == 1);
    zero = false;
}

int main(void)
{
    uint64_t aligned[9];
    uint64_t unaligned_storage[10];
    uint8_t *unaligned = (uint8_t *)unaligned_storage;
    for (size_t i = 0; i < sizeof(aligned); i++) {
        ((uint8_t *)aligned)[i] = (uint8_t)(i * 37u);
        unaligned[i + 1] = ((uint8_t *)aligned)[i];
    }
    for (size_t n = 0; n <= sizeof(aligned); n++) {
        assert(o2n_gb_hash(aligned, n) == o2n_gb_hash(unaligned + 1, n));
    }
    reset();
    O2nGbLazyMap edges;
    assert(o2n_gb_lazy_plan(&gb, BASE, 32536ull << 10, UINT64_MAX, &edges));
    assert(!edges.head && edges.tail == 24 * 1024);
    assert(!o2n_gb_phys_fits(RESERVE + edges.tail - 1, edges.tail));
    assert(o2n_gb_phys_fits(RESERVE + edges.tail, edges.tail));
    assert(o2n_gb_ipc_fits(11ull << 20, 0x48000ull));
    assert(o2n_gb_ipc_fits(6ull << 20, 2ull << 20));
    assert(!o2n_gb_ipc_fits(5ull << 20, 2ull << 20));
    assert(!o2n_gb_ipc_fits(11ull << 20, 3ull << 20));
    assert(o2n_gb_ipc_fits(20ull << 20, 4ull << 20));
    assert(!maps && !gb.out);
    assert(o2n_gb_shortfall((O2nGbAttempt){0x10e0000, 24ull << 20}) == 0xce0000);
    assert(!o2n_gb_shortfall((O2nGbAttempt){8ull << 20, 24ull << 20}));
    assert(o2n_gb_shortfall((O2nGbAttempt){CHUNK, RESERVE}) == CHUNK + (4ull << 20));
    uint8_t history[4];
    o2n_gb_event(BASE, CHUNK * 2, O2N_GB_ZERO);
    o2n_gb_event(BASE, CHUNK, O2N_GB_REMAP);
    assert(o2n_gb_history(BASE, history, 4) == 2 && history[0] == O2N_GB_REMAP);
    assert(o2n_gb_history(BASE + CHUNK, history, 4) == 1 && history[0] == O2N_GB_ZERO);
    allocation_reuse();
    reset();
    uint64_t pages = 99;
    assert(o2n_gb_resident_pages(PAGE, 7 * PAGE, residency_query, &pages) && pages == 5);
    assert(!o2n_gb_resident_pages(1, PAGE, residency_query, &pages));
    assert(!o2n_gb_resident_pages(12 * PAGE, PAGE, residency_query, &pages));
    assert(!o2n_gb_resident_pages(13 * PAGE, PAGE, residency_query, &pages));
    assert(!o2n_gb_resident_pages(UINT64_MAX - PAGE + 1, PAGE, residency_query, &pages));
    assert(pages == 5);
    sparse_write_fault();
    pressure_edges();
    reset();
    concurrent_back();
    reset();
    zero_backoff();
    plan_ranges();
    reset();
    deferral();
    reset();
    backing_retry_pressure();
    reset();
    scene_spike();
    reset();
    query_and_unmap();
    reset();
    sparse_unmap_edges();
    reset();
    release_before_boundary();
    reset();
    gpu_pool_probe(false);
    reset();
    gpu_pool_probe(true);
    reset();
    boot_probe_cleanup(false);
    reset();
    boot_probe_cleanup(true);
    reset();
    sparse_reuse();
    reset();
    failure_and_retry();
    reset();
    heap_probe_query_failure();
    reset();
    finalized_pool();
    finalized_pool_fragments();
    reset();
    permission_rollback();
    puts("test_gb_lazy_phys passed");
    return 0;
}
