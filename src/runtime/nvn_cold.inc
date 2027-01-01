/*
 * Sparse GPU-only texture pools, included by nvn_dk.c. Only the graphics
 * service touches mappings and lists. A stable sparse VA also identifies
 * copied descriptors, even when their registration ID or view has changed.
 * Reclaim reads only published pool fields and never walks this list.
 */
#include "o2n/cold.h"
#ifndef O2N_COLD_BINDLESS_TEST
#include "o2n/reclaim_sched.h"

_Static_assert(O2N_GB_CHUNK == O2N_COLD_PAGE, "physical restore granularity");
#define COLD_POOL_MAX 0xFFFF0000ull
#define COLD_LOOK 30u                       /* presents from one look for unused units to the next */
#define COLD_TIGHT (128ull << 20)           /* less than this: they go sooner */
#define COLD_IDLE_NS (5000ull * 1000000ull) /* unused this long, and this many presents */
#define COLD_IDLE_PRESENTS 150u
#define COLD_TIGHT_NS (1000ull * 1000000ull)
#define COLD_TIGHT_PRESENTS 30u
/* A round waits for the GPU: it is worth this much memory; with less free than
   O2N_COLD_LOW, already COLD_BATCH_LOW. */
#define COLD_BATCH (32ull << 20)
#define COLD_BATCH_LOW (8ull << 20)
#define COLD_LATE_NS (10000ull * 1000000ull)  /* or takes what has been due for this long */
#define COLD_ROUND_NS (8ull * 1000000ull)     /* unmapping in one round */
#define COLD_QUEUES_NS 100000000ll
#define COLD_JOBS_NS 500000ull                /* the driver's own cleaning up after them */
#define COLD_FAILED_NS (2000ull * 1000000ull) /* others then do not wait for memory either */
#define COLD_TRIES 20u                        /* waits of 5 ms */

typedef struct NvnCold {
    O2nCold r;
    uint32_t slot;
    uint64_t gpu, span;
    bool hot, missing, keep, tail, late, borrowed, stale, busy;
    uint32_t tail_slot;
    uint8_t *tail_buf;
    void *tail_map;
    uint64_t used_at, used_present;
    O2nColdRetry retry;
} NvnCold;

static struct {
    bool want;
    NvnCold *unit[NVN_MAX_POOLS]; /* sorted by GPU base */
    uint32_t n, hot, warmed, cooled, rounds, failed, gave_up, in_vain, stale;
    uint32_t pin_busy, owner_busy, recovered;
    uint64_t tails[16]; /* reserved addresses, not physical memory */
    uint64_t presents, next, failed_at, bytes, hot_bytes, warm_ns, warm_max, idle_max, unmap_max;
    uint64_t packed, late_failed, revision;
    uint64_t rej_flags, rej_gb, rej_used, rej_layout;
    /* First result per texture in compression-capable GPU-only pools. */
    uint64_t a1_cold, a1_late, a1_borrow, a1_retry;
    uint64_t a1_unsupported, a1_gb, a1_used, a1_layout, a1_policy, a1_setup;
    int64_t net;
} g_cold;

#define COLD_ADD(f, v) __atomic_add_fetch(&g_cold.f, (v), __ATOMIC_RELAXED)
#define COLD_MAX(f, v)                                                                             \
    do {                                                                                           \
        if ((v) > g_cold.f) {                                                                      \
            __atomic_store_n(&g_cold.f, (v), __ATOMIC_RELAXED);                                    \
        }                                                                                          \
    } while (0)

static void heal_barrier(NvnQueueHost *q);

void o2n_nvn_set_cold_pools(bool on)
{
    g_cold.want = on;
}

#endif

static bool cold_enabled(void)
{
    return g_cold.want && g_gpu_cold_on;
}

#ifndef O2N_COLD_BINDLESS_TEST
static bool cold_supported(void)
{
    return gb_own_on() && g_o2n_gb.materialize && g_nvn_vp_mode == 1 &&
           g_nvn_gb_test == 1 && g_nvn_ximg_test == 1;
}

static bool cold_busy(const NvnPoolHost *p)
{
    return p->ranges || p->premap || p->alias || p->vp || p->range_failed ||
           p->ximg || p->cut_hi || p->dropped || p->range_buf_all || p->range_buf ||
           __atomic_load_n(&p->cmdmem, __ATOMIC_ACQUIRE) ||
           __atomic_load_n(&p->descriptors, __ATOMIC_ACQUIRE);
}

static bool cold_unused(const NvnPoolHost *p)
{
    return !p->state && !p->mb && !cold_busy(p) && !__atomic_load_n(&p->mixed, __ATOMIC_ACQUIRE);
}

static bool cold_fits(const NvnPoolHost *p, uint64_t lo, uint64_t hi)
{
    uint64_t a = (uintptr_t)p->cpu;
    if (!a || ((a | p->size) & 4095) || p->size > COLD_POOL_MAX || p->size > UINT64_MAX - a ||
        lo >= hi || hi > p->size || a + lo < g_o2n_gb.base) {
        return false;
    }
    return a + hi - g_o2n_gb.base <= g_o2n_gb.size &&
           !o2n_commit_inside(&g_o2n_commit, a + lo) &&
           !o2n_commit_inside(&g_o2n_commit, a + hi - 1);
}

/* GetBufferAddress on a GPU-only compressible pool returns its allocation
   identity. Defer the pitch block until a consumer actually needs it. */
bool o2n_nvn_cold_token(const NvnPoolHost *p)
{
    return p->flags == (O2N_NVN_LARGE_POOL_FLAGS | NVN_POOL_COMPRESSIBLE) &&
           cold_enabled() && cold_supported() && p->size >= O2N_COLD_POOL_MIN && p->phys_epoch &&
           cold_unused(p) && cold_fits(p, 0, p->size);
}

