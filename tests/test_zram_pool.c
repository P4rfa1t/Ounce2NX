/* gcc -std=c11 -Wall -Wextra -Werror -Iinclude tests/test_zram_pool.c \
   src/common/{zram_pool,giveback,codec,util,heap_card,ztail,commit}.c -llz4 -o /tmp/test_zram */
#include "o2n/zram_pool.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

#define C O2N_GB_CHUNK
#define N 512
#define BASE ((uint64_t)(uintptr_t)heap)
#define ARENA ((uint64_t)(uintptr_t)storage)
/* PE/COFF only supports static alignment up to 8 KiB. */
static unsigned char arena_bytes[(N + 1) * 65536];
static unsigned char (*heap)[65536];
static _Alignas(4096) unsigned char storage[128 * O2N_ZRAM_SLAB];
static O2nZram z;
static O2nZramPage pages[N];
static uint64_t bits[N / 64];
static O2nGiveback g;
static bool ro, race, late_write, map_fail, unmap_fail, slab_fail, slab_unmap_fail;
static uint32_t mapped, restores;
static uint64_t available, ceiling;
static bool emergency;
static unsigned char expected[65536];

static uint32_t map(uint64_t a, uint64_t n)
{
    if (a >= ARENA && a < ARENA + sizeof(storage)) {
        assert(n == O2N_ZRAM_SLAB);
        if (ceiling) {
            if (!o2n_zram_slab_fits(&z, available)) {
                z.slab_denied++;
                return O2N_COMMIT_RC_LIMIT;
            }
            available -= n;
        }
        if (slab_fail) {
            return 1;
        }
        if (late_write) {
            assert(ro);
            heap[0][C - 1] ^= 1;
        }
        mapped++;
    } else {
        assert(a >= BASE && a < BASE + (N * C) && n == C);
        if (emergency && z.spares == 2) {
            return O2N_COMMIT_RC_LIMIT;
        }
        if (map_fail) {
            return 1;
        }
        restores++;
        memset((void *)(uintptr_t)a, 0, n);
    }
    return 0;
}

static uint32_t unmap(uint64_t a, uint64_t n)
{
    if (a >= ARENA && a < ARENA + sizeof(storage)) {
        assert(mapped && n == O2N_ZRAM_SLAB);
        if (slab_unmap_fail) {
            return 1;
        }
        mapped--;
    } else {
        assert(a >= BASE && a < BASE + (N * C));
        if (unmap_fail) {
            return 1;
        }
        ro = false;
    }
    if (ceiling) {
        available += n;
        if (available > ceiling) {
            available = ceiling;
        }
    }
    memset((void *)(uintptr_t)a, 0xcd, n);
    return 0;
}

static bool plain(uint64_t a, uint64_t n)
{
    return a >= BASE && a + n <= BASE + (N * C) && !ro;
}

static uint32_t protect(uint64_t a, uint64_t n, bool writable)
{
    assert(ro == writable && n == C);
    if (race && !writable) {
        ((unsigned char *)(uintptr_t)a)[27] ^= 1;
    }
    ro = !writable;
    return 0;
}

static int zero(const void *p, size_t n)
{
    const unsigned char *b = p;
    assert(ro);
    for (size_t i = 0; i < n; i++) {
        if (b[i]) {
            return 0;
        }
    }
    return 1;
}

static void removed(uint64_t a, uint64_t n)
{
    o2n_zram_remove(&z, a, n);
}

static uint32_t query(uint64_t a, uint64_t *end, bool *resident)
{
    *end = (a & ~(C - 1)) + C;
    *resident = !o2n_gb_is_out(&g, a);
    return 0;
}

static const O2nReclaimOps ops = {plain, protect, unmap, zero};
static const O2nGbOps gb_ops = {unmap, map, zero};
static uint32_t now;

static uint32_t back(uint64_t a, bool fault)
{
    return o2n_zram_restore(&z, a, now, fault);
}

static uint32_t materialize(uint64_t a, uint64_t n)
{
    return o2n_zram_back(&z, &g, a, n, back);
}

static void fault_in(uint64_t a)
{
    assert(o2n_gb_is_out(&g, a) && !back(a, true));
    assert(o2n_gb_forget(&g, a, C) == C);
    g.taken += C;
}

static void discard(uint64_t a, uint64_t n)
{
    assert(!o2n_gb_phys_unmap(&g, NULL, a, n, &gb_ops, query).rc);
}

static void empty(void)
{
    assert(!ro && !mapped && !z.spares && !z.chunks && !z.payload && !z.slabs && !g.out);
    for (unsigned i = 0; i < O2N_ZRAM_CAP / O2N_ZRAM_SLAB; i++) {
        assert(!z.used[i] && !z.mapped[i]);
    }
}

static void pattern(unsigned seed, unsigned random_bytes)
{
    unsigned r = seed;
    for (unsigned i = 0; i < C; i++) {
        r = r * 1664525u + 1013904223u;
        expected[i] = i < random_bytes ? r >> 24 :
                      (seed & 1) ? (i % 4096 == 32 ? seed : 0) : (i % 128) ^ (i >> 12);
    }
}

static void save(unsigned i)
{
    uint64_t a = BASE + i * C;
    o2n_zram_track(&z, a, C);
    memcpy(heap[i], expected, C);
    O2nReclaimResult result = i & 1 ?
        o2n_zram_save_hashed(&z, &g, a, now, &ops, o2n_gb_hash(heap[i], C), NULL) :
        o2n_zram_save(&z, &g, a, now, &ops);
    assert(result == O2N_RECLAIM_DONE);
    assert(o2n_zram_out(&z, a) && pages[i].bytes <= O2N_ZRAM_LIMIT);
    assert(o2n_gb_is_out(&g, a) && !ro);
}

static void failures(void)
{
    pattern(42, 65536);
    memcpy(heap[0], expected, C);
    assert(o2n_zram_save(&z, &g, BASE, now, &ops) == O2N_RECLAIM_BUSY);
    o2n_zram_track(&z, BASE, C);
    assert(o2n_zram_save(&z, &g, BASE, now, &ops) == O2N_RECLAIM_NOT_ZERO);
    assert(!memcmp(heap[0], expected, C) && z.skips == 1);
    empty();
    now += 60;
    pattern(4, 0);
    memcpy(heap[0], expected, C);
    race = true;
    assert(o2n_zram_save(&z, &g, BASE, now, &ops) == O2N_RECLAIM_NOT_ZERO);
    race = false;
    assert(z.races == 1 && heap[0][27] == (expected[27] ^ 1));
    assert(!o2n_zram_eligible(&z, BASE, now + 29));
    empty();
    now += 60;
    slab_fail = true;
    assert(o2n_zram_save(&z, &g, BASE, now, &ops) == O2N_RECLAIM_NOT_ZERO);
    slab_fail = false;
    assert(o2n_zram_eligible(&z, BASE, now));
    empty();
    now += 120;
    unmap_fail = true;
    assert(o2n_zram_save(&z, &g, BASE, now, &ops) == O2N_RECLAIM_FAILED);
    unmap_fail = false;
    empty();
    now += 240;
    late_write = true;
    unsigned char tail = heap[0][C - 1];
    assert(o2n_zram_save(&z, &g, BASE, now, &ops) == O2N_RECLAIM_NOT_ZERO);
    assert(z.races == 2 && heap[0][C - 1] == (tail ^ 1));
    late_write = false;
    empty();
    now += 480;
    save(0);
    map_fail = true;
    assert(back(BASE, true) && o2n_zram_out(&z, BASE));
    map_fail = false;
    uint16_t bytes = pages[0].bytes;
    pages[0].bytes = 1;
    assert(back(BASE, true) && o2n_zram_out(&z, BASE));
    pages[0].bytes = bytes;
    pages[0].tag ^= 1;
    assert(back(BASE, true) && o2n_zram_out(&z, BASE));
    pages[0].tag ^= 1;
    fault_in(BASE);
    assert(!memcmp(heap[0], expected, C));
    discard(BASE, C);
    empty();
}

