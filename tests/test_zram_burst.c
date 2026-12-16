/* Link with src/common/{zram_pool,giveback,codec,util}.c and -llz4. */
#include "o2n/reclaim_burst.h"
#include "o2n/zram.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

#define MIB (1ull << 20)
#define C O2N_GB_CHUNK
#define N 512
#define SLAB O2N_ZRAM_SLAB
static unsigned char raw[(N + 1) * C], arena[64 * SLAB], pattern[C];
static O2nZram z;
static O2nZramPage pages[N];
static O2nGiveback gb;
static uint64_t bits[N / 64], available, ceiling;
static bool fail_drop, fail_fault, race, deny_growth;

static uint32_t map(uint64_t a, uint64_t n)
{
    if (n == SLAB) {
        assert(a - z.arena <= sizeof(arena) - SLAB);
        if (deny_growth) {
            assert(!o2n_zram_slab_fits(&z, available));
            return O2N_COMMIT_RC_LIMIT;
        }
        assert(o2n_zram_slab_fits(&z, available));
        available -= n;
        if (race) {
            *(unsigned char *)(uintptr_t)z.base ^= 1;
        }
    } else if (fail_fault && z.spares == 2) {
        return O2N_COMMIT_RC_LIMIT;
    }
    return 0;
}

static uint32_t unmap(uint64_t a, uint64_t n)
{
    if (n == SLAB && fail_drop) {
        return 1;
    }
    memset((void *)(uintptr_t)a, 0, n);
    available += n;
    if (available > ceiling) {
        available = ceiling;
    }
    return 0;
}

static bool plain(uint64_t a, uint64_t n)
{
    return a - gb.base < N * C && n == C;
}

static uint32_t protect(uint64_t a, uint64_t n, bool writable)
{
    (void)writable;
    return !plain(a, n);
}

static int zero(const void *p, size_t n)
{
    return !p || !n;
}

static const O2nReclaimOps ops = {plain, protect, unmap, zero};

static void init(unsigned noise)
{
    memset(pages, 0, sizeof(pages));
    memset(bits, 0, sizeof(bits));
    z = (O2nZram){.base = ((uintptr_t)raw + C - 1) & ~(C - 1),
                  .arena = (uintptr_t)arena, .count = N, .pages = pages,
                  .map = map, .unmap = unmap};
    assert(o2n_gb_init(&gb, z.base, N * C, bits));
    o2n_zram_track(&z, z.base, N * C);
    ceiling = available = O2N_GB_FAULT_RESERVE + SLAB;
    memset(pattern, 42, sizeof(pattern));
    unsigned seed = 7;
    for (unsigned i = 0; i < noise; i++) {
        seed = seed * 1664525u + 1013904223u;
        pattern[i] = seed >> 24;
    }
}

static void save(unsigned i)
{
    uint64_t a = z.base + i * C;
    memcpy((void *)(uintptr_t)a, pattern, C);
    assert(o2n_zram_save(&z, &gb, a, 0, &ops) == O2N_RECLAIM_DONE);
    assert(z.spares <= (z.card ? 8u : 2u));
}

static void restore(unsigned i)
{
    uint64_t a = z.base + i * C;
    assert(!o2n_zram_restore(&z, a, 0, true));
    assert(!memcmp((void *)(uintptr_t)a, pattern, C));
    assert(o2n_gb_forget(&gb, a, C) == C);
}

static unsigned checks;
static bool expired(uint64_t limit)
{
    return limit && ++checks >= limit;
}

static void packing(void)
{
    init(0);
    race = true;
    memcpy((void *)(uintptr_t)z.base, pattern, C);
    assert(o2n_zram_save(&z, &gb, z.base, 0, &ops) != O2N_RECLAIM_DONE);
    assert(z.races && !z.chunks && !z.slabs && !gb.out);
    race = false;
    init(0);
    for (unsigned i = 0; i < 456; i++) {
        save(i);
    }
    O2nZramStats s = o2n_zram_stats(&z);
    assert(s.used_slots == 456 && s.allocated == 456 * 1024);
    assert(s.align_waste == s.allocated - z.payload && s.align_waste < 456 * 1024);
    assert(s.holes == 2 * SLAB + 56 * 1024 && pages[255].offset == 255);
    for (unsigned i = 0; i < 160; i++) {
        restore(i);
    }
    save(456);
    assert(pages[456].slab == 1 && pages[456].offset == 200);
    assert(!o2n_zram_should_compact(&z, 120 * MIB));
    for (unsigned i = 256; i < 360; i++) {
        restore(i);
    }
    assert(!o2n_zram_should_compact(&z, 160 * MIB));
    assert(o2n_zram_should_compact(&z, 120 * MIB));
    assert(!o2n_zram_compact(&z, 1, expired, 30));
    fail_drop = true;
    assert(!o2n_zram_compact(&z, 1, expired, 0));
    assert(z.slab_errors == 1 && z.failures == 1 && !z.moved_chunks);
    fail_drop = false;
    assert(o2n_zram_compact(&z, 1, expired, 0) == SLAB);
    assert(z.compacted_slabs == 1 && z.compacted_bytes == SLAB && z.moved_chunks == 96);
    for (unsigned i = 160; i <= 456; i++) {
        if (pages[i].bytes) {
            restore(i);
        }
    }
    assert(!z.chunks && !z.slabs && !gb.out);
}