/* A hint only. Keep the full pool walk out of the per-chunk prescan. */
void o2n_nvn_cold_spans(void (*mark)(uint64_t, uint64_t))
{
    if (!cold_enabled() || !__atomic_load_n(&g_cold.n, __ATOMIC_RELAXED)) {
        return;
    }
    for (uint32_t i = 0, n = nvn_pools_top(); i < n; i++) {
        const NvnPoolHost *p = &g_nvn.pools[i];
        if (__atomic_load_n(&p->cold_gpu, __ATOMIC_ACQUIRE) &&
            !__atomic_load_n(&p->cold_hot, __ATOMIC_ACQUIRE) &&
            !__atomic_load_n(&p->mixed, __ATOMIC_ACQUIRE) &&
            !__atomic_load_n(&p->cold_readers, __ATOMIC_ACQUIRE) &&
            !__atomic_load_n(&p->cold_pending, __ATOMIC_ACQUIRE)) {
            mark((uintptr_t)p->cpu, p->size);
        }
    }
}

#endif

/* Under the physical owner with the game paused. Never dereference
   a service-owned list here. A second pool,
   partial coverage, outstanding conversion or external pin vetoes packing.
   A warmer publishes cold_hot and crosses that same owner before mapping. */
uint64_t o2n_nvn_physical_target(uint64_t addr, uint64_t left, uint32_t serial, bool *sparse)
{
    *sparse = false;
    if (cold_enabled() && left < O2N_COLD_FREE &&
        __atomic_load_n(&g_cold.n, __ATOMIC_RELAXED)) {
        uint64_t token = 0;
        for (uint32_t i = 0, n = nvn_pools_top(); i < n; i++) {
            const NvnPoolHost *p = &g_nvn.pools[i];
            uint64_t base = (uintptr_t)p->cpu;
            if (!__atomic_load_n(&p->used, __ATOMIC_ACQUIRE) || !base ||
                !o2n_gpu_span_overlaps(base, p->size, addr, O2N_GB_CHUNK)) {
                continue;
            }
            if (!__atomic_load_n(&p->cold_gpu, __ATOMIC_ACQUIRE)) {
                if (token) {
                    return 0;
                }
                break; /* ordinary pool: retain the original policy below */
            }
            if (token || !o2n_cold_owned_page(base, p->size, addr, p->phys_epoch, serial) ||
                __atomic_load_n(&p->cold_hot, __ATOMIC_SEQ_CST) ||
                __atomic_load_n(&p->cold_readers, __ATOMIC_SEQ_CST) ||
                __atomic_load_n(&p->cold_pending, __ATOMIC_ACQUIRE) ||
                !cold_unused(p) || !o2n_cold_pool_flags(p->flags) ||
                !cold_fits(p, addr - base, addr - base + O2N_GB_CHUNK)) {
                return 0;
            }
            token = o2n_gpu_cold_target(p->serial, i + 1);
        }
        if (token) {
            bool pooled;
            if (o2n_nvn_pinned(&g_nvn_pins, addr, O2N_GB_CHUNK) ||
                o2n_nvn_gpu_held(addr, O2N_GB_CHUNK, &pooled) || !pooled) {
                return 0;
            }
            *sparse = true;
            return token;
        }
    }
    if (!o2n_gpu_cold_pressure(g_gpu_cold_on, left)) {
        return 0;
    }
    uint64_t target = o2n_nvn_gpu_cold_target(addr, O2N_GB_CHUNK);
    if (!target) {
        return 0;
    }
    const NvnPoolHost *p = &g_nvn.pools[(uint32_t)target - 1];
    return o2n_cold_owned_page((uintptr_t)p->cpu, p->size, addr, p->phys_epoch, serial)
               ? target : 0;
}

#ifndef O2N_COLD_BINDLESS_TEST
static bool cold_layout(const NvnTex *t, const DkImageLayout *l, uint64_t off, const NvnPoolHost *p,
                        O2nColdBacking backing, bool sparse)
{
    uint32_t bw = 1, bh = 1;
    o2n_nvn_block_size(t->format, &bw, &bh);
    const O2nNvnFormat *f = o2n_nvn_format(t->format);
    if (!f || !f->image) {
        return false;
    }
    bool generic = o2n_nvn_cold_layout(l);
    if (sparse && o2n_cold_generic_colour(p->flags, t, off, p->size, backing, generic, f->flags)) {
        return true;
    }
    return o2n_cold_asset(p->flags, t, off, bw != 1 || bh != 1, backing) &&
           o2n_cold_sampled(p->flags, t->flags, generic, f->flags);
}

/* Reserve before publishing a texture. With no room, fall back to an
   ordinary block. Holes can be reused without moving any live mappings. */
static bool cold_tail_reserve(NvnCold *u)
{
    if (!g_o2n_gate.lazy_side) {
        return false;
    }
    for (unsigned i = 0; i < O2N_ARRAY_SIZE(g_cold.tails); i++) {
        uint64_t free_bits = ~g_cold.tails[i];
        if (!free_bits) {
            continue;
        }
        unsigned bit = __builtin_ctzll(free_bits);
        uint32_t slot = i * 64 + bit + 1;
        if (SIDE_SLOT0 + g_side[1].size + slot * O2N_COLD_PAGE > COLD_TAIL_END) {
            return false;
        }
        g_cold.tails[i] |= 1ull << bit;
        if (slot > g_cold_tails) {
            g_cold_tails = slot;
        }
        u->tail_slot = slot;
        return true;
    }
    return false;
}

static void cold_tail_release(NvnCold *u)
{
    if (!u->tail_slot) {
        return;
    }
    uint32_t i = u->tail_slot - 1;
    g_cold.tails[i / 64] &= ~(1ull << (i % 64));
    while (g_cold_tails) {
        i = g_cold_tails - 1;
        if (g_cold.tails[i / 64] & (1ull << (i % 64))) {
            break;
        }
        g_cold_tails--;
    }
}

