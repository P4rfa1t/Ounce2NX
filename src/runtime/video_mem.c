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
    if (!p) {
        return NULL;
    }
    size_t mapped = o2n_slab_size(&g_video, p);
    uint32_t rc = o2n_commit_svc_map((uintptr_t)p, mapped);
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
    g_mapped += mapped;
    if (g_mapped > g_peak) {
        g_peak = g_mapped;
    }
    o2n_spin_unlock(&g_stats_lock);
    return p;
}

bool o2n_video_mem_free(void *p)
{
    uintptr_t addr = (uintptr_t)p;
    uintptr_t base = (uintptr_t)g_video.base;
    if (!base || addr - base >= O2N_VIDEO_SIDE_SIZE) {
        return false;
    }
    size_t mapped = o2n_slab_size(&g_video, p);
    if (!mapped) {
        return true;
    }
    uint32_t rc = o2n_commit_svc_unmap(addr, mapped);
    if (rc) {
        if (!__atomic_exchange_n(&g_unmap_failed, true, __ATOMIC_RELAXED)) {
            O2N_ERR("video memory: unmap of %lu KiB failed (0x%x), range kept reserved",
                    (unsigned long)(mapped >> 10), rc);
        }
        return true;
    }
    o2n_spin_lock(&g_stats_lock);
    g_mapped -= mapped;
    g_returned += mapped;
    o2n_spin_unlock(&g_stats_lock);
    o2n_slab_free(&g_video, p);
    return true;
}

void o2n_video_mem_report(const char *who)
{
    o2n_spin_lock(&g_stats_lock);
    size_t mapped = g_mapped, peak = g_peak, returned = g_returned;
    o2n_spin_unlock(&g_stats_lock);
    O2N_INFO("%s: video memory after decoder teardown: %lu KiB mapped, %lu KiB high-water, "
             "%lu KiB returned since boot",
             who, (unsigned long)(mapped >> 10), (unsigned long)(peak >> 10),
             (unsigned long)(returned >> 10));
}