static void ranges(void)
{
    /* A mostly random prefix with a compressible tail is just over the cap. */
    pattern(7, 49 * 1024);
    memcpy(heap[0], expected, C);
    o2n_zram_track(&z, BASE, C);
    assert(o2n_zram_save(&z, &g, BASE, now, &ops) == O2N_RECLAIM_NOT_ZERO);
    assert(z.skips == 2 && !memcmp(heap[0], expected, C));
    discard(BASE, C);
    empty();
    pattern(7, 0);
    for (unsigned i = 0; i < 3; i++) { /* pool, DSP and SVC subranges */
        save(i);
        uint64_t a = BASE + i * C, start = a + 123 + i;
        o2n_zram_pin(&z, start, 1);
        assert(!o2n_gb_back(&g, start, 1, &gb_ops));
        assert(!memcmp(heap[i], expected, C) && !o2n_gb_is_out(&g, a));
        assert(o2n_zram_pinned(&z, a) && !o2n_zram_eligible(&z, a, now + 1000));
        o2n_zram_unpin(&z, a, C);
        assert(!o2n_zram_pinned(&z, a) && o2n_zram_eligible(&z, a, now + 1000));
        o2n_zram_pin(&z, start, 1);
        assert(!o2n_zram_eligible(&z, a, now + 1000));
        discard(a, C);
    }
    save(0);
    save(1);
    save(2);
    uint32_t before = restores;
    map_fail = true;
    assert(o2n_gb_phys_unmap(&g, NULL, BASE + 4096, 3 * C - 8192, &gb_ops, query).rc);
    assert(z.chunks == 3 && g.out == 3 * C);
    map_fail = false;
    discard(BASE + 4096, 3 * C - 8192);
    assert(restores == before + 2 && !memcmp(heap[0], expected, 4096));
    assert(!memcmp(heap[2] + C - 4096, expected + C - 4096, 4096));
    discard(BASE, 3 * C);
    empty();
    o2n_zram_track(&z, BASE, C);
    memset(heap[0], 0, C);
    assert(o2n_zram_save(&z, &g, BASE, now, &ops) == O2N_RECLAIM_DONE);
    assert(!z.chunks && !z.slabs && o2n_gb_is_out(&g, BASE));
    discard(BASE, C);
    empty();
}

static uint32_t injected, waits;
static bool owner, pressure;

static uint32_t pool_back(uint64_t a, O2nPoolStats *stats)
{
    assert(owner);
    if (pressure) {
        stats->free_bytes = available;
        if (!o2n_zram_pool_fits(stats)) {
            stats->cause = O2N_POOL_RESERVE;
            stats->failures[stats->cause]++;
            return O2N_COMMIT_RC_LIMIT;
        }
        available -= C;
    }
    return a == BASE + C && injected ? injected : back(a, false);
}

uint32_t o2n_zram_before_stats(uint64_t a, uint64_t n, O2nPoolStats *stats, bool pool)
{
    assert(stats && pool);
    assert(!owner);
    owner = true;
    uint32_t rc = o2n_zram_back_pool(&z, &g, a, n, pool_back, stats);
    if (!rc) {
        o2n_zram_pin_pool(&z, a, n);
    }
    owner = false;
    return rc;
}

static void pool_wait(uint32_t rc, uint64_t shortfall)
{
    assert(!shortfall);
    assert(!owner && rc == injected && g.out == C && z.chunks == 1);
    uint32_t want = 0;
    o2n_zram_pool_request(rc, &want);
    assert(want == (uint32_t)o2n_commit_rc_waits(rc));
    waits++;
    if (injected == O2N_COMMIT_RC_LIMIT && waits > O2N_COMMIT_OOM_TRIES) {
        injected = 0;
    }
}

static void pool_retry(void)
{
    O2nPoolStats stats = {0};
    O2nCommit commit = {0};
    o2n_commit_wait_setup(&commit, 5, 1);
    uint32_t limit = o2n_commit_tries(&commit, 2);
    assert(limit == 1000);
    uint64_t need = O2N_GB_FAULT_RESERVE + C;
    assert(!o2n_zram_can_trim(need - 1, 2));
    assert(!o2n_zram_can_trim(need, 3));
    assert(o2n_zram_can_trim(need - O2N_ZRAM_SLAB, 3));
    assert(!o2n_zram_can_trim(need - O2N_ZRAM_SLAB - 1, 3));
    pattern(17, 0);
    save(0);
    save(1);
    uint32_t before = restores, retries;
    injected = UINT32_MAX;
    assert(o2n_zram_prepare_pool(BASE, 2 * C, limit, pool_wait, &retries, &stats) == injected);
    assert(!waits && !retries && restores == before + 1);
    injected = O2N_COMMIT_RC_CARD;
    assert(o2n_zram_prepare_pool(BASE, 2 * C, 3, pool_wait, &retries, &stats) == injected);
    assert(waits == 3 && retries == 3);
    injected = O2N_COMMIT_RC_LOCK;
    assert(o2n_zram_prepare_pool(BASE, 2 * C, 3, pool_wait, &retries, &stats) == injected);
    assert(waits == 6 && retries == 3);
    waits = 0;
    injected = O2N_COMMIT_RC_NOMEM;
    assert(o2n_zram_prepare_pool(BASE, 2 * C, limit, pool_wait, &retries, &stats) == injected);
    assert(waits == limit && retries == waits);
    injected = O2N_COMMIT_RC_LIMIT;
    waits = 0;
    assert(o2n_zram_prepare_pool(BASE, 2 * C, O2N_COMMIT_OOM_TRIES, pool_wait, &retries, &stats) ==
           O2N_COMMIT_RC_LIMIT);
    assert(waits == O2N_COMMIT_OOM_TRIES && retries == waits);
    assert(!o2n_zram_prepare_pool(BASE, 2 * C, limit, pool_wait, &retries, &stats));
    assert(retries == 1 && restores == before + 2);
    assert(!memcmp(heap[0], expected, C) && !memcmp(heap[1], expected, C));
    assert(!o2n_zram_eligible(&z, BASE + C, now + 1000));
    discard(BASE, 2 * C);
    empty();
}