static void cold_tail_put(NvnCold *u, uint8_t *b)
{
    if (o2n_commit_svc_unmap((uintptr_t)b, O2N_COLD_PAGE)) {
        O2N_ERR("NVN: cannot release cold tail %u, keeping it reserved", u->tail_slot);
        u->tail_slot = 0; /* do not return this address to either allocator */
        u->keep = true;
    }
}

/* The copy's 512-byte units (block-linear textures start and end on them) as
   the CPU filled them, one sum each, at the end of the page: a pool's size is a
   multiple of 4 KiB, so it never reaches there. A unit whose sum is another
   later was written by the GPU (a copy into a texture). Only such units may go
   back into the pool's memory: the game may have put other data around them. */
#define COLD_UNIT 512u
static uint64_t *cold_sums(uint8_t *b)
{
    return (uint64_t *)(void *)(b + O2N_COLD_PAGE - O2N_COLD_PAGE / COLD_UNIT * 8);
}

static uint64_t cold_sum(const uint8_t *p)
{
    uint64_t h = 0x9E3779B97F4A7C15ull, w;
    for (uint32_t i = 0; i < COLD_UNIT; i += 8) {
        memcpy(&w, p + i, 8);
        h = (h ^ w) * 0x9FB21C651E98DF25ull;
        h ^= h >> 32;
    }
    return h;
}

/* The n bytes at the start of the copy b, from the pool's memory at p. */
static void cold_tail_fill(uint8_t *b, const uint8_t *p, uint64_t n)
{
    memcpy(b, p, n);
    for (uint64_t i = 0; i < n; i += COLD_UNIT) {
        cold_sums(b)[i / COLD_UNIT] = cold_sum(b + i);
    }
}

/* What the GPU wrote into the copy goes into the pool's memory. */
static void cold_tail_back(uint32_t slot, uint8_t *b, uint8_t *p, uint64_t n)
{
    static uint32_t told;
    uint32_t units = 0;
    armDCacheFlush(b, n);
    for (uint64_t i = 0; i < n; i += COLD_UNIT) {
        if (cold_sum(b + i) != cold_sums(b)[i / COLD_UNIT]) {
            memcpy(p + i, b + i, COLD_UNIT);
            armDCacheFlush(p + i, COLD_UNIT);
            units++;
        }
    }
    if (units && told++ < 4) {
        O2N_INFO("NVN: memory pool %u: the GPU wrote %u bytes into its last page; written back",
                 slot, units * COLD_UNIT);
    }
}

/* --- warm and cool ------------------------------------------------------------ */

/* Every queue has done what was sent to it. false: not in time (a queue may
   stand at a fence that only a later list signals). */
static bool cold_queues_done(bool retiring)
{
    const u64 t0 = armGetSystemTick();
    bool ok = retiring ? queues_idle(COLD_QUEUES_NS) : range_queues_idle_mode(true);
    if (ok) {
        /* The driver drops a done job's hold on the mappings a moment later;
           an unmap that comes before it sleeps for far longer. */
        svcSleepThread(COLD_JOBS_NS);
    }
    const uint64_t ns = armTicksToNs(armGetSystemTick() - t0);
    COLD_MAX(idle_max, ns);
    return ok;
}

/* cold_hot was published first. The gate takes the physical owner even
   if an in-flight pack has yet to set the out bit. o2n_gb_back materializes
   RAM/card records before filling zero holes. Never hold the owner over nvdrv. */
static uint32_t cold_back(NvnCold *u, const NvnPoolHost *h, uint64_t off, uint64_t size,
                          uint32_t tries)
{
    uint64_t a = (uintptr_t)h->cpu + off;
    if (!cold_fits(h, off, off + size)) {
        return k_fail;
    }
    uint32_t rc = gb_back_wait(a, size, tries, gb_need(a, size),
                               tries == 1 ? BACK_HEAL : BACK_NORMAL);
    if (rc) {
        return rc;
    }
    /* A partial guest unmap isn't a deferred chunk. Reject holes and
       replacement allocations before any cache maintenance or tail copy. */
    if (!o2n_gb_try_reclaim(&g_o2n_phys_owner)) {
        u->busy = true;
        COLD_ADD(owner_busy, 1);
        return O2N_COMMIT_RC_LOCK;
    }
    const O2nPhysLife *life = g_o2n_gb.life;
    uint32_t latest = o2n_phys_latest(life, a, size);
    o2n_phys_released();
    if (life && (!latest || latest > h->phys_epoch)) {
        O2N_INFO("NVN: cold pool %u stale backing: pool epoch %u, latest %u",
                 u->slot, h->phys_epoch, latest);
        /* The unit belongs to this pool generation. Cooling clears the
           retry timer, but cannot make replacement pages ours again. */
        u->stale = true;
        COLD_ADD(stale, 1);
        return k_fail;
    }
    /* Ordinary windows may already pin parts of this pool as uncached.
       Cold and late mappings flush and preserve that CPU attribute. */
    ResidentWalk walk = {.pool = h, .preserve_attrs = true};
    for (uint64_t at = off; at < off + size;) {
        O2nNvnRangeBounds run = range_resident(&walk, at, false);
        if (run.hi <= at) {
            return k_fail;
        }
        at = run.hi;
    }
    return 0;
}

/* Diagnose both backing failures and driver refusals. The last driver
   step is meaningful only after entering the cold map path. */
