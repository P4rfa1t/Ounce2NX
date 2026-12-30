#include "o2n/cold.h"

#include <assert.h>
#include <stdio.h>

#define O2N_NVN_HOST_TEST
#include "../src/runtime/nvn_priv.h"
#include "../src/runtime/nvn_gpu_blocks.h"
#include "o2n/giveback.h"
#include "o2n/gpu_cold_pool.h"
#include "o2n/reclaim.h"
#include "o2n/reclaim_sched.h"

#define P O2N_COLD_PAGE

typedef struct {
    bool hot, missing, stale, late;
    uint64_t used_at, used_present;
} NvnCold;
typedef struct { unsigned refreshes; } NvnReplayState;
typedef struct { NvnReplayState rs; } NvnQueueHost;
static struct {
    NvnCold *unit[3];
    unsigned n;
    bool want;
    uint64_t revision, presents;
} g_cold;
static unsigned warms;
static bool fail_warm;
static NvnCold *stale_on_warm;

static uint64_t armGetSystemTick(void)
{
    return 1000;
}

static bool cold_warm(NvnCold *u, bool idle)
{
    assert(!idle);
    warms++;
    g_cold.revision++;
    if (u == stale_on_warm) {
        u->stale = true;
        return false;
    }
    if (fail_warm) {
        return false;
    }
    u->hot = true;
    u->missing = false;
    return true;
}

static bool late_warm(NvnCold *u, bool idle)
{
    return cold_warm(u, idle);
}

static void heal_barrier(NvnQueueHost *q)
{
    q->rs.refreshes++;
}

/* Minimal pool table for the real physical target selector. The ordinary
   target stub deliberately returns a token regardless of gpu_cold so the
   physical selector must enforce its own opt-in. */
typedef struct {
    uint8_t *cpu;
    uint64_t size, cold_gpu;
    uint32_t used, flags, serial, phys_epoch, cold_hot, cold_readers, cold_pending;
} NvnPoolHost;
static struct { NvnPoolHost pools[1]; } g_nvn;
static O2nPremapPins g_nvn_pins;
static bool g_gpu_cold_on;
static unsigned target_queries;

static uint32_t nvn_pools_top(void) { return 1; }
static bool cold_unused(const NvnPoolHost *p) { return p->used; }
static bool cold_fits(const NvnPoolHost *p, uint64_t lo, uint64_t hi)
{
    return lo < hi && hi <= p->size;
}
static bool o2n_nvn_gpu_held(uint64_t addr, uint64_t size, bool *pool)
{
    *pool = o2n_gpu_span_overlaps((uintptr_t)g_nvn.pools[0].cpu, g_nvn.pools[0].size, addr, size);
    return false;
}
static uint64_t o2n_nvn_gpu_cold_target(uint64_t addr, uint64_t size)
{
    target_queries++;
    return o2n_gpu_span_contains((uintptr_t)g_nvn.pools[0].cpu, g_nvn.pools[0].size, addr, size)
               ? o2n_gpu_cold_target(g_nvn.pools[0].serial, 1) : 0;
}

#define O2N_COLD_BINDLESS_TEST
#include "../src/runtime/nvn_cold.inc"

static void cold_policy(void)
{
    g_nvn.pools[0] = (NvnPoolHost){.cpu = (uint8_t *)(uintptr_t)(4 * P), .size = 4 * P,
                                  .used = 1, .flags = O2N_NVN_LARGE_POOL_FLAGS,
                                  .serial = 7, .phys_epoch = 10};
    g_cold.n = 1;
    g_cold.want = true;
    bool sparse = true;
    assert(!cold_enabled());
    assert(!o2n_nvn_physical_target(4 * P, 0, 10, &sparse) && !sparse && !target_queries);
    g_nvn.pools[0].cold_gpu = 8 * P;
    assert(!o2n_nvn_physical_target(4 * P, 0, 10, &sparse) && !sparse && !target_queries);
    g_gpu_cold_on = true;
    assert(cold_enabled());
    assert(o2n_nvn_physical_target(4 * P, 0, 10, &sparse) == o2n_gpu_cold_target(7, 1) && sparse);
    g_cold.want = false;
    g_nvn.pools[0].cold_gpu = 0;
    assert(!cold_enabled());
    assert(o2n_nvn_physical_target(4 * P, 0, 10, &sparse) == o2n_gpu_cold_target(7, 1) && !sparse);
    assert(target_queries == 1);
    g_gpu_cold_on = false;
    g_cold.n = 0;
}