static void pending_wait(uint32_t rc, uint64_t shortfall)
{
    assert(!owner && rc == O2N_COMMIT_RC_LIMIT);
    assert(shortfall == O2N_GB_FAULT_RESERVE + z.chunks * C - available);
    ++waits;
}

static void reserve_wait(uint32_t rc, uint64_t shortfall)
{
    pending_wait(rc, shortfall);
    ++g_o2n_commit.oom_empty;
}

static void pool_reserve(void)
{
    const uint64_t mib = 1ull << 20, span = 181 * C;
    O2nPoolStats stats = {0};
    uint32_t retries;
    pressure = true;
    waits = 0;
    pattern(17, 0);
    /* An unaligned 11.3 MiB pool with just 2 MiB compressed, including
       both edge chunks. A compressed neighbour is outside the range. */
    for (unsigned i = 0; i < 31; ++i) {
        save(i);
    }
    save(180);
    save(181);
    available = 7 * mib;
    assert(o2n_zram_prepare_pool(BASE + 1, span - 2, 0, reserve_wait, &retries, &stats) ==
           O2N_COMMIT_RC_LIMIT);
    assert(!waits && stats.need_bytes == 2 * mib && stats.free_bytes == available);
    assert(!stats.emergency && stats.failures[O2N_POOL_RESERVE] == 1);
    assert(o2n_zram_prepare_pool(BASE, span + 1, 1000, reserve_wait, &retries, &stats) ==
           O2N_COMMIT_RC_LIMIT);
    assert(retries == 10 && waits == retries && stats.need_bytes == 2 * mib + C);
    assert(!o2n_zram_pinned(&z, BASE) && z.chunks == 33);
    fault_in(BASE + span);
    available = 6 * mib - 1;
    assert(o2n_zram_prepare_pool(BASE, span, 1000, reserve_wait, &retries, &stats) ==
           O2N_COMMIT_RC_LIMIT);
    assert(retries == 10 && z.chunks == 32 && stats.need_bytes == 2 * mib);
    available = 7 * mib;
    assert(!o2n_zram_prepare_pool(BASE + 1, span - 2, 1000, reserve_wait, &retries, &stats));
    assert(retries == 1 && available == 5 * mib && !stats.need_bytes && !z.chunks);
    assert(o2n_zram_pinned(&z, BASE) && o2n_zram_pinned(&z, BASE + 180 * C));
    discard(BASE, span + C);
    empty();
    save(0);
    save(1);
    available = O2N_GB_FAULT_RESERVE + C;
    assert(o2n_zram_prepare_pool(BASE, 2 * C, 0, reserve_wait, &retries, &stats) ==
           O2N_COMMIT_RC_LIMIT);
    assert(!stats.emergency && stats.need_bytes == C && available == O2N_GB_FAULT_RESERVE);
    /* No completed pass. Retry at half the budget, then stop if stuck. */
    available = 4 * mib + C - 1;
    assert(o2n_zram_prepare_pool(BASE, 2 * C, 1000, pending_wait, &retries, NULL) ==
           O2N_COMMIT_RC_LIMIT);
    assert(retries == 500 && z.chunks == 1);
    available = 4 * mib + C;
    assert(!o2n_zram_prepare_pool(BASE, 2 * C, 10, pending_wait, &retries, NULL));
    assert(retries == 5 && available == 4 * mib);
    discard(BASE, 2 * C);
    empty();
    pressure = false;
    available = 0;
}

static bool timeout(uint64_t end)
{
    static uint64_t calls;
    return end && ++calls >= end;
}

static void compact_test(void)
{
    const unsigned count = O2N_ZRAM_UNITS + 8;
    pattern(17, 0);
    for (unsigned i = 0; i < count; i++) {
        save(i);
    }
    O2nZramStats s = o2n_zram_stats(&z);
    assert(s.used_slots == count && s.sparse25 == 1 && s.sparse50 == 1);
    assert(z.spares == 2 && mapped == 4);
    assert(pages[0].slab == 0 && z.mapped[0] && z.slabs == mapped * O2N_ZRAM_SLAB);
    assert(s.holes == z.spares * O2N_ZRAM_SLAB + (O2N_ZRAM_UNITS - 8) * O2N_ZRAM_UNIT);
    assert(s.align_waste == count * O2N_ZRAM_UNIT - z.payload);
    assert(!o2n_zram_compact(&z, 1, timeout, 0)); /* first slab full */
    for (unsigned i = 0; i < 8; i++) {
        discard(BASE + i * C, C);
    }
    uint64_t payload = z.payload;
    assert(!o2n_zram_compact(&z, 1, timeout, 5));
    slab_unmap_fail = true;
    assert(!o2n_zram_compact(&z, 1, timeout, 0));
    slab_unmap_fail = false;
    assert(z.payload == payload && z.used[0] == O2N_ZRAM_UNITS - 8 && z.used[1] == 8);
    assert(o2n_zram_compact(&z, 1, timeout, 0) == O2N_ZRAM_SLAB);
    assert(z.compacted_slabs == 1 && z.moved_chunks == 8 && z.compacted_bytes == O2N_ZRAM_SLAB);
    assert(z.used[0] == O2N_ZRAM_UNITS && !z.mapped[1] && !z.used[1] && z.payload == payload);
    for (unsigned i = 8; i < count; i++) {
        uint64_t a = BASE + i * C;
        if (i == O2N_ZRAM_UNITS) {
            pages[i].tag ^= 1;
            assert(back(a, true) && o2n_zram_out(&z, a));
            pages[i].tag ^= 1;
        }
        fault_in(a);
        assert(!memcmp(heap[i], expected, C));
        discard(a, C);
    }
    empty();
}

static void pressure_test(void)
{
    uint64_t failures_before = z.failures;
    assert(!o2n_zram_slab_fits(&z, 6ull << 20));
    z.freed_chunks = 5;
    assert(!o2n_zram_slab_fits(&z, O2N_ZRAM_SLAB + C - 1));
    assert(o2n_zram_slab_fits(&z, O2N_ZRAM_SLAB + C));
    z.freed_chunks = 0;
    ceiling = available = O2N_GB_FAULT_RESERVE + O2N_ZRAM_SLAB;
    pattern(7, 15500); /* sixteen 1 KiB units per chunk */
    for (unsigned i = 0; i < N; i++) {
        if (i == 16) {
            assert(z.used[0] == O2N_ZRAM_UNITS && z.spares == 2);
            /* Full payload slab, sudden burst. Even the next five returns
               cannot satisfy the ordinary 16 MiB reserve guard. */
            ceiling = 6ull << 20;
            available = 0;
            assert(!o2n_zram_slab_fits(&z, available));
        }
        save(i);
        if (i >= 16) {
            assert(z.spares && !o2n_gb_phys_fits(available, O2N_ZRAM_SLAB));
        }
    }
    assert(z.chunks == N && z.failures == failures_before);
    assert(mapped == N / 16 + 2 && z.spares == 2);
    ceiling = 0;
    emergency = true;
    fault_in(BASE);
    emergency = false;
    assert(z.spares == 1 && !memcmp(heap[0], expected, C));
    discard(BASE, 16 * C);
    assert(z.spares == 2);
    discard(BASE + 16 * C, 32 * C);
    assert(z.spares == 2 && mapped == N / 16 - 1);
    discard(BASE + 48 * C, (N - 48) * C);
    empty();
}