extern uint32_t g_o2n_cold_step;
static void cold_refused(const NvnCold *u, const NvnPoolHost *h, uint64_t lo, uint64_t hi,
                         uint32_t rc, bool backing)
{
    static uint32_t told;
    if (o2n_commit_rc_retry(rc) || u->retry.error == rc || told >= 24) {
        return;
    }
    told++;
    O2N_INFO("NVN: cold pool %u (%p, 0x%lx bytes, GPU 0x%lx): %s failed for 0x%lx..0x%lx "
             "(step %u, 0x%x); %u runs",
             u->slot, (void *)h->cpu, (unsigned long)h->size, (unsigned long)h->cold_gpu,
             backing ? "backing" : "mapping", (unsigned long)lo, (unsigned long)hi,
             backing || u->late ? 0 : g_o2n_cold_step, rc, u->r.n);
    for (uint32_t i = 0; i < u->r.n && i < 12; i++) {
        O2N_INFO("NVN:   run 0x%lx..0x%lx %s", (unsigned long)u->r.run[i].lo,
                 (unsigned long)u->r.run[i].hi, u->r.run[i].map ? "mapped" : "-");
    }
    uint64_t at = (uint64_t)(uintptr_t)h->cpu + lo;
    const uint64_t end = (uint64_t)(uintptr_t)h->cpu + hi;
    for (uint32_t i = 0; at < end && i < 24; i++) {
        MemoryInfo mi;
        u32 pi;
        if (R_FAILED(svcQueryMemory(&mi, &pi, at))) {
            break;
        }
        const uint64_t e = mi.addr + mi.size;
        O2N_INFO("NVN:   0x%lx..0x%lx type 0x%x attr 0x%x perm 0x%x device %u ipc %u, given back "
                 "0x%lx bytes",
                 (unsigned long)mi.addr, (unsigned long)e, mi.type, mi.attr, mi.perm,
                 mi.device_refcount, mi.ipc_refcount,
                 (unsigned long)gb_need(at, (e < end ? e : end) - at));
        at = e;
    }
}

static void *late_block(uint32_t slot, uint8_t *cpu, uint64_t size, uint64_t gpu, uint32_t *rc);

static void *cold_map(NvnCold *u, uint8_t *cpu, uint64_t size, uint64_t off, uint32_t *rc)
{
    return u->late ? late_block(u->slot, cpu, size, u->gpu + off, rc)
                   : o2n_nvn_cold_map(cpu, size, u->gpu + off, rc);
}

/* Existing device mappings can impose a cache-attribute transition
   inside a sparse page. Check it before requesting backing or changing
   CPU attributes. Unmapped memory may still be materialized later. */
static bool cold_uniform_pages(const NvnPoolHost *h, uint64_t lo, uint64_t hi)
{
    uint64_t base = (uintptr_t)h->cpu;
    uint32_t previous = 0;
    bool resident = false;
    while (lo < hi) {
        MemoryInfo mi;
        u32 pi;
        uint64_t at = base + lo;
        if (R_FAILED(svcQueryMemory(&mi, &pi, at)) || mi.addr > at ||
            mi.size <= at - mi.addr) {
            return false;
        }
        bool current = mi.type == MemType_Heap && mi.perm == Perm_Rw;
        uint64_t end = mi.addr + mi.size - base;
        if ((mi.attr & MemAttr_IsDeviceMapped) &&
            (!h->cold || !o2n_cold_mapped(&h->cold->r, lo, (end < hi ? end : hi) - lo))) {
            return false;
        }
        if ((resident || current) && o2n_cold_boundary(lo, previous, mi.attr, MemAttr_IsDeviceMapped)) {
            return false;
        }
        previous = mi.attr;
        resident = current;
        lo = end < hi ? end : hi;
    }
    return true;
}

/* Maps what of the unit has no mapping. */
static uint32_t cold_fill(NvnCold *u, NvnPoolHost *h, uint32_t tries)
{
    uint32_t rc = 0;
    for (uint32_t i = 0; i < u->r.n; i++) {
        O2nColdRun *r = &u->r.run[i];
        if (r->map) {
            continue;
        }
        if (u->borrowed) {
            /* pool_block owns the already resident pitch mapping until
               after cold_destroy. Map its handle once, never copy it. */
            rc = o2n_nvn_late_map(h->mb, h->cpu, h->size, u->gpu);
            r->map = rc ? NULL : h->mb;
        } else {
            if (u->retry.error && !cold_uniform_pages(h, r->lo, r->hi)) {
                cold_refused(u, h, r->lo, r->hi, k_fail, true);
                return k_fail;
            }
            rc = cold_back(u, h, r->lo, r->hi - r->lo, tries);
            if (rc) {
                cold_refused(u, h, r->lo, r->hi, rc, true);
                return rc;
            }
            /* A walk can validate several different attributes. Never
               hand their union to nvmap. A boundary inside one GPU page
               must wait for a uniform mapping, even if both sides are RW. */
            ResidentWalk walk = {.pool = h, .preserve_attrs = true};
            O2nNvnRangeBounds region = range_resident(&walk, r->lo, false);
            if (!o2n_cold_split(&u->r, i, region.hi)) {
                cold_refused(u, h, r->lo, r->hi, k_fail, true);
                return k_fail;
            }
            r = &u->r.run[i]; /* split may reallocate */
            r->map = cold_map(u, h->cpu + r->lo, r->hi - r->lo, r->lo, &rc);
        }
        if (!r->map) {
            rc = rc ? rc : k_fail;
            cold_refused(u, h, r->lo, r->hi, rc, false);
            return rc;
        }
        COLD_ADD(hot_bytes, r->hi - r->lo);
    }
    if (u->tail && !u->tail_map) {
        const uint64_t lo = h->size & ~(O2N_COLD_PAGE - 1);
        rc = cold_back(u, h, lo, h->size - lo, tries);
        if (rc || !u->tail_slot) {
            cold_refused(u, h, lo, h->size, rc ? rc : k_fail, true);
            return rc ? rc : k_fail;
        }
        uint64_t addr = g_o2n_gate.lazy_side + COLD_TAIL_END - u->tail_slot * O2N_COLD_PAGE;
        u64 used, total;
        if (svcGetInfo(&used, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0) ||
            svcGetInfo(&total, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0) ||
            !total || used > total) {
            return O2N_COMMIT_RC_RESTORE;
        }
        if (!o2n_gb_phys_fits(total - used, O2N_COLD_PAGE)) {
            return O2N_COMMIT_RC_LIMIT;
        }
        rc = o2n_commit_svc_map(addr, O2N_COLD_PAGE);
        if (rc) {
            return rc;
        }
        uint8_t *b = (uint8_t *)(uintptr_t)addr;
        cold_tail_fill(b, h->cpu + lo, h->size - lo);
        u->tail_map = cold_map(u, b, O2N_COLD_PAGE, lo, &rc);
        if (!u->tail_map) {
            rc = rc ? rc : k_fail;
            O2N_INFO("NVN: cold pool %u: its last page's copy at %p", u->slot, (void *)b);
            cold_refused(u, h, lo, h->size, rc, false);
            cold_tail_put(u, b);
            return rc;
        }
        u->tail_buf = b;
        COLD_ADD(hot_bytes, O2N_COLD_PAGE);
    }
    return 0;
}