static void bindless_access(void)
{
    NvnQueueHost q = {0};
    NvnCold hot = {.hot = true}, cooled = {0}, partial = {.hot = true, .missing = true};
    g_cold.unit[0] = &hot;
    g_cold.unit[1] = &cooled;
    g_cold.unit[2] = &partial;
    g_cold.n = 3;
    g_cold.revision = 0;
    g_cold.presents = 42;
    assert(cold_opaque_ready(&q.rs));
    assert(warms == 2 && q.rs.refreshes == 1);
    assert(cooled.hot && !partial.missing);
    assert(cooled.used_present == 42 && cooled.used_at == 1000);
    assert(partial.used_present == 42 && partial.used_at == 1000);
    assert(cold_opaque_ready(&q.rs) && warms == 2);
    cooled.hot = false;
    g_cold.revision++;
    fail_warm = true;
    assert(!cold_opaque_ready(&q.rs));
    fail_warm = false;
    assert(cold_opaque_ready(&q.rs) && cooled.hot && warms == 4);

    /* An already stale unit and a first-use rejection must both leave the
       remaining live unit reachable, even on the first opaque draw. */
    hot.stale = true;
    cooled.hot = partial.hot = false;
    stale_on_warm = &cooled;
    g_cold.revision++;
    assert(cold_opaque_ready(&q.rs) && cooled.stale && partial.hot && warms == 6);
    assert(!cold_use(&cooled, &q) && !cold_use(&hot, &q));
    assert(cold_opaque_ready(&q.rs) && warms == 6 && q.rs.refreshes == 6);
    stale_on_warm = NULL;
}

static void restore_attrs(void)
{
    enum { DEVICE = 0x4, UNCACHED = 0x8, IPC = 0x2, LOCKED = 0x1 };
    const uint32_t runs[] = {0, DEVICE | UNCACHED};
    uint32_t allowed = o2n_nvn_resident_attrs(false, true, DEVICE, UNCACHED);
    /* Both reported cold fills crossed from plain read/write heap pages
       into heap pages also covered by an ordinary uncached GPU block. */
    for (unsigned i = 0; i < sizeof(runs) / sizeof(runs[0]); i++) {
        assert(!(runs[i] & ~allowed));
    }
    assert((allowed & (IPC | LOCKED)) == 0);
    assert(o2n_nvn_resident_attrs(false, false, DEVICE, UNCACHED) == DEVICE);
    assert(o2n_nvn_resident_attrs(true, true, DEVICE, UNCACHED) == UNCACHED);
    assert(o2n_nvn_resident_attrs(true, false, DEVICE, UNCACHED) == 0);
}