static void reject_test(void)
{
    const unsigned delays[] = {60, 300, 1800, 1800};
    uint64_t repeats = z.repeats, hits = z.cooldown_hits;
    pattern(99, C);
    memcpy(heap[0], expected, C);
    o2n_zram_track(&z, BASE, C);
    now = 65520;
    for (unsigned i = 0; i < 4; i++) {
        assert(o2n_zram_save(&z, &g, BASE, now, &ops) == O2N_RECLAIM_NOT_ZERO);
        assert(!pages[0].heat && !o2n_zram_eligible(&z, BASE, now + delays[i] - 1));
        now += delays[i];
        assert(o2n_zram_eligible(&z, BASE, now));
    }
    assert(z.repeats == repeats + 3 && z.cooldown_hits == hits + 4);
    pattern(17, 0);
    save(0);
    fault_in(BASE);
    now += 30;
    pattern(99, C);
    memcpy(heap[0], expected, C);
    assert(o2n_zram_save(&z, &g, BASE, now, &ops) == O2N_RECLAIM_NOT_ZERO);
    assert(z.repeats == repeats + 3 && o2n_zram_eligible(&z, BASE, now + 60));
    discard(BASE, C);
    empty();
}

static uint32_t seconds(void)
{
    return now;
}

static void age_test(void)
{
    z.seconds = seconds;
    now = 65530;
    o2n_zram_track(&z, BASE, C);
    assert(o2n_zram_age_floor(10, 128ull << 20, false) == 10);
    assert(!o2n_zram_age_floor(10, (128ull << 20) - 1, false));
    assert(!o2n_zram_age_floor(10, 256ull << 20, true));
    assert(o2n_zram_mature_mode(&z, BASE, now, !o2n_zram_age_floor(10, 127ull << 20, false), false));
    assert(o2n_zram_mature_mode(&z, BASE, now, !o2n_zram_age_floor(10, 256ull << 20, true), true));
    assert(!o2n_zram_mature_mode(&z, BASE, now + 3, false, true));
    assert(o2n_zram_mature_mode(&z, BASE, now + 4, false, true));
    assert(!o2n_zram_mature(&z, BASE, now + 4, false));
    now += 14;
    o2n_zram_track(&z, BASE, C);
    assert(!o2n_zram_mature(&z, BASE, now, false));
    assert(o2n_zram_mature(&z, BASE, now, true));
    assert(!o2n_zram_mature(&z, BASE, now, false) && z.age_skips == 4);
    now++;
    assert(o2n_zram_mature(&z, BASE, now, false));
    uint64_t fast5 = z.fast_refaults_5s, fast30 = z.fast_refaults_30s;
    pattern(17, 0);
    for (unsigned i = 0; i < 3; i++) {
        save(0);
        now += i == 0 ? 5 : i == 1 ? 30 : 31;
        fault_in(BASE);
        assert(o2n_zram_mature(&z, BASE, now + 30, false) == (i == 2));
        assert(o2n_zram_mature(&z, BASE, now + 30, true));
        assert(!o2n_zram_eligible(&z, BASE, now + 29));
        discard(BASE, C);
    }
    assert(z.fast_refaults_5s == fast5 + 1 && z.fast_refaults_30s == fast30 + 2);
    z.hot_backoff = true;
    now = 65520;
    save(0);
    now += 5;
    fault_in(BASE);
    assert(!o2n_zram_eligible(&z, BASE, now + 29));
    assert(o2n_zram_eligible(&z, BASE, now + 30));
    assert(!o2n_zram_mature(&z, BASE, now + 30, false));
    assert(o2n_zram_mature(&z, BASE, now + 30, true));
    assert(!o2n_zram_mature_mode(&z, BASE, now + 89, false, true));
    assert(!o2n_zram_mature(&z, BASE, now + 119, false));
    assert(o2n_zram_mature(&z, BASE, now + 120, false));
    /* Same mapping, now past the first hold. A second 30 s return
       extends the hold to 105 s. Further returns cap it at 120 s. */
    uint64_t reject5 = z.hot_rejects_5s, reject30 = z.hot_rejects_30s;
    now += 120;
    for (unsigned i = 0; i < 3; ++i) {
        save(0);
        now += i == 1 ? 5 : 30;
        fault_in(BASE);
        assert(pages[0].fast_streak == (i ? 3 : 2));
        unsigned cooldown = 60u << i;
        unsigned hold = i ? 120u : 105u;
        assert(!o2n_zram_eligible(&z, BASE, now + cooldown - 1));
        assert(o2n_zram_eligible(&z, BASE, now + cooldown));
        now += cooldown + hold;
        assert(!o2n_zram_mature_mode(&z, BASE, now - 1, false, true));
        assert(o2n_zram_mature(&z, BASE, now - 1, true));
        assert(o2n_zram_mature(&z, BASE, now, false));
    }
    assert(z.hot_rejects_5s == reject5 + 1 && z.hot_rejects_30s == reject30 + 2);
    assert(!o2n_pack_skip_age(3, 128ull << 20, false, true));
    assert(o2n_pack_skip_age(0, 128ull << 20, false, true));
    assert(!o2n_pack_skip_age(3, 127ull << 20, false, false));
    assert(o2n_pack_skip_age(3, 512ull << 20, true, false));
    save(0);
    now += 31;
    fault_in(BASE);
    assert(!pages[0].fast_streak);
    now += 480;
    save(0);
    now++;
    fault_in(BASE);
    assert(pages[0].fast_streak == 1);
    discard(BASE, C);
    assert(!pages[0].fast_streak);
    z.hot_backoff = false;
    z.seconds = NULL;
    empty();
}