/* Catch deko3d failures inside the pin lifetime so the outer replay
   guard cannot bypass o2n_nvn_unpin. */
static uint32_t cold_fill_guarded(NvnCold *u, NvnPoolHost *h, uint32_t tries)
{
    NvnGuard guard;
    int previous = o2n_nv_for(O2N_NV_FOR_TEXTURE);
    uint32_t rc;
    if (GUARD_TRY(&guard)) {
        guard_log("mapping a deferred texture");
        rc = k_fail;
    } else {
        rc = cold_fill(u, h, tries);
        GUARD_END(&guard);
    }
    o2n_nv_for(previous);
    return rc;
}

static void cold_invalidate(void)
{
    g_cold.revision++;
    for (uint32_t i = 0; i < NVN_MAX_QUEUES; i++) {
        g_refresh_queue[i] = true;
    }
}

/* Retry transient failures only. Stale units retain their VA until retirement. */
static bool cold_warm(NvnCold *u, bool idle)
{
    NvnPoolHost *h = &g_nvn.pools[u->slot - 1];
    const u64 t0 = armGetSystemTick();
    if (!o2n_cold_can_warm(&u->r, u->tail, u->stale) ||
        !o2n_cold_retry_due(&u->retry, t0, idle)) {
        return false;
    }
    __atomic_store_n(&h->cold_hot, 1, __ATOMIC_SEQ_CST);
    if (!u->hot) {
        u->hot = true;
        COLD_ADD(hot, 1);
        COLD_ADD(warmed, 1);
    }
    bool wait = !idle && (!g_cold.failed_at ||
                          armTicksToNs(t0 - g_cold.failed_at) >= COLD_FAILED_NS);
    /* Pair with o2n_nvn_unmap_begin. A concurrent physical unmap
       invalidates through the service mailbox before changing the pages. */
    uint32_t rc;
    for (unsigned attempt = 0;; attempt++) {
        unsigned pin = o2n_nvn_pin(&g_nvn_pins, (uintptr_t)h->cpu, h->size);
        u->busy = pin == O2N_NVN_PREMAP_COUNT;
        rc = O2N_COMMIT_RC_LOCK;
        if (u->busy) {
            COLD_ADD(pin_busy, 1);
        } else {
            rc = cold_fill_guarded(u, h, wait && !attempt ? COLD_TRIES : 1);
            o2n_nvn_unpin(&g_nvn_pins, pin);
            if (attempt && !rc) {
                COLD_ADD(recovered, 1);
            }
        }
        if (!rc || !o2n_cold_retry_now(idle, u->stale, o2n_commit_rc_retry(rc),
                                       attempt, armTicksToNs(armGetSystemTick() - t0))) {
            if (rc && u->late && !u->busy) {
                COLD_ADD(late_failed, 1);
            }
            break;
        }
        svcSleepThread(100000);
    }
    cold_invalidate();
    const u64 t1 = armGetSystemTick();
    const uint64_t ns = armTicksToNs(t1 - t0);
    COLD_ADD(warm_ns, ns);
    COLD_MAX(warm_max, ns);
    u->missing = rc != 0;
    /* Pin and lifetime-check contention says nothing about free memory.
       Coalesce duplicate binds briefly without throttling unrelated pools. */
    bool pressure = !u->busy && o2n_commit_rc_waits(rc);
    uint64_t interval = u->busy ? 1000000ull : O2N_COLD_RETRY_NS;
    o2n_cold_retry_result(&u->retry, t1, armNsToTicks(interval), rc, o2n_commit_rc_retry(rc), idle);
    if (rc) {
        if (!u->tail_map && !o2n_cold_bytes(&u->r, true)) {
            u->hot = false;
            COLD_ADD(hot, -1);
            if (!__atomic_load_n(&h->mixed, __ATOMIC_ACQUIRE)) {
                __atomic_store_n(&h->cold_hot, 0, __ATOMIC_SEQ_CST);
            }
        }
        if (u->stale || u->busy) {
            return false;
        }
        /* A bad input cannot be fixed by evicting unrelated textures. */
        if (!idle && pressure) {
            g_cold.failed_at = t1;
            g_cold.next = 0; /* what is unused goes at the next present */
        }
        const uint32_t n = COLD_ADD(failed, 1);
        if (n <= 16 || !(n & (n - 1))) {
            O2N_ERR("NVN: memory pool %u: its textures (%lu KiB) are needed again, and part of "
                    "them could not be mapped (0x%x, %lu ms): retry pending "
                    "(%u times so far)",
                    u->slot, (unsigned long)((o2n_cold_bytes(&u->r, false) +
                                             (u->tail ? h->size % O2N_COLD_PAGE : 0)) >> 10), rc,
                    (unsigned long)(ns / 1000000), n);
        }
    }
    return !rc;
}

/* On an unmap error keep the unit excluded, including any runs which
   already came off. Replay must refill those before the next use. */