static void retries(void)
{
    assert(o2n_cold_retry_now(false, false, true, 0, 2999999));
    assert(!o2n_cold_retry_now(false, false, true, 0, 3000000));
    assert(!o2n_cold_retry_now(false, false, true, 1, 0));
    assert(!o2n_cold_retry_now(true, false, true, 0, 0));
    assert(!o2n_cold_retry_now(false, true, true, 0, 0));
    assert(!o2n_cold_retry_now(false, false, false, 0, 0));
    O2nColdRetry pool = {0}, other = {0};
    const uint64_t gap = O2N_COLD_RETRY_NS;
    const uint32_t bad_input = 0x1759;
    uint64_t now = 1;
    assert(o2n_cold_retry_due(&pool, now, true));
    o2n_cold_retry_result(&pool, now, gap, bad_input, false, true);
    assert(!o2n_cold_retry_due(&pool, now, true));
    assert(o2n_cold_retry_due(&other, now, true));
    assert(o2n_cold_retry_due(&pool, now, false));
    /* Repeated binds of one pool, including late textures, share the
       deadline. A persistent error reaches a bounded 32 s interval. */
    for (unsigned i = 0; i < 12; i++) {
        o2n_cold_retry_result(&pool, now, gap, bad_input, false, false);
        uint64_t wait = gap << (i < 7 ? i : 7);
        assert(!o2n_cold_retry_due(&pool, now + wait - 1, false));
        now += wait;
        assert(o2n_cold_retry_due(&pool, now, false));
        assert(!o2n_cold_retry_due(&pool, now, true));
    }
    for (unsigned i = 0; i < 3; i++) {
        o2n_cold_retry_result(&pool, now, gap, 0x10801, true, false);
        assert(!o2n_cold_retry_due(&pool, now + gap - 1, false));
        now += gap;
        assert(o2n_cold_retry_due(&pool, now, false));
    }
    o2n_cold_retry_result(&pool, now, gap, 0, false, false);
    assert(o2n_cold_retry_due(&pool, now, true));
    o2n_cold_retry_result(&pool, now, gap, bad_input, false, false);
    assert(o2n_cold_retry_due(&pool, now + gap, false));

    /* A frame can bind the same unavailable pool many times. Only
       actual attempts count, even with a continuous stream of uses. */
    unsigned failures = 0;
    pool = (O2nColdRetry){0};
    for (unsigned frame = 0; frame < 30 * 60; frame++) {
        now = frame * 1000000000ull / 30;
        for (unsigned bind = 0; bind < 8; bind++) {
            if (o2n_cold_retry_due(&pool, now, false)) {
                failures++;
                o2n_cold_retry_result(&pool, now, gap, bad_input, false, false);
            }
        }
    }
    assert(failures == 8);
}

static void admission(void)
{
    assert(o2n_cold_pool_flags(0x21) && o2n_cold_pool_flags(0xa1));
    assert(!o2n_cold_pool_flags(0x24) && !o2n_cold_pool_flags(0x14));
    assert(!o2n_cold_pool_flags(0xa1 | NVN_POOL_PHYSICAL));
    assert(!o2n_cold_pool_flags(0xa1 | NVN_POOL_VIRTUAL));
    assert(!o2n_cold_pool_flags(0xa1 | NVN_POOL_SHADER_CODE));
    for (unsigned pool = 0x21; pool <= 0xa1; pool += 0x80) {
        assert(o2n_cold_sampled(pool, 0, true, 0)); /* RGBA8 */
        assert(o2n_cold_sampled(pool, 0, true, O2N_FMT_BGRA));
        assert(!o2n_cold_sampled(pool, 0, false, 0));
        assert(!o2n_cold_sampled(pool, NVN_TEX_COMPRESSIBLE, true, 0));
        assert(!o2n_cold_sampled(pool, NVN_TEX_LINEAR_RENDER_TARGET, true, 0));
        assert(!o2n_cold_sampled(pool, NVN_TEX_DISPLAY, true, 0));
        assert(!o2n_cold_sampled(pool, NVN_TEX_VIDEO_DECODE, true, 0));
        assert(!o2n_cold_sampled(pool, NVN_TEX_LINEAR, true, 0));
        assert(!o2n_cold_sampled(pool, NVN_TEX_SPARSE, true, 0));
        assert(!o2n_cold_sampled(pool, 0, true, O2N_FMT_DEPTH));
    }
    assert(o2n_cold_sampled(0xa1, NVN_TEX_MINIMAL_LAYOUT, true, 0));
    assert(o2n_cold_sampled(0x21, NVN_TEX_IMAGE, true, 0));
    assert(!o2n_cold_sampled(0xa1, NVN_TEX_IMAGE, true, 0));
    assert(!o2n_cold_sampled(0x24, 0, true, 0));
}

