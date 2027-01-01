#pragma once

#include <stdbool.h>
#include <stdint.h>

#define O2N_CALM_SECOND UINT64_C(19200000)

/* The force request consumes bit zero of w1. Carry the whole register
   through the wrapper so neither it nor the engine pointer is narrowed. */
typedef void (*O2nCollectEnter)(uintptr_t engine);
typedef void (*O2nCollectTry)(uintptr_t engine, uint64_t full);
typedef void (*O2nPageBody)(uintptr_t cache, uint64_t want);
typedef uint64_t (*O2nPageEvict)(uintptr_t arena, uint64_t bytes, uint32_t *arena_id);

typedef struct {
    uint64_t page_body, enter_body, try_body;
    uint64_t last_enter, frame, previous;
    bool full_pending;
    uint32_t gc_min_mib;
    uint64_t flushes, deferred;
} O2nMemCalm;

extern O2nMemCalm g_o2n_calm;

static inline bool o2n_page_due(uint64_t now, uint64_t last, uint64_t free_bytes, uint32_t mib)
{
    return mib && free_bytes < ((uint64_t)mib << 20) &&
           (!last || now - last >= O2N_CALM_SECOND);
}

static inline bool o2n_collect_defer(uint64_t now, uint64_t frame, uint64_t last_enter,
                                     uint64_t free_bytes, uint32_t mib, bool full)
{
    return !full && mib && free_bytes >= ((uint64_t)mib << 20) && frame && last_enter &&
           now - frame < O2N_CALM_SECOND / 4 && now - last_enter < 5 * O2N_CALM_SECOND;
}

void o2n_calm_present(uint64_t tick);
void o2n_page_cache(uintptr_t cache, uint64_t want);
void o2n_collect_enter(uintptr_t engine);
void o2n_collect_try(uintptr_t engine, uint64_t full);
