#include "ledger_sources.h"
#include "o2n/video_mem.h"

#include "o2n/commit_boot.h"
#include "o2n/log.h"
#include "o2n/slab.h"

#if defined(__SWITCH__) || defined(O2N_TEST_VIDEO_RETRY)
#include "o2n/reclaim.h"
#endif

/* The slab tracks virtual runs. Forcing whole pages keeps its metadata out of
   the unbacked range. A run stays reserved until its unmap succeeds, so an
   allocation on another decoder cannot reuse it during the SVC. */
static O2nSlab g_video;
static O2nSpin g_stats_lock = O2N_SPIN_INIT;
static size_t g_mapped, g_peak, g_returned;
static bool g_map_failed, g_unmap_failed;

uint64_t o2n_ledger_video(void)
{
    return __atomic_load_n(&g_mapped, __ATOMIC_ACQUIRE);
}

typedef struct {
    void *p;
    size_t size;
    uint64_t since;
    bool evict, busy;
} O2nVideoWarm;

static O2nSpin g_warm_lock = O2N_SPIN_INIT;
static O2nVideoWarm g_warm[O2N_VIDEO_WARM_COUNT];

bool o2n_video_mem_init(uint64_t base)
{
    return base && o2n_slab_init(&g_video, (void *)(uintptr_t)base, O2N_VIDEO_SIDE_SIZE);
}

void *o2n_video_mem_alloc(size_t size)
{
    if (!g_video.base || !size || size > O2N_VIDEO_SIDE_SIZE) {
        return NULL;
    }
    void *p = o2n_slab_alloc(&g_video, O2N_SLAB_PAGE, size);
    if (!p && o2n_video_mem_warm_sweep(0, true)) {
        p = o2n_slab_alloc(&g_video, O2N_SLAB_PAGE, size);
    }
    if (!p) {
        return NULL;
    }
    size_t mapped = o2n_slab_size(&g_video, p);
    uint32_t rc = o2n_commit_svc_map((uintptr_t)p, mapped);
    if (rc && o2n_video_mem_warm_sweep(0, true)) {
        rc = o2n_commit_svc_map((uintptr_t)p, mapped);
    }
#if defined(__SWITCH__) || defined(O2N_TEST_VIDEO_RETRY)
    /* The slab run stays reserved across retries. Like gate.c's map_wait,
       release reserve first, then ask the supervisor if more is needed. */
    for (unsigned t = 0; t < 16 && o2n_commit_rc_waits(rc); t++) {
        if (!o2n_reclaim_release_reserve(0)) {
            (void)o2n_commit_oom_wait(&g_o2n_commit);
        }
        rc = o2n_commit_svc_map((uintptr_t)p, mapped);
    }
#endif
    if (rc) {
        o2n_slab_free(&g_video, p);
        if (!__atomic_exchange_n(&g_map_failed, true, __ATOMIC_RELAXED)) {
            O2N_ERR("video memory: map of %lu KiB failed (0x%x)", (unsigned long)(mapped >> 10), rc);
        }
        return NULL;
    }
    o2n_spin_lock(&g_stats_lock);
    __atomic_add_fetch(&g_mapped, mapped, __ATOMIC_RELEASE);
    if (g_mapped > g_peak) {
        g_peak = g_mapped;
    }
    o2n_spin_unlock(&g_stats_lock);
    return p;
}

static bool release_run(void *p, size_t mapped)
{
    uintptr_t addr = (uintptr_t)p;
    uint32_t rc = o2n_commit_svc_unmap(addr, mapped);
    if (rc) {
        if (!__atomic_exchange_n(&g_unmap_failed, true, __ATOMIC_RELAXED)) {
            O2N_ERR("video memory: unmap of %lu KiB failed (0x%x), range kept reserved",
                    (unsigned long)(mapped >> 10), rc);
        }
        return false;
    }
    o2n_spin_lock(&g_stats_lock);
    __atomic_sub_fetch(&g_mapped, mapped, __ATOMIC_RELEASE);
    g_returned += mapped;
    o2n_spin_unlock(&g_stats_lock);
    o2n_slab_free(&g_video, p);
    return true;
}

bool o2n_video_mem_free(void *p)
{
    uintptr_t base = (uintptr_t)g_video.base;
    if (!base || (uintptr_t)p - base >= O2N_VIDEO_SIDE_SIZE) {
        return false;
    }
    size_t mapped = o2n_slab_size(&g_video, p);
    if (mapped) {
        (void)release_run(p, mapped);
    }
    return true;
}