static void backing(void)
{
    O2nColdPoolUse use = {0};
    assert(o2n_cold_backing(0xa1, P, use) == O2N_COLD_UNUSED);
    use.mixed = true;
    assert(o2n_cold_backing(0xa1, P, use) == O2N_COLD_USED);

    /* GetBufferAddress published a whole plain block. Keep the pitch
       mapping even if the game marked the pool mixed. Never copy a tail. */
    use.state = 1;
    use.block = use.plain = true;
    assert(o2n_cold_backing(0xa1, 60 * P, use) == O2N_COLD_BORROW);
    assert(o2n_cold_backing(0xa1, P + 4096, use) == O2N_COLD_USED);
    assert(o2n_cold_backing(0x21, P, use) == O2N_COLD_USED);
    assert(o2n_cold_backing(0xa1 | NVN_POOL_PHYSICAL, P, use) == O2N_COLD_USED);
    use.busy = true;
    assert(o2n_cold_backing(0xa1, P, use) == O2N_COLD_USED);
    use.busy = use.plain = false;
    assert(o2n_cold_backing(0xa1, P, use) == O2N_COLD_USED);
    use.plain = true;
    use.block = false;
    assert(o2n_cold_backing(0xa1, P, use) == O2N_COLD_USED);

    /* A transient failed query returned zero. Other failures and live
       consumers still force the ordinary path. */
    use = (O2nColdPoolUse){.state = 2};
    assert(o2n_cold_backing(0xa1, P, use) == O2N_COLD_USED);
    use.retry = true;
    assert(o2n_cold_backing(0xa1, P, use) == O2N_COLD_RETRY);
    assert(o2n_cold_backing(0xa1, P + 4096, use) == O2N_COLD_USED);
    use.mixed = true;
    assert(o2n_cold_backing(0xa1, P, use) == O2N_COLD_USED);
    use.mixed = false;
    use.busy = true;
    assert(o2n_cold_backing(0xa1, P, use) == O2N_COLD_USED);
    use.busy = false;
    use.block = true;
    assert(o2n_cold_backing(0xa1, P, use) == O2N_COLD_USED);
}

static void assets(void)
{
    NvnTex t = {.target = NVN_TARGET_2D, .levels = 1, .samples = 1};
    t.flags = NVN_TEX_COMPRESSIBLE;
    assert(o2n_cold_generic_colour(0xa1, &t, 0, 64 * P, O2N_COLD_UNUSED, true, 0));
    assert(!o2n_cold_generic_colour(0xa1, &t, 0, 64 * P, O2N_COLD_USED, true, 0));
    assert(!o2n_cold_generic_colour(0xa1, &t, 0, 64 * P, O2N_COLD_UNUSED, false, 0));
    assert(!o2n_cold_generic_colour(0xa1, &t, 0, 64 * P, O2N_COLD_UNUSED, true, O2N_FMT_DEPTH));
    assert(!o2n_cold_generic_colour(0xa1, &t, 0, P + 4096, O2N_COLD_UNUSED, true, 0));
    t.flags |= NVN_TEX_IMAGE;
    assert(!o2n_cold_generic_colour(0xa1, &t, 0, 64 * P, O2N_COLD_UNUSED, true, 0));
    t.flags = NVN_TEX_COMPRESSIBLE | NVN_TEX_DISPLAY;
    assert(!o2n_cold_generic_colour(0xa1, &t, 0, 64 * P, O2N_COLD_UNUSED, true, 0));
    t.flags = 0;
    assert(!o2n_cold_asset(0xa1, &t, 0, false, O2N_COLD_UNUSED));
    assert(!o2n_cold_asset(0xa1, &t, 0, false, O2N_COLD_RETRY));
    assert(o2n_cold_asset(0xa1, &t, 0, false, O2N_COLD_BORROW));
    assert(o2n_cold_asset(0xa1, &t, 0, true, O2N_COLD_UNUSED));
    t.levels = 3;
    assert(o2n_cold_asset(0xa1, &t, 0, false, O2N_COLD_RETRY));
    assert(!o2n_cold_asset(0x21, &t, 0, false, O2N_COLD_UNUSED));
    t.levels = 1;
    t.has_layout = 1;
    assert(o2n_cold_asset(0xa1, &t, 512, false, O2N_COLD_UNUSED));
    assert(!o2n_cold_asset(0xa1, &t, 128, false, O2N_COLD_BORROW));
    t.samples = 4;
    assert(!o2n_cold_asset(0xa1, &t, 0, false, O2N_COLD_BORROW));
    t.samples = 1;
    t.target = NVN_TARGET_BUFFER;
    assert(!o2n_cold_asset(0xa1, &t, 0, false, O2N_COLD_BORROW));
}