static void fragmented(void)
{
    /* 14-unit payloads span bitmap words. Leave ten half-full slabs with
       enough space between them to evacuate one without mapping a spare. */
    init(14000);
    for (unsigned i = 0; i < 180; i++) {
        save(i);
    }
    for (unsigned i = 0; i < 180; i++) {
        if (i % 18 >= 10) {
            restore(i);
        }
    }
    assert(!o2n_zram_stats(&z).sparse50 && o2n_zram_should_compact(&z, 159 * MIB));
    assert(o2n_zram_compact(&z, 1, expired, 0) == SLAB);
    for (unsigned i = 0; i < 180; i++) {
        if (pages[i].bytes) {
            restore(i);
        }
    }
    assert(!z.slabs && !gb.out);
}

static void progressive(void)
{
    assert(o2n_zram_attempts(80 * MIB) == 2);
    assert(o2n_zram_attempts(48 * MIB) == 2);
    assert(o2n_zram_attempts(48 * MIB - 1) == 6);
    assert(o2n_zram_attempts(24 * MIB) == 6);
    assert(o2n_zram_attempts(24 * MIB - 1) == 8);
    for (unsigned limit = 6; limit <= 8; limit += 2) {
        init(14000);
        for (unsigned i = 0; i < 18 * 11; i++) {
            save(i);
        }
        /* The first slab holds three chunks, all others just one.
           Critical pressure should leave that first slab as the sink. */
        for (unsigned i = 0; i < 18 * 11; i++) {
            if (i % 18 >= (i < 18 ? 3u : 1u)) {
                restore(i);
            }
        }
        assert(z.spares == 2 && o2n_zram_should_compact(&z, 23 * MIB));
        assert(o2n_zram_compact(&z, limit == 8 ? 99 : limit, expired, 0) == limit * SLAB);
        assert(z.spares == 2 && z.compacted_slabs == limit);
        if (limit == 8) {
            assert(z.moved_chunks == 8 && z.used[0] == 11 * 14);
        }
        for (unsigned i = 0; i < 18 * 11; i++) {
            if (pages[i].bytes) {
                restore(i);
            }
        }
        assert(!z.slabs && !gb.out);
    }
}

static void wide_alias(void)
{
    static O2nZramPage wide[O2N_ZRAM_MAX];
    init(14000);
    uint64_t base = z.base;
    unsigned high = O2N_ZRAM_MAX - N;
    z.pages = wide;
    z.count = O2N_ZRAM_MAX;
    o2n_zram_track(&z, base, N * C);
    for (unsigned i = 0; i < 24; i++) {
        save(i);
    }
    assert(z.spares == 2);
    for (unsigned i = 19; i < 24; i++) {
        restore(i);
    }
    /* Simulate an alias with two widely separated owners of slab 1.
       The backing buffers stay small. The deadline permits only a few
       group probes, far less than a million-page linear walk. */
    /* Track in the high metadata window before rebasing. This also
       works for non-PIE host buffers located below 64 GiB. */
    z.pages = wide + high;
    z.count = N;
    o2n_zram_track(&z, base, N * C);
    z.pages = wide;
    z.count = O2N_ZRAM_MAX;
    z.base = base - high * C;
    memcpy((void *)(uintptr_t)(base + 19 * C), pattern, C);
    assert(o2n_zram_save(&z, &gb, base + 19 * C, 0, &ops) == O2N_RECLAIM_DONE);
    z.base = base;
    assert(wide[high + 19].slab == 1);
    restore(0);
    restore(1);
    checks = 0;
    assert(!o2n_zram_compact(&z, 1, expired, 4));
    assert(z.scanning && z.found == 1 && !z.moved_chunks);
    assert(o2n_zram_compact(&z, 1, expired, 100) == SLAB);
    assert(z.moved_chunks == 2);
    for (unsigned i = 2; i < 19; i++) {
        restore(i);
    }
    z.base = base - high * C;
    assert(!o2n_zram_restore(&z, base + 19 * C, 0, true));
    assert(!memcmp((void *)(uintptr_t)(base + 19 * C), pattern, C));
    assert(o2n_gb_forget(&gb, base + 19 * C, C) == C);
    assert(!z.slabs && !gb.out);
}