static void hot_release_test(void)
{
    uint64_t fast = z.hot_rejects_5s, warm = z.hot_rejects_30s;
    z.seconds = seconds;
    now = 65530;
    pattern(23, 0);
    for (unsigned i = 0; i < 6; i++) {
        save(0);
        now += i & 1 ? 30 : 5;
        fault_in(BASE);
        /* Includes clock wrap and both the 240 s and 480 s cooldowns. */
        assert(!o2n_zram_hot_ready(&z, BASE, now + 1, true));
        assert(!o2n_zram_eligible(&z, BASE, now + 1));
        now += 2;
        assert(!o2n_zram_hot_ready(&z, BASE, now, false));
        assert(o2n_zram_hot_ready(&z, BASE, now, true));
        assert(o2n_zram_eligible(&z, BASE, now));
        /* A bypassed sample may be deferred. Its normal hold must survive. */
        assert(!o2n_zram_hot_ready(&z, BASE, now, false));
    }
    assert(z.hot_rejects_5s == fast + 6 && z.hot_rejects_30s == warm + 6);
    assert(o2n_pack_refault_hold(1, 5, 1, 0) == 90);
    assert(o2n_pack_refault_hold(1, 6, 1, 0) == 60);
    assert(o2n_pack_refault_hold(2, 5, 2, 0) == 120);
    assert(o2n_pack_refault_hold(2, 30, 2, 0) == 105);
    discard(BASE, C);
    z.seconds = NULL;
    empty();
}

static uint32_t normal_restore(uint64_t a, bool fault)
{
    assert(!fault && !o2n_zram_card_request(&z, a));
    assert(o2n_zram_trim_normal(&z, available));
    assert(z.freed_chunks == 1); /* trim spends nothing; the remap itself costs one */
    assert(o2n_gb_phys_fits(available, C));
    return o2n_zram_restore(&z, a, now, false);
}

static void finish_spill(O2nZramCard *card)
{
    for (unsigned i = 0; i < card->write_count; i++) {
        O2nCardWrite *w = &card->writes[i];
        w->crc = o2n_zram_card_crc(card->buffer + i * card->slot_bytes, w->bytes);
    }
    o2n_zram_card_finish(&z, true);
}

static void normal_card_read(void)
{
    static O2nZramCard card;
    static O2nCardLink links[N];
    o2n_zram_card_init(&z, &card, links, 1);
    pattern(17, 0);
    for (unsigned i = 0; i < 11; i++) {
        save(i);
    }
    for (unsigned i = 0; i < 2; i++) {
        assert(o2n_zram_card_begin(&z, now, true, 1));
        if (!i) {
            memcpy(card.input, card.buffer, card.writes[0].bytes);
        }
        finish_spill(&card);
    }
    discard(BASE + 2 * C, 9 * C);
    assert(!z.payload && z.chunks == 2 && z.spares == 3 && z.freed_chunks == 1);
    assert(o2n_zram_card_request(&z, BASE));
    O2nCardRead r;
    assert(o2n_card_read_begin(&z, &r, 0));
    assert(o2n_zram_card_crc(card.input, r.bytes) == r.crc);
    o2n_card_read_finish(&z, &r, true);
    assert(o2n_zram_card_request(&z, BASE + C));
    for (unsigned i = 1; i < O2N_CARD_STAGES; i++) {
        card.staged[i] = N + i;
    }
    assert(!o2n_card_read_begin(&z, &r, 0));
    card.staged[1] = 0;
    assert(o2n_card_read_begin(&z, &r, 0));
    assert(card.staged[0] == 1);
    o2n_card_read_finish(&z, &r, true);
    for (unsigned i = 2; i < O2N_CARD_STAGES; i++) {
        card.staged[i] = 0;
    }
    available = O2N_GB_FAULT_RESERVE;
    ceiling = available + 4 * O2N_ZRAM_SLAB;
    assert(!o2n_zram_trim_normal(&z, available + C));
    assert(!o2n_zram_trim_normal(&z, available + C - O2N_ZRAM_SLAB - 1));
    slab_unmap_fail = true;
    assert(!o2n_zram_trim_normal(&z, available));
    assert(mapped == 3 && z.spares == 3 && z.freed_chunks == 1);
    slab_unmap_fail = false;
    assert(!o2n_zram_back(&z, &g, BASE, C, normal_restore));
    assert(!memcmp(heap[0], expected, C));
    assert(z.chunks == 1 && mapped == 2 && z.spares == 2 && !z.freed_chunks);
    assert(available == O2N_GB_FAULT_RESERVE + O2N_ZRAM_SLAB);
    available = O2N_GB_FAULT_RESERVE;
    assert(!o2n_zram_trim_normal(&z, available));
    save(2);
    assert(z.spares == 1 && mapped == 2 && z.freed_chunks == 1);
    ceiling = 0;
    discard(BASE, 3 * C);
    empty();
}

static void spill_pressure(void)
{
    enum { SPILL_N = O2N_CARD_BATCH + 1, SPARES0 = SPILL_N / 5, FREED0 = SPILL_N % 5 };
    static O2nZramCard card;
    static O2nCardLink links[N];
    o2n_zram_card_init(&z, &card, links, 2);
    pattern(17, 0);
    for (unsigned i = 0; i < SPILL_N; i++) {
        save(i);
    }
    assert(z.spares == SPARES0 && z.freed_chunks == FREED0);
    assert(o2n_zram_card_begin(&z, now, true, O2N_CARD_BATCH));
    assert(card.write_count == O2N_CARD_BATCH);
    finish_spill(&card);
    assert(z.freed_chunks == FREED0 && z.spares == 2);
    assert(o2n_zram_card_begin(&z, now, true, O2N_CARD_BATCH));
    assert(card.write_count == SPILL_N - O2N_CARD_BATCH);
    finish_spill(&card);
    assert(z.freed_chunks == FREED0 && z.spares == 2);
    assert(!z.payload && mapped == 2 && card.spilled_chunks == SPILL_N);
    available = O2N_GB_FAULT_RESERVE;
    ceiling = available + 4 * O2N_ZRAM_SLAB;
    assert(!o2n_zram_slab_fits(&z, available));
    save(SPILL_N);
    assert(z.spares == 1 && mapped == 2 && z.freed_chunks == FREED0 + 1);
    assert(o2n_zram_card_begin(&z, now, true, 1));
    finish_spill(&card);
    assert(!z.payload && card.spilled_chunks == SPILL_N + 1 && z.spares == 2);
    assert(!z.slab_denied && z.freed_chunks == FREED0 + 1);
    uint64_t before = available;
    uint64_t reserve = O2N_GB_FAULT_RESERVE;
    assert(!o2n_zram_trim_for_map(&z, reserve + C, C));
    assert(!o2n_zram_trim_for_map(&z, reserve, UINT64_MAX));
    slab_unmap_fail = true;
    assert(!o2n_zram_trim_for_map(&z, reserve, C));
    assert(z.spares == 2 && available == before);
    slab_unmap_fail = false;
    uint64_t released = o2n_zram_trim_for_map(&z, reserve, C);
    assert(released == O2N_ZRAM_SLAB && z.spares == 1);
    assert(o2n_gb_phys_fits(reserve + released, C));
    assert(!o2n_gb_phys_fits(reserve - 1, C));
    o2n_zram_trim(&z);
    assert(!mapped && !z.spares && !z.freed_chunks && available == before + 2 * O2N_ZRAM_SLAB);
    /* After a full trim with active SD swap room, allow one bootstrap slab
       above the 2 MiB floor so compressible stores cannot deadlock below 16 MiB. */
    assert(!o2n_zram_slab_fits(&z, (2ull << 20) + O2N_ZRAM_SLAB - 1));
    assert(o2n_zram_slab_fits(&z, (2ull << 20) + O2N_ZRAM_SLAB));
    uint32_t saved_log_slots = card.log.nslots;
    uint32_t saved_free_slot = card.free_slot;
    card.log.nslots = 0;
    card.free_slot = 0;
    assert(o2n_zram_slab_fits(&z, (2ull << 20) + O2N_ZRAM_SLAB));
    card.free_slot = card.capacity;
    assert(!o2n_zram_slab_fits(&z, (2ull << 20) + O2N_ZRAM_SLAB));
    card.log.nslots = saved_log_slots;
    card.free_slot = saved_free_slot;
    assert(o2n_zram_slab_fits(&z, reserve));
    /* Simulate a fall between the supervisor sample and the map callback.
       Even the card bootstrap exception must not fund a speculative slab. */
    available = reserve;
    assert(!o2n_zram_prime(&z, 64ull << 20));
    assert(!z.priming && !z.spares && available == reserve);
    card.disabled = true;
    assert(!o2n_zram_slab_fits(&z, reserve));
    card.disabled = false;
    ceiling = 0;
    discard(BASE, (SPILL_N + 1) * C);
    empty();

    save(0);
    assert(o2n_zram_card_begin(&z, now, true, 1));
    finish_spill(&card);
    assert(z.chunks == 1 && !z.payload && z.spares == 1 && z.freed_chunks == 1);
    discard(BASE, C);
    empty();
}