static void edges(void)
{
    O2nCold c = {0};
    uint64_t lo = 1;
    o2n_cold_join(&c);
    assert(!o2n_cold_hit(&c, 0, UINT64_MAX));
    assert(o2n_cold_add(&c, 0, 0, P));
    assert(o2n_cold_add(&c, 0, P, 0));
    assert(o2n_cold_add(&c, P, UINT64_MAX, P));
    assert(o2n_cold_add(&c, 0, UINT64_MAX, P - 1));
    assert(!c.n && !o2n_cold_bytes(&c, false));
    assert(o2n_cold_tail(0, 1, P - 1, &lo) && !lo);
    assert(!o2n_cold_tail(P - 1, 1, P, &lo));
    assert(!o2n_cold_tail(P - 1, 1, P + 1, &lo));
    assert(o2n_cold_tail(P - 1, 2, P + 1, &lo) && lo == P);
    assert(!o2n_cold_tail(P + 1, 1, P + 1, &lo));
    assert(!o2n_cold_tail(P, 0, P + 1, &lo));
    assert(o2n_cold_tail(P, UINT64_MAX, P + 1, &lo));
    assert(o2n_cold_add(&c, P, UINT64_MAX, P + 1) && !c.n);
    assert(o2n_cold_add(&c, P - 1, 2, P + 1));
    assert(c.n == 1 && !c.run[0].lo && c.run[0].hi == P);
    assert(!o2n_cold_hit(&c, P, P + 1));
    assert(!o2n_cold_hit(&c, 1, 1) && !o2n_cold_hit(&c, 8, 3));
    assert(o2n_cold_hit(&c, P - 1, P));
    assert(o2n_cold_add(&c, UINT64_MAX - P, UINT64_MAX, UINT64_MAX));
    assert(c.n == 2 && c.run[1].hi == UINT64_MAX - (P - 1));
    assert(o2n_cold_bytes(&c, false) == 2 * P);
    o2n_cold_free(&c);
    assert(!c.n && !c.cap && !c.run);
    o2n_cold_free(&c);
}

static void mapped(void)
{
    O2nCold c = {0};
    int a, b;
    assert(o2n_cold_add(&c, 2 * P - 1, 2, 8 * P));
    assert(c.n == 1 && c.run[0].lo == P && c.run[0].hi == 3 * P);
    c.run[0].map = &a;
    assert(o2n_cold_add(&c, 5 * P, P, 8 * P));
    c.run[1].map = &b;
    assert(!o2n_cold_hit(&c, 3 * P, 5 * P));
    assert(o2n_cold_add(&c, 0, UINT64_MAX, 8 * P));
    assert(o2n_cold_add(&c, P + 1, 6 * P, 8 * P));
    o2n_cold_join(&c);
    assert(c.n == 5 && c.run[1].map == &a && c.run[3].map == &b);
    assert(o2n_cold_bytes(&c, true) == 3 * P && o2n_cold_bytes(&c, false) == 8 * P);
    c.run[1].map = NULL;
    o2n_cold_join(&c);
    assert(c.n == 3 && c.run[0].hi == 5 * P && c.run[1].map == &b);
    c.run[1].map = NULL;
    o2n_cold_join(&c);
    assert(c.n == 1 && c.run[0].hi == 8 * P && !o2n_cold_bytes(&c, true));
    o2n_cold_free(&c);
}