static bool cold_cool(NvnCold *u)
{
    NvnPoolHost *h = &g_nvn.pools[u->slot - 1];
    g_cold.revision++;
    u->missing = true;
    for (uint32_t i = 0; i < u->r.n; i++) {
        O2nColdRun *r = &u->r.run[i];
        if (!r->map) {
            continue;
        }
        if (!o2n_nvn_cold_unmap(u->borrowed ? NULL : r->map, u->gpu + r->lo, u->late)) {
            return false;
        }
        r->map = NULL;
        COLD_ADD(hot_bytes, -(r->hi - r->lo));
        if (!u->borrowed) {
            armDCacheFlush(h->cpu + r->lo, r->hi - r->lo);
        }
    }
    if (u->tail_map) {
        uint64_t lo = h->size & ~(O2N_COLD_PAGE - 1);
        if (!o2n_nvn_cold_unmap(u->tail_map, u->gpu + lo, u->late)) {
            return false;
        }
        u->tail_map = NULL;
        COLD_ADD(hot_bytes, -O2N_COLD_PAGE);
        cold_tail_back(u->slot, u->tail_buf, h->cpu + lo, h->size - lo);
        cold_tail_put(u, u->tail_buf);
        u->tail_buf = NULL;
    }
    if (u->hot) {
        COLD_ADD(hot, -1);
        COLD_ADD(cooled, 1);
    }
    u->hot = u->missing = false;
    u->retry = (O2nColdRetry){0};
    o2n_cold_join(&u->r);
    __atomic_store_n(&h->cold_hot, 0, __ATOMIC_SEQ_CST);
    return true;
}

/* First range starting strictly after gpu. */
static uint32_t cold_upper(uint64_t gpu)
{
    uint32_t lo = 0, hi = g_cold.n;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (g_cold.unit[mid]->gpu <= gpu) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return lo;
}

static NvnCold *cold_find(uint64_t gpu)
{
    uint32_t i = cold_upper(gpu);
    NvnCold *u = i ? g_cold.unit[i - 1] : NULL;
    return u && gpu - u->gpu < u->span ? u : NULL;
}

static NvnCold *cold_unit(uint32_t slot, NvnPoolHost *ph, bool late)
{
    if (ph->cold) {
        return ph->cold;
    }
    const uint64_t span = (ph->size + O2N_COLD_PAGE - 1) & ~(O2N_COLD_PAGE - 1);
    NvnCold *u = calloc(1, sizeof(*u));
    const uint64_t gpu = u ? o2n_nvn_cold_range(span) : 0;
    if (!gpu) {
        free(u);
        return NULL;
    }
    u->slot = slot;
    uint32_t i = cold_upper(gpu);
    memmove(g_cold.unit + i + 1, g_cold.unit + i, (g_cold.n - i) * sizeof(u));
    g_cold.unit[i] = u;
    u->gpu = gpu;
    u->span = span;
    u->late = late;
    u->borrowed = ph->mb != NULL;
    u->keep = late;
    COLD_ADD(n, 1);
    o2n_nvn_space_note(O2N_SPACE_XGENERIC, slot, gpu, span);
    ph->cold = u;
    __atomic_store_n(&ph->cold_gpu, gpu, __ATOMIC_SEQ_CST);
    return u;
}

static bool cold_destroy(NvnPoolHost *h);

/* Texture h at ioff of its pool, isize bytes. false: it gets a block. */
static bool cold_tex(NvnTexHost *h, NvnPoolHost *ph, const DkImageLayout *il, uint64_t ioff,
                     uint64_t isize, bool late)
{
    if (ioff >= ph->size || !isize || isize > ph->size - ioff) {
        return false;
    }
    bool fresh = !ph->cold;
    NvnCold *u = cold_unit(h->pool, ph, late);
    const uint64_t had = u ? o2n_cold_bytes(&u->r, false) : 0;
    uint64_t lo;
    bool tail = o2n_cold_tail(ioff, isize, ph->size, &lo);
    uint64_t gpu = u ? o2n_nvn_image_address(u->gpu, ioff, isize) : 0;
    if (!gpu || u->stale ||
        (u->borrowed && !o2n_nvn_image_address(ph->gpu, ioff, isize)) ||
        (tail && !u->tail_slot && !cold_tail_reserve(u)) ||
        !o2n_nvn_cold_image(&h->img, il, gpu) ||
        !o2n_cold_add(&u->r, u->borrowed ? 0 : ioff, u->borrowed ? ph->size : isize, ph->size)) {
        if (fresh && u) {
            (void)cold_destroy(ph);
        }
        return false;
    }
    COLD_ADD(bytes, o2n_cold_bytes(&u->r, false) - had);
    if (!u->tail && tail) {
        u->tail = true;
        u->missing = u->hot;
    }
    u->missing |= u->hot && o2n_cold_bytes(&u->r, true) != o2n_cold_bytes(&u->r, false);
    /* Its data in the last page, converted a moment ago (nvn.c nocpu_convert),
       goes into the copy the GPU reads. */
    o2n_nvn_cold_written(h->pool, ph->cpu + ioff, isize);
    h->cold = true;
    h->late = late;
    g_cold.revision++;
    return true;
}

/* Whether the unit's mappings may cover [a, a + n) of the memory. */
static bool cold_covers(const NvnPoolHost *h, uint64_t a, uint64_t n)
{
    const uint64_t base = (uint64_t)(uintptr_t)h->cpu;
    const uint64_t lo = a > base ? a - base : 0, hi = a + n > base ? a + n - base : 0;
    return hi > lo && (o2n_cold_hit(&h->cold->r, lo, hi) ||
                       (h->cold->tail && hi > (h->size & ~(O2N_COLD_PAGE - 1))));
}