#ifdef O2N_TEST_COPY_FAULT
/* Link with -Wl,--wrap=o2n_memcpy to inject damage only into the final copy. */
static uint64_t damage_at;
void __real_o2n_memcpy(void *dst, const void *src, size_t n);
void __wrap_o2n_memcpy(void *dst, const void *src, size_t n)
{
    __real_o2n_memcpy(dst, src, n);
    if (damage_at && (uintptr_t)dst == damage_at && n == C) {
        ((unsigned char *)dst)[n - 1] ^= 1;
    }
}
#endif

static void restore_checks(void)
{
    static O2nZramAudit audit;
    O2nZramCheck c;
    const unsigned slot = 7;
    uint64_t a = BASE + slot * C;
    assert(!o2n_zram_last_check(&z, a, &c));
    z.audit = &audit;
    pattern(23, 128);
    uint64_t before = o2n_gb_hash(expected, C);
    O2nRecordWatch w;
    uint64_t pair[2];
    memcpy(pair, expected + 0xc070, sizeof(pair));
    assert(!o2n_zram_watch(&z, a + C - 8, 0, pair));
    assert(o2n_zram_watch(&z, a + 0xc070, 42, pair));
    o2n_zram_track(&z, a, 2 * C);
    audit.hold = true;
    assert(!o2n_zram_eligible(&z, a, now) && audit.held == 1);
    assert(o2n_zram_eligible(&z, a + C, now));
    audit.hold = false;
    save(slot);
    map_fail = true;
    assert(back(a, false) && o2n_zram_out(&z, a));
    assert(o2n_zram_last_check(&z, a, &c) && c.stage == O2N_CHECK_MAP && c.rc);
    assert(audit.maps_failed == 1 && !audit.mismatches && !c.restore_id);
    map_fail = false;
    uint16_t bytes = pages[slot].bytes;
    pages[slot].bytes = 1;
    assert(back(a, true) == UINT32_MAX && o2n_zram_out(&z, a));
    assert(o2n_zram_last_check(&z, a, &c) && c.stage == O2N_CHECK_DECODE);
    pages[slot].bytes = bytes;
    pages[slot].tag ^= 1;
    assert(back(a, true) == UINT32_MAX && o2n_zram_out(&z, a));
    assert(o2n_zram_last_check(&z, a, &c) && c.stage == O2N_CHECK_TAG);
    pages[slot].tag ^= 1;
    assert(!back(a, true));
    o2n_zram_before_resume(&z, a);
    assert(o2n_zram_last_check(&z, a + 0xc078, &c) && c.stage == O2N_CHECK_OK);
    assert(c.fault && c.full && c.addr == a && c.save_id < c.restore_id);
    assert(c.before == before && c.decoded == before && c.copied == before && c.resume == before);
    assert(o2n_zram_watch_get(&z, a + 0xc070, &w) && w.source == 42 && w.valid == 31);
    assert(w.save_id == c.save_id && w.restore_id == c.restore_id);
    for (unsigned i = 0; i < O2N_WATCH_STAGES; i++) {
        assert(!memcmp(w.pair[i], pair, sizeof(pair)));
    }
    o2n_zram_before_resume(&z, a);
    assert(audit.count == 4 && audit.mismatches == 2);
    assert(o2n_gb_forget(&g, a, C) == C);
    discard(a, C);
    assert(!o2n_zram_watch_get(&z, a + 0xc070, &w));
    assert(o2n_zram_watch(&z, a + 0xc070, 43, pair));
    save(slot);
    audit.saved[slot].page_id++; /* simulate a colliding sample */
    assert(!back(a, false));
    heap[slot][0xc078] ^= 1;
    o2n_zram_before_resume(&z, a);
    assert(o2n_zram_last_check(&z, a, &c) && c.stage == O2N_CHECK_RESUME);
    assert(!c.fault && !c.full && !c.save_id && c.decoded == c.copied && c.copied != c.resume);
    assert(audit.incomplete == 1 && audit.mismatches == 3 && !o2n_zram_out(&z, a));
    assert(o2n_zram_watch_get(&z, a + 0xc070, &w));
    assert(w.pair[O2N_WATCH_COPY][1] != w.pair[O2N_WATCH_RESUME][1]);
    assert(audit.first_bad.stage == O2N_CHECK_DECODE);
    assert(o2n_gb_forget(&g, a, C) == C);
    discard(a, C);
#ifdef O2N_TEST_COPY_FAULT
    save(slot);
    damage_at = a;
    assert(!back(a, false));
    damage_at = 0;
    o2n_zram_before_resume(&z, a);
    assert(o2n_zram_last_check(&z, a, &c) && c.stage == O2N_CHECK_COPY);
    assert(c.copied != c.decoded && c.copied == c.resume && !o2n_zram_out(&z, a));
    assert(o2n_gb_forget(&g, a, C) == C);
    discard(a, C);
#endif
    o2n_zram_track(&z, a, C);
    memcpy(heap[slot], expected, C);
    race = true;
    assert(o2n_zram_save(&z, &g, a, now, &ops) == O2N_RECLAIM_NOT_ZERO);
    race = false;
    assert(o2n_zram_last_check(&z, a, &c) && c.stage == O2N_CHECK_SOURCE);
    assert(!o2n_gb_is_out(&g, a) && !ro);
    discard(a, C);
    z.audit = NULL;
    empty();
}