/* Compare insertions in arbitrary order with a bitmap of individual pages. */
static void coverage(void)
{
    O2nCold c = {0};
    uint64_t bits = 0;
    for (unsigned i = 0; i < 64; ++i) {
        unsigned page = (i * 29) % 64;
        assert(o2n_cold_add(&c, page * P + i, 1, 64 * P + 17));
        bits |= UINT64_C(1) << page;
        o2n_cold_join(&c);
        for (unsigned j = 0; j < 64; ++j) {
            assert(o2n_cold_hit(&c, j * P, (j + 1) * P) == ((bits >> j) & 1));
        }
        assert(o2n_cold_bytes(&c, false) == (i + 1) * P);
        for (unsigned j = 1; j < c.n; ++j) {
            assert(c.run[j - 1].hi < c.run[j].lo);
        }
    }
    assert(c.n == 1 && c.cap > 4);
    o2n_cold_free(&c);
}

static void mapping_regions(void)
{
    O2nCold c = {0};
    assert(!o2n_cold_can_warm(&c, false, false));
    assert(o2n_cold_can_warm(&c, true, false));
    assert(!o2n_cold_can_warm(&c, true, true));
    assert(o2n_cold_add(&c, 8 * P, 4 * P, 0xc5000));
    assert(o2n_cold_split(&c, 0, 0xaf000));
    assert(c.n == 2 && c.run[0].hi == 10 * P && c.run[1].lo == 10 * P);
    assert(!o2n_cold_split(&c, 1, 0xaf000));
    assert(o2n_cold_boundary(0xaf000, 0, 0xc, 4));
    assert(!o2n_cold_boundary(0xa0000, 0, 0xc, 4));
    assert(o2n_cold_boundary(0xaf000, 0xc, 0xc, 4));
    assert(!o2n_cold_boundary(0xaf000, 0, 8, 4));
    assert(!o2n_cold_mapped(&c, 8 * P, P));
    c.run[0].map = (void *)1;
    assert(o2n_cold_mapped(&c, 8 * P, 2 * P));
    assert(!o2n_cold_mapped(&c, 9 * P, 2 * P));
    assert(!o2n_cold_mapped(&c, UINT64_MAX, 2));
    c.run[0].map = NULL;
    assert(o2n_cold_split(&c, 1, 11 * P));
    assert(c.n == 3 && c.run[2].lo == 11 * P && c.run[2].hi == 12 * P);
    assert(!o2n_cold_can_warm(&c, false, true));
    assert(o2n_cold_bytes(&c, false) == 4 * P);
    o2n_cold_free(&c);
}

int main(void)
{
    cold_policy();
    bindless_access();
    mapping_regions();
    restore_attrs();
    assert(o2n_cold_sparse(true, 4 * P, O2N_COLD_UNUSED, true, 7));
    assert(!o2n_cold_sparse(true, 4 * P, O2N_COLD_BORROW, true, 7));
    assert(!o2n_cold_sparse(true, 4 * P, O2N_COLD_UNUSED, false, 7));
    assert(!o2n_cold_sparse(false, 4 * P, O2N_COLD_UNUSED, true, 7));
    assert(o2n_cold_interior(P + 4096, 3 * P) == 2 * P);
    assert(!o2n_cold_interior(P + 4096, P));
    assert(!o2n_cold_interior(UINT64_MAX - P, 2 * P));
    assert(o2n_cold_owned_page(P + 4096, 3 * P, 2 * P, 20, 19));
    assert(!o2n_cold_owned_page(P + 4096, 3 * P, P, 20, 19));
    assert(!o2n_cold_owned_page(P + 4096, 3 * P, 4 * P, 20, 19));
    assert(!o2n_cold_owned_page(P + 4096, 3 * P, 2 * P, 20, 21));
    assert(!o2n_cold_owned_page(P + 4096, 3 * P, 2 * P, 20, 0));
    retries();
    admission();
    backing();
    assets();
    edges();
    mapped();
    coverage();
    puts("cold: restore attributes, retry, page coverage, mapping identity, join and tail passed");
    return 0;
}