static void pressure(void)
{
    init(14000);
    assert(O2N_GB_FAULT_RESERVE == 16 * MIB && SLAB == 256 * 1024);
    z.freed_chunks = 4;
    assert(!o2n_zram_slab_fits(&z, 6 * MIB));
    z.freed_chunks++;
    assert(!o2n_zram_slab_fits(&z, SLAB + C - 1));
    assert(o2n_zram_slab_fits(&z, SLAB + C));
    z.freed_chunks = 0;
    for (unsigned i = 0; i < N; i++) {
        if (i == 18) {
            assert(z.spares == 2 && z.used[0] == 252);
            available = 0;
            ceiling = 6 * MIB;
        }
        save(i);
        if (i >= 18) {
            assert(z.spares && available <= 6 * MIB);
        }
    }
    assert(!z.failures && z.spares == 2);
    fail_fault = true;
    restore(0);
    fail_fault = false;
    assert(z.spares == 1);
    for (unsigned i = 1; i < N; i++) {
        restore(i);
    }
    assert(!z.slabs && !gb.out);
}

static void burst(void)
{
    O2nReclaimBurst b = {0};
    assert(o2n_reclaim_burst_goal(&b, MIB, 0, 5, 0, 0, false) == 5 * MIB);
    o2n_reclaim_burst_finish(&b, MIB, 2, MIB);
    assert(o2n_reclaim_burst_goal(&b, 2 * MIB, 0, 5, 3, 0, false) == 7 * MIB);
    assert(o2n_reclaim_burst_goal(&b, C, 10 * MIB, 5, 4, 0, false) == 14 * MIB);
    assert(o2n_reclaim_burst_goal(&b, UINT64_MAX, 0, 5, 5, 0, false) == 24 * MIB);
    o2n_reclaim_burst_finish(&b, 0, 10, 0);
    for (unsigned i = 0; i < 56; i++) {
        assert(!o2n_reclaim_burst_goal(&b, C, 0, 5, 11 + i, 0, false));
    }
    assert(o2n_reclaim_burst_goal(&b, C, 0, 5, 70, 0, true));
    o2n_reclaim_burst_finish(&b, 0, 75, 0);
    assert(!o2n_reclaim_burst_goal(&b, C, 0, 5, 209, 0, true));
    assert(o2n_reclaim_burst_goal(&b, C, 0, 5, 210, 0, false));
    o2n_reclaim_burst_finish(&b, 0, 211, 0);
    assert(o2n_reclaim_burst_goal(&b, C, 0, 5, 212, C, false));
    o2n_reclaim_burst_finish(&b, 0, 213, 0);
    assert(o2n_reclaim_burst_goal(&b, C, 0, 6, 214, 0, false) == C + 4 * MIB);
}

int main(void)
{
    /* Deny the refill after five publishes. A later demand allocation
       can use the same returns without eating the last free chunk. */
    init(0);
    for (unsigned i = 0; i < 4; i++) {
        save(i);
    }
    ceiling = available = SLAB;
    deny_growth = true;
    save(4);
    deny_growth = false;
    assert(!z.spares && z.freed_chunks == 5);
    assert(o2n_zram_slab_fits(&z, SLAB + C));
    for (unsigned i = 0; i < 5; i++) {
        restore(i);
    }
    assert(!z.slabs && !gb.out);
    static O2nZramCard card;
    static O2nCardLink links[N];
    assert(!o2n_zram_card_bytes(0) && !o2n_zram_card_bytes(O2N_ZRAM_MAX + 1));
    uint64_t bytes = o2n_zram_card_bytes(O2N_ZRAM_MAX);
    assert(!(bytes & 4095) && bytes >= sizeof(card) + O2N_ZRAM_MAX * sizeof(*links));
    init(0);
    o2n_zram_card_init(&z, &card, links, 512);
    for (unsigned i = 0; i < 48; i++) {
        save(i);
    }
    assert(z.spares == 8);
    for (unsigned i = 0; i < 48; i++) {
        restore(i);
    }
    assert(!z.slabs && !gb.out);
    packing();
    fragmented();
    progressive();
    wide_alias();
    pressure();
    burst();
    puts("test_zram_burst passed");
    return 0;
}
