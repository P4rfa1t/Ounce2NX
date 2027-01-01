#include "o2n/mem_calm.h"

O2nMemCalm g_o2n_calm;

#ifdef __SWITCH__
#include <switch.h>

static uint64_t o2n_calm_tick(void)
{
    return armGetSystemTick();
}

static bool o2n_free_bytes(uint64_t *available)
{
    uint64_t used, total;
    if (svcGetInfo(&total, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0) ||
        svcGetInfo(&used, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0) || !total || used > total) {
        return false;
    }
    *available = total - used;
    return true;
}
#else
/* Host tests supply deterministic time and memory readings. */
uint64_t o2n_calm_tick(void);
bool o2n_free_bytes(uint64_t *available);

/* Host model only. The original selects and locks a sub-arena and accounts for the number
   of bytes evicted. Its helper cannot be called with the cache itself. */
void o2n_page_cache(uintptr_t cache, uint64_t want)
{
    ((O2nPageBody)(uintptr_t)g_o2n_calm.page_body)(cache, want);
}
#endif

void o2n_calm_present(uint64_t tick)
{
    /* Require consecutive frames after an idle gap. */
    uint64_t previous = g_o2n_calm.previous;
    __atomic_store_n(&g_o2n_calm.frame, tick - previous < O2N_CALM_SECOND / 4 ? tick : 0,
                     __ATOMIC_RELAXED);
    g_o2n_calm.previous = tick;
}

/* Even a non-full request can signal a level transition. Publish every
   explicit request after the original has updated the engine state. */
void o2n_collect_try(uintptr_t engine, uint64_t full)
{
    ((O2nCollectTry)(uintptr_t)g_o2n_calm.try_body)(engine, full);
    __atomic_store_n(&g_o2n_calm.full_pending, true, __ATOMIC_RELEASE);
}

void o2n_collect_enter(uintptr_t engine)
{
    uint64_t free_bytes;
    bool full = __atomic_exchange_n(&g_o2n_calm.full_pending, false, __ATOMIC_ACQUIRE);
    if (!full && o2n_free_bytes(&free_bytes) &&
        o2n_collect_defer(o2n_calm_tick(), __atomic_load_n(&g_o2n_calm.frame, __ATOMIC_RELAXED),
                          __atomic_load_n(&g_o2n_calm.last_enter, __ATOMIC_RELAXED), free_bytes,
                          g_o2n_calm.gc_min_mib, full)) {
        __atomic_fetch_add(&g_o2n_calm.deferred, 1, __ATOMIC_RELAXED);
        return;
    }
    ((O2nCollectEnter)(uintptr_t)g_o2n_calm.enter_body)(engine);
    /* A void conditional check does not say whether collection ran. */
    __atomic_store_n(&g_o2n_calm.last_enter, o2n_calm_tick(), __ATOMIC_RELAXED);
}