static void feedback(void)
{
    O2nZeroFeedback scan = {0};
    o2n_zero_feedback(&scan, 1u << 20, 0);
    assert(!scan.misses);
    for (unsigned i = 0; i < 8; i++) {
        o2n_zero_feedback(&scan, 508u << 20, i & 1 ? 65536 : 0);
        unsigned shift = i < 6 ? (i + 1) / 2 : 3;
        assert(o2n_zero_budget(&scan, 16384, false) == (16384u >> shift));
    }
    O2nZeroRegion region = {0};
    assert(!o2n_zero_skip(&region, 1, 42, false));
    o2n_own_zero_sample(&region, false, &scan);
    assert(region.remaining == 4);
    assert(o2n_zero_skip(&region, 2, 42, false));
    assert(!o2n_zero_skip(&region, 2, 42, true));
    o2n_own_zero_sample(&region, true, &scan);
    assert(!region.remaining && !region.delay);
    assert(scan.reduced == 7 && o2n_zero_budget(&scan, 512, true) == 512);
    assert(!scan.misses);
    o2n_zero_feedback(&scan, 32u << 20, 0);
    o2n_zero_feedback(&scan, 32u << 20, 1u << 20);
    assert(!scan.misses);

    O2nPackFeedback f = {0};
    for (unsigned k = 0; k < 3; k++) {
        for (unsigned i = 0; i < 8; i++) {
            unsigned age = k == 0 && i < 2 ? 5 : k == 1 && i < 4 ? 30 : 31;
            o2n_pack_feedback(&f, 65530, age);
        }
        assert(!o2n_pack_throttle(&f, 1, 511u << 20));
        assert(o2n_pack_throttle(&f, 1, 1091u << 20) == (k < 2));
        assert(!o2n_pack_throttle(&f, 25, 1091u << 20));
    }
}

static void prime_test(void)
{
    empty();
    uint64_t denied = z.slab_denied;
    ceiling = available = 66ull << 20;
    z.disabled = true;
    assert(!o2n_zram_prime(&z, available));
    z.disabled = false;
    assert(!o2n_zram_prime(&z, O2N_GB_FAULT_RESERVE));
    assert(!o2n_zram_prime(&z, (64ull << 20) - 1));
    for (unsigned i = 0; i < O2N_ZRAM_PRIME_SLABS; i++) {
        assert(o2n_zram_prime(&z, available));
    }
    assert(!o2n_zram_prime(&z, available));
    assert(available == (64ull << 20) && z.spares == 8 && mapped == 8);
    available = O2N_GB_FAULT_RESERVE;
    assert(!o2n_zram_slab_fits(&z, available));
    pattern(17, 0);
    save(0);
    assert(mapped == 8 && z.spares == 7 && z.slab_denied == denied);
    assert(available == O2N_GB_FAULT_RESERVE + C);
    assert(o2n_zram_trim_for_map(&z, available, 2 * C) == O2N_ZRAM_SLAB);
    assert(z.spares == 6 && o2n_gb_phys_fits(available, 2 * C));
    assert(!o2n_zram_prime_mode(&z, O2N_GB_FAULT_RESERVE, true));
    available = 66ull << 20;
    assert(!o2n_zram_prime(&z, available));
    assert(o2n_zram_prime_mode(&z, available, true));
    assert(z.spares == 7 && z.chunks == 1 && available == (66ull << 20) - O2N_ZRAM_SLAB);
    assert(o2n_zram_prime_mode(&z, available, true));
    assert(z.spares == 8 && !o2n_zram_prime_mode(&z, available, true));
    available = O2N_GB_FAULT_RESERVE + C - O2N_ZRAM_SLAB - 1;
    slab_unmap_fail = true;
    assert(!o2n_zram_trim_pool(&z, available, C) && z.spares == 8);
    slab_unmap_fail = false;
    assert(o2n_zram_trim_pool(&z, available, C) == 2 * O2N_ZRAM_SLAB);
    assert(!o2n_zram_trim_pool(&z, available, C) && z.spares == 6);
    available = 7ull << 20;
    assert(o2n_zram_trim_pool(&z, available, C) == 4 * O2N_ZRAM_SLAB);
    assert(z.spares == O2N_ZRAM_SPARES && mapped == 3 && z.chunks == 1);
    assert(!o2n_zram_trim_pool(&z, available, C));
    fault_in(BASE);
    discard(BASE, C);
    empty();
    available = ceiling;
    assert(o2n_zram_prime(&z, available));
    o2n_zram_trim(&z);
    empty();
    ceiling = available = 0;
}

static void missing_storage(void)
{
    static O2nZram unready;
    static O2nZramCard card;
    O2nCardRead read = {0};
    o2n_zram_track(NULL, 1, C);
    o2n_zram_pin(NULL, 1, C);
    o2n_zram_remove(NULL, 1, C);
    o2n_zram_before_resume(NULL, 1);
    o2n_zram_trim(NULL);
    assert(!o2n_zram_trim_normal(NULL, 0));
    assert(!o2n_zram_stats(NULL).allocated);
    assert(!o2n_zram_watch(NULL, 1, 2, NULL));
    assert(!o2n_zram_watch_get(NULL, 1, NULL));
    assert(!o2n_zram_last_check(NULL, 1, NULL));
    assert(o2n_zram_save(NULL, NULL, C, 0, NULL) == O2N_RECLAIM_BUSY);
    assert(o2n_zram_restore(&unready, C, 0, false) == UINT32_MAX);
    unready.card = &card;
    assert(!o2n_zram_card_request(&unready, C));
    assert(!o2n_card_read_begin(&unready, &read, 1));
    assert(!o2n_card_read_finish(&unready, NULL, true));
    assert(!o2n_zram_card_begin(&unready, 0, false, 1));
    assert(!o2n_zram_card_crc(NULL, 1));
    o2n_card_signal(&card, NULL);
    o2n_card_signal(NULL, &card.work_seq);
    o2n_card_result(NULL);
    assert(!card.work_seq && !card.result_seq);
}

static void heap_spill_age(void)
{
    static O2nZramCard card;
    /* Private records of two, three and three pages. Tag the last as GPU. */
    uint8_t store[8 * 4096] = {[1] = 16, [2 * 4096 + 1] = 32, [5 * 4096 + 1] = 32};
    uint32_t records[] = {1, 3, 6};
    uint64_t tags[8] = {[5] = 1};
    uint64_t was = 2;
    uint8_t age[3] = {0};
    card.capacity = 64;
    card.slot_bytes = O2N_CARDLOG_SLOT;
    o2n_cardlog_init(&card.log, card.capacity, card.log_bits, card.log_used);
    O2nHeapCard *h = &card.heap;
    h->store = (uintptr_t)store;
    h->pages = 8;
    h->count = 3;
    h->records = records;
    h->age = age;
    h->pool_tags = tags;
    h->was = &was;
    h->next_scan = 15;
    assert(!o2n_heap_card_begin_mode(&card, 1, true));
    assert(!age[0] && !age[1]);
    h->restore_rescue = true;
    assert(o2n_heap_card_begin_mode(&card, 2, true));
    assert(card.write_count == 1 && h->write_idx[0] == 1 && !age[1]);
    assert(!o2n_heap_card_finish(&card, false));

    for (unsigned emergency = 0; emergency <= 1; emergency++) {
        for (unsigned restored = 0; restored <= 1; restored++) {
            card.disabled = false;
            h->cursor = h->next_scan = 0;
            h->restore_rescue = !emergency;
            h->count = 1;
            records[0] = 3;
            was = restored;
            age[0] = 0;
            unsigned threshold = restored ? 5 : 2;
            for (unsigned i = 1; i <= threshold; i++) {
                assert(o2n_heap_card_begin_mode(&card, i * 15, emergency) == (i == threshold));
                assert(age[0] == i);
            }
            assert(!o2n_heap_card_finish(&card, false));
        }
    }
}