bool o2n_video_mem_warm_put(void *p, uint64_t now)
{
    if (!g_video.base || (uintptr_t)p - (uintptr_t)g_video.base >= O2N_VIDEO_SIDE_SIZE) {
        return false;
    }
    size_t size = o2n_slab_size(&g_video, p);
    if (!size || size > O2N_VIDEO_WARM_BYTES) {
        return false;
    }
    o2n_spin_lock(&g_warm_lock);
    int empty = -1;
    size_t total = 0;
    for (int i = 0; i < O2N_VIDEO_WARM_COUNT; i++) {
        total += g_warm[i].size;
        if (!g_warm[i].p) {
            empty = i;
        }
    }
    bool cached = empty >= 0 && size <= O2N_VIDEO_WARM_BYTES - total;
    if (cached) {
        g_warm[empty] = (O2nVideoWarm){.p = p, .size = size, .since = now};
    }
    o2n_spin_unlock(&g_warm_lock);
    return cached;
}

void *o2n_video_mem_warm_take(size_t size, uint64_t now)
{
    o2n_video_mem_warm_sweep(now, false);
    o2n_spin_lock(&g_warm_lock);
    int best = -1;
    for (int i = 0; i < O2N_VIDEO_WARM_COUNT; i++) {
        O2nVideoWarm *e = &g_warm[i];
        if (e->p && !e->evict && now - e->since < O2N_VIDEO_WARM_TTL_NS &&
            e->size >= size &&
            (best < 0 || e->size < g_warm[best].size)) {
            best = i;
        }
    }
    void *p = NULL;
    if (best >= 0) {
        p = g_warm[best].p;
        g_warm[best] = (O2nVideoWarm){0};
    }
    o2n_spin_unlock(&g_warm_lock);
    return p;
}

size_t o2n_video_mem_warm_sweep(uint64_t now, bool pressure)
{
    size_t freed = 0;
    /* Make every eligible entry unavailable before starting any unmap.
       A concurrent decoder cannot take another expired or pressured run
       while the first SVC is in flight. */
    o2n_spin_lock(&g_warm_lock);
    for (int i = 0; i < O2N_VIDEO_WARM_COUNT; i++) {
        O2nVideoWarm *e = &g_warm[i];
        if (e->p && (pressure || now - e->since >= O2N_VIDEO_WARM_TTL_NS)) {
            e->evict = true;
        }
    }
    o2n_spin_unlock(&g_warm_lock);
    for (int i = 0; i < O2N_VIDEO_WARM_COUNT; i++) {
        o2n_spin_lock(&g_warm_lock);
        O2nVideoWarm *e = &g_warm[i];
        if (!e->p || e->busy || !e->evict) {
            o2n_spin_unlock(&g_warm_lock);
            continue;
        }
        e->evict = e->busy = true;
        void *p = e->p;
        size_t size = e->size;
        o2n_spin_unlock(&g_warm_lock);

        /* An in-flight or failed unmap stays reserved and unavailable to take. */
        bool ok = release_run(p, size);
        o2n_spin_lock(&g_warm_lock);
        if (ok) {
            freed += size;
            *e = (O2nVideoWarm){0};
        } else {
            e->busy = false;
        }
        o2n_spin_unlock(&g_warm_lock);
    }
    return freed;
}

bool o2n_video_mem_warm_pending(void)
{
    o2n_spin_lock(&g_warm_lock);
    bool pending = false;
    for (int i = 0; i < O2N_VIDEO_WARM_COUNT; i++) {
        pending |= g_warm[i].p != NULL;
    }
    o2n_spin_unlock(&g_warm_lock);
    return pending;
}

void o2n_video_mem_report(const char *who)
{
    o2n_spin_lock(&g_stats_lock);
    size_t mapped = g_mapped, peak = g_peak, returned = g_returned;
    o2n_spin_unlock(&g_stats_lock);
    o2n_spin_lock(&g_warm_lock);
    size_t warm = 0;
    for (int i = 0; i < O2N_VIDEO_WARM_COUNT; i++) {
        warm += g_warm[i].size;
    }
    o2n_spin_unlock(&g_warm_lock);
    O2N_INFO("%s: video memory after decoder teardown: %lu KiB mapped, %lu KiB high-water, "
             "%lu KiB returned since boot, %lu KiB warm",
             who, (unsigned long)(mapped >> 10), (unsigned long)(peak >> 10),
             (unsigned long)(returned >> 10), (unsigned long)(warm >> 10));
}