void o2n_nvn_cold_written(uint32_t slot, const uint8_t *p, uint64_t n)
{
    if (!slot || slot > NVN_MAX_POOLS) {
        return;
    }
    const NvnPoolHost *h = &g_nvn.pools[slot - 1];
    const NvnCold *u = h->cold;
    if (!u || !u->tail_buf) {
        return;
    }
    const uint64_t tail = h->size & ~(O2N_COLD_PAGE - 1);
    uint8_t *m = h->cpu + tail, *b = u->tail_buf;
    uint64_t lo = (uint64_t)(p - h->cpu), hi = lo + n;
    lo = lo > tail ? lo - tail : 0;
    hi = (hi < h->size ? hi : h->size) > tail ? (hi < h->size ? hi : h->size) - tail : 0;
    for (uint64_t i = lo & ~(uint64_t)(COLD_UNIT - 1); i < hi; i += COLD_UNIT) {
        armDCacheFlush(b + i, COLD_UNIT);
        if (cold_sum(b + i) != cold_sums(b)[i / COLD_UNIT]) {
            /* What the GPU wrote around the new bytes stays. */
            const uint64_t e = i + COLD_UNIT;
            memcpy(m + i, b + i, lo > i ? lo - i : 0);
            if (hi < e) {
                memcpy(m + hi, b + hi, e - hi);
            }
        }
        memcpy(b + i, m + i, COLD_UNIT);
        cold_sums(b)[i / COLD_UNIT] = cold_sum(b + i);
        armDCacheFlush(b + i, COLD_UNIT);
    }
}

static bool cold_destroy(NvnPoolHost *h)
{
    NvnCold *u = h->cold;
    if (!u) {
        return true;
    }
    if (u->hot && (!cold_queues_done(true) || !cold_cool(u))) {
        o2n_gate_stop_what(O2N_STOP_GPU_WAIT, u->gpu, u->slot, 0, "cold pool retirement");
        return false;
    }
    uint32_t i = cold_upper(u->gpu) - 1;
    memmove(g_cold.unit + i, g_cold.unit + i + 1, (g_cold.n - i - 1) * sizeof(u));
    COLD_ADD(n, -1);
    COLD_ADD(bytes, -o2n_cold_bytes(&u->r, false));
    o2n_nvn_cold_range_free(u->gpu, u->span);
    cold_invalidate();
    cold_tail_release(u);
    o2n_cold_free(&u->r);
    free(u);
    h->cold = NULL;
    __atomic_store_n(&h->cold_gpu, 0, __ATOMIC_RELEASE);
    return true;
}

#endif

static bool late_warm(NvnCold *u, bool idle);

static bool cold_use(NvnCold *u, NvnQueueHost *q)
{
    if (!u) {
        return true;
    }
    if (u->stale) {
        return false;
    }
    u->used_at = armGetSystemTick();
    u->used_present = g_cold.presents;
    if (u->hot && !u->missing) {
        return true;
    }
    bool ok = u->late ? late_warm(u, false) : cold_warm(u, false);
    if (q) {
        heal_barrier(q);
    }
    return ok;
}

/* A register handle can name any registered image, including a copy.
   Warm the registered runs, including tails and partially mapped units.
   Unused TICs can point into gaps in a reservation. Only explicit binds
   require a particular address to be covered. */
static bool cold_opaque_ready(const NvnReplayState *rs)
{
    if (!g_cold.n) {
        return true;
    }
    static uint64_t ready_revision = UINT64_MAX;
    NvnQueueHost *q = (NvnQueueHost *)((uintptr_t)rs - offsetof(NvnQueueHost, rs));
    if (ready_revision == g_cold.revision) {
        heal_barrier(q);
        return true;
    }
    for (uint32_t i = 0; i < g_cold.n; i++) {
        NvnCold *u = g_cold.unit[i];
        /* Stale units retain their sparse VA until retirement. Holes read
           zero, and explicit binds still fail in cold_use. */
        if (u->stale || (u->hot && !u->missing)) {
            continue;
        }
        /* cold_use updates both idle clocks. Batch the queue refresh after
           all mappings, including any completed before a failed warm. */
        if (!cold_use(u, NULL) && !u->stale) {
            heal_barrier(q);
            return false;
        }
    }
    heal_barrier(q);
    ready_revision = g_cold.revision;
    return true;
}

#ifndef O2N_COLD_BINDLESS_TEST
/* A TIC can point into the reservation but outside every registered
   run. A successful warm alone does not establish coverage at that VA. */
static bool cold_descriptor_use(uint64_t addr, NvnQueueHost *q)
{
    NvnCold *u = cold_find(addr);
    if (!u) {
        return true;
    }
    if (!cold_use(u, q)) {
        return false;
    }
    uint64_t off = addr - u->gpu;
    return o2n_cold_mapped(&u->r, off, 1) ||
           (u->tail_map && off >= (g_nvn.pools[u->slot - 1].size & ~(O2N_COLD_PAGE - 1)) &&
            off < g_nvn.pools[u->slot - 1].size);
}

/* Look at live TIC words instead of trusting an ID shared by several
   descriptor pools. This also catches a copy with no registration at all. */
static bool cold_bind(NvnQueueHost *q, uint64_t handle)
{
    if (!g_cold.n) {
        return true;
    }
    const uint32_t *tic = tic_words(&q->rs, handle & (NVN_REG_IDS - 1));
    return cold_descriptor_use(o2n_nvn_tic_address(tic), q);
}

static void cold_bound(NvnQueueHost *q)
{
    if (!g_cold.n) {
        return;
    }
    NvnReplayState *rs = &q->rs;
    for (uint32_t s = 0; s < NVN_STAGES; s++) {
        for (uint32_t i = 0; i < 32; i++) {
            if (rs->tex[s][i]) {
                cold_bind(q, rs->tex[s][i]);
            }
        }
        for (uint32_t i = 0; i < 8; i++) {
            if (rs->img[s][i]) {
                cold_bind(q, rs->img[s][i]);
            }
        }
        for (uint32_t i = 0; i < O2N_PACK_C2_SEP_SLOTS; i++) {
            if (rs->septex[s][i]) {
                cold_bind(q, rs->septex[s][i]);
            }
        }
    }
}