/* A 64 KiB GPU run can straddle two physical chunks. Refuse publication
   during a pool handoff, and restore both payloads before mapping the run. */
static void cold_gpu_run(void)
{
    uint64_t a = BASE + 8 * C;
    now += 60;
    o2n_zram_track(&z, a, 2 * C);
    o2n_zram_pin_pool(&z, a, 2 * C);
    z.publishing_pools = 1;
    assert(!o2n_zram_retire_pool_pin(&z, a));
    z.publishing_pools = 0;
    for (unsigned i = 8; i < 10; ++i) {
        uint64_t addr = BASE + i * C;
        assert(o2n_zram_retire_pool_pin(&z, addr));
        pattern(i, 16);
        memcpy(heap[i], expected, C);
        assert(o2n_zram_save_hashed(&z, &g, addr, now, &ops, o2n_gb_hash(heap[i], C), NULL) ==
               O2N_RECLAIM_DONE);
        assert(o2n_zram_out(&z, addr) && o2n_gb_is_out(&g, addr));
    }
    map_fail = true;
    assert(o2n_gb_back(&g, a + 4096, C, &gb_ops));
    assert(o2n_gb_out(&g, a, 2 * C) == 2 * C);
    map_fail = false;
    assert(!o2n_gb_back(&g, a + 4096, C, &gb_ops));
    for (unsigned i = 8; i < 10; ++i) {
        pattern(i, 16);
        assert(!memcmp(heap[i], expected, C));
    }
    o2n_zram_pin(&z, a, C);
    o2n_zram_pin_pool(&z, a, C);
    assert(!o2n_zram_retire_pool_pin(&z, a));
    discard(a, 2 * C);
    empty();
}

int main(void)
{
    /* CPU-side pool compression is ordinary heap compression. A tagged
       copy always needs the independent GPU cold opt-in. */
    assert(o2n_lzram_chunk_eligible(true, true, false, true, 0));
    assert(!o2n_lzram_chunk_eligible(true, true, false, true, 1));
    assert(!o2n_lzram_chunk_eligible(false, true, false, true, 0));
    assert(!o2n_lzram_chunk_eligible(true, false, false, true, 0));
    assert(o2n_lzram_chunk_eligible(true, false, false, false, 0));
    assert(o2n_lzram_chunk_eligible(false, false, true, true, 1));
    assert(!o2n_lzram_chunk_eligible(false, false, true, false, 1));
    heap_spill_age();
    missing_storage();
    feedback();
    heap = (void *)(((uintptr_t)arena_bytes + C - 1) & ~(uintptr_t)(C - 1));
    z = (O2nZram){.base = BASE, .arena = ARENA, .pages = pages, .count = N,
                  .map = map, .unmap = unmap};
    assert(o2n_gb_init(&g, BASE, (N * C), bits));
    g.removed = removed;
    g.materialize = materialize;
    failures();
    cold_gpu_run();
    restore_checks();
    ranges();
    pool_retry();
    pool_reserve();
    reject_test();
    compact_test();
    pressure_test();
    O2nHeat heat = {0};
    for (unsigned i = 0; i < 64; i++) {
        o2n_heat_feedback(&heat, i < 40);
    }
    assert(heat.protect && o2n_heat_delay(&heat, true, 0, 1));
    assert(!o2n_heat_delay(&heat, true, 0, 2));
    assert(o2n_heat_delay(&heat, true, 2, 5));
    assert(!o2n_heat_delay(&heat, true, 2, 6));
    assert(!o2n_heat_delay(&heat, false, 2, 1));
    for (unsigned i = 0; i < 64; i++) {
        o2n_heat_feedback(&heat, i < 32);
    }
    assert(heat.protect);
    for (unsigned i = 0; i < 64; i++) {
        o2n_heat_feedback(&heat, i < 24);
    }
    assert(!heat.protect);
    o2n_heat_touch(&heat, 4, 65534, 4);
    o2n_heat_touch(&heat, 7, 65535, 2);
    assert(o2n_heat_density(&heat, 3, 65535) == 6);
    assert(o2n_heat_density(&heat, 3, 1) == 5);
    assert(!o2n_heat_density(&heat, 32, 1));
    assert(!o2n_heat_density(&heat, 3, 11));
    assert(o2n_heat_class(true, false, true, 0, 20, true) == O2N_HEAT_PINNED);
    assert(o2n_heat_class(false, false, true, 6, 20, false) == O2N_HEAT_HOT);
    assert(o2n_heat_class(false, false, false, 0, 20, true) == O2N_HEAT_WARM);
    assert(o2n_heat_class(false, false, true, 3, 3, false) == O2N_HEAT_WARM);
    assert(o2n_heat_class(false, false, true, 3, 4, false) == O2N_HEAT_COLD);
    assert(o2n_heat_class(false, false, true, 0, 15, false) == O2N_HEAT_FROZEN);
    age_test();
    hot_release_test();
    now = 65520;
    for (unsigned j = 0; j < 5; j++) {
        save(0);
        fault_in(BASE);
        uint16_t delay = 30u << j;
        assert(!o2n_zram_eligible(&z, BASE, now + delay - 1));
        now += delay;
        assert(o2n_zram_eligible(&z, BASE, now));
    }
    discard(BASE, C);
    for (unsigned round = 0; round < 40; round++) {
        for (unsigned i = 0; i < N; i++) {
            pattern(round * N + i + 1, (i % 12) * 4096);
            save(i);
        }
        assert(mapped > 1 && z.slabs == mapped * O2N_ZRAM_SLAB);
        for (unsigned j = 0; j < N; j++) {
            unsigned i = (j * 73) % N;
            uint64_t a = BASE + i * C;
            if (j % 5) {
                fault_in(a);
                pattern(round * N + i + 1, (i % 12) * 4096);
                assert(!memcmp(heap[i], expected, C));
            }
            discard(a, C);
        }
        empty();
    }
    spill_pressure();
    normal_card_read();
    prime_test();
    puts("zram: 20480 stress cycles, rollback, pins, partial unmap, cooldown and card pressure passed");
    return 0;
}