static bool cold_due(const NvnCold *u, uint64_t now, uint64_t age, uint64_t presents)
{
    return u->hot && !u->keep && armTicksToNs(now - u->used_at) >= age &&
           g_cold.presents - u->used_present >= presents &&
           cold_unused(&g_nvn.pools[u->slot - 1]);
}

/* Takes out what is due. The queues are done. false: there
   is more, for later. */
static bool cold_round(uint64_t age, uint64_t presents)
{
    const u64 now = armGetSystemTick();
    COLD_ADD(rounds, 1);
    for (uint32_t i = 0; i < g_cold.n; i++) {
        NvnCold *u = g_cold.unit[i];
        if (!cold_due(u, now, age, presents)) {
            continue;
        }
        const u64 t = armGetSystemTick();
        if (armTicksToNs(t - now) >= COLD_ROUND_NS) {
            return false;
        }
        if (!cold_cool(u)) {
            u->keep = true;
        }
        const uint64_t ns = armTicksToNs(armGetSystemTick() - t);
        COLD_MAX(unmap_max, ns);
    }
    return true;
}

/* At each present: units nothing has used for a while go, when memory is
   short. */
static void cold_tick(void)
{
    if (!g_cold.n || !cold_enabled()) {
        return;
    }
    g_cold.presents++;
    if (g_cold.presents < g_cold.next || !g_cold.hot) {
        return;
    }
    g_cold.next = g_cold.presents + COLD_LOOK;
    u64 used = 0, total = 0;
    svcGetInfo(&used, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0);
    svcGetInfo(&total, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0);
    if (used + O2N_COLD_FREE < total) {
        return;
    }
    const u64 now = armGetSystemTick();
    const bool tight =
        used + COLD_TIGHT > total ||
        (g_cold.failed_at && armTicksToNs(now - g_cold.failed_at) < COLD_FAILED_NS);
    const uint64_t age = tight ? COLD_TIGHT_NS : COLD_IDLE_NS;
    const uint64_t presents = tight ? COLD_TIGHT_PRESENTS : COLD_IDLE_PRESENTS;
    uint64_t due = 0, oldest = 0;
    for (uint32_t i = 0; i < g_cold.n; i++) {
        const NvnCold *u = g_cold.unit[i];
        if (cold_due(u, now, age, presents)) {
            const uint64_t late = armTicksToNs(now - u->used_at) - age;
            due += o2n_cold_bytes(&u->r, true) + (u->tail_map ? O2N_COLD_PAGE : 0);
            oldest = late > oldest ? late : oldest;
        }
    }
    if (!due || (due < (used + O2N_COLD_LOW < total ? COLD_BATCH : COLD_BATCH_LOW) &&
                 oldest < COLD_LATE_NS && !tight)) {
        return;
    }
    if (!cold_queues_done(false)) {
        /* Each such wait holds the picture up: less and less often. */
        COLD_ADD(gave_up, 1);
        g_cold.in_vain += g_cold.in_vain < 6;
        g_cold.next = g_cold.presents + ((uint64_t)COLD_LOOK << g_cold.in_vain);
        return;
    }
    g_cold.in_vain = 0;
    if (!cold_round(age, presents)) {
        g_cold.next = g_cold.presents + 5; /* the rest soon */
    }
}

/* Same net delta as the physical reclaim pass, including slab debt.
   Cumulative successful releases, not current occupancy or VA unmapped. */
void o2n_nvn_cold_saved(int64_t net, bool saved)
{
    COLD_ADD(net, net);
    COLD_ADD(packed, saved);
}

void o2n_nvn_cold_log_status(bool final)
{
#define COLD_READ(f) __atomic_load_n(&g_cold.f, __ATOMIC_RELAXED)
    if (!g_cold.want && !COLD_READ(n) && !COLD_READ(packed) && !COLD_READ(rej_flags) &&
        !COLD_READ(rej_gb) && !COLD_READ(rej_used) && !COLD_READ(rej_layout)) {
        return;
    }
#define COUNT(f) ((unsigned long)COLD_READ(f))
    O2N_INFO_LONG("NVN: cold pools: live=%u mapped=%u texture_mib=%lu mapped_mib=%lu "
                  "rej_flags=%lu rej_used=%lu rej_gb=%lu rej_layout=%lu, "
                  "warms=%u cooled=%u failures=%u fence_timeouts=%u packed_chunks=%lu "
                  "net_reclaimed_mib=%ld stale_backing=%u%s",
                  COLD_READ(n), COLD_READ(hot), (unsigned long)(COLD_READ(bytes) >> 20),
                  (unsigned long)(COLD_READ(hot_bytes) >> 20), COUNT(rej_flags), COUNT(rej_used),
                  COUNT(rej_gb), COUNT(rej_layout), COLD_READ(warmed), COLD_READ(cooled),
                  COLD_READ(failed), COLD_READ(gave_up), COUNT(packed),
                  (long)(COLD_READ(net) / 1048576), COLD_READ(stale), final ? " final" : "");
    O2N_INFO("NVN: cold attempts: pin_busy=%u owner_busy=%u immediate_retry_ok=%u",
             COLD_READ(pin_busy), COLD_READ(owner_busy), COLD_READ(recovered));
    O2N_INFO_LONG("NVN: deferred 0xa1: cold=%lu late=%lu (borrow=%lu retry=%lu), "
                  "skipped: unsupported=%lu used=%lu gb=%lu layout=%lu policy=%lu setup=%lu",
                  COUNT(a1_cold), COUNT(a1_late), COUNT(a1_borrow), COUNT(a1_retry),
                  COUNT(a1_unsupported), COUNT(a1_used), COUNT(a1_gb), COUNT(a1_layout),
                  COUNT(a1_policy), COUNT(a1_setup));
#undef COUNT
#undef COLD_READ
}
#endif
