#pragma once

#include <stdbool.h>
#include <stdint.h>

#define O2N_SCHED_WATCH_BELOW (512ull << 20)
#define O2N_SCHED_CRITICAL (64ull << 20)
#define O2N_HOT_GUARD_MS 60000u
#define O2N_HOT_EMERGENCY_MS 2000u
#define O2N_COLD_LOW (384ull << 20)
#define O2N_COLD_FREE (768ull << 20)

/* The pause worker publishes the completed prefix one handle at a time.
   Cancellation transfers only the published prefix to the caller. */
#define O2N_PAUSE_CANCELLED (1u << 31)
#define O2N_PAUSE_DONE (1u << 30)
#define O2N_PAUSE_CLEANED (1u << 29)
#define O2N_PAUSE_COUNT_MASK (O2N_PAUSE_CLEANED - 1)

static inline bool o2n_reclaim_pause_publish(uint32_t *state, uint32_t previous)
{
    return !(previous & ~O2N_PAUSE_COUNT_MASK) &&
           __atomic_compare_exchange_n(state, &previous, previous + 1, false,
                                       __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}

static inline bool o2n_reclaim_pause_cancel(uint32_t *state, uint32_t *previous)
{
    return !(*previous & O2N_PAUSE_DONE) &&
           __atomic_compare_exchange_n(state, previous, *previous | O2N_PAUSE_CANCELLED, false,
                                       __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}

typedef enum {
    O2N_SCHED_NORMAL, O2N_SCHED_WATCH, O2N_SCHED_TIGHT, O2N_SCHED_URGENT, O2N_SCHED_OOM
} O2nReclaimTier;

static inline uint64_t o2n_reclaim_pack_pause_ns(O2nReclaimTier tier, bool loading)
{
    return loading || tier >= O2N_SCHED_URGENT ? 8000000ull : 4000000ull;
}

static inline bool o2n_reclaim_sparse_first(O2nReclaimTier tier, uint64_t left, uint64_t urgent)
{
    return left < O2N_COLD_FREE &&
           (tier >= O2N_SCHED_WATCH || left < urgent || left < O2N_COLD_LOW);
}

static inline bool o2n_reclaim_idle_allowed(O2nReclaimTier tier, uint64_t left, uint64_t urgent)
{
    return tier == O2N_SCHED_NORMAL && left >= O2N_SCHED_WATCH_BELOW && left >= urgent;
}

/* SD service can poll every 5 ms. Pace discovery separately from demand,
   cleanup and the pressure passes, even with a high profile watermark. */
static inline bool o2n_reclaim_watch_scan(O2nReclaimTier tier, uint64_t left,
                                          uint64_t urgent, bool busy)
{
    return tier == O2N_SCHED_WATCH && left >= urgent && !busy;
}

static inline bool o2n_reclaim_heap_due(bool watch, uint64_t elapsed_ns)
{
    return !watch || elapsed_ns >= 50000000ull;
}

typedef enum {
    O2N_SCHED_ZERO, O2N_SCHED_LAZY, O2N_SCHED_OWN, O2N_SCHED_GPU,
    O2N_SCHED_SPILL, O2N_SCHED_RESCUE, O2N_SCHED_COUNT
} O2nReclaimDomain;

#define O2N_SCHED_BIT(d) (1u << (d))
#define O2N_SCHED_PACK (O2N_SCHED_BIT(O2N_SCHED_OWN) | O2N_SCHED_BIT(O2N_SCHED_GPU))

typedef struct {
    uint8_t wait[O2N_SCHED_COUNT];
} O2nReclaimSched;

/* A unit admits one zero pause, lazy attempt, physical save or asynchronous
   write batch. Existing wall-clock, byte, safety and admission limits win. */
typedef struct {
    O2nReclaimTier tier;
    O2nReclaimDomain order[O2N_SCHED_COUNT];
    unsigned count, limit, budget[O2N_SCHED_COUNT];
} O2nReclaimPlan;

O2nReclaimTier o2n_reclaim_sched_tier(uint64_t left, bool falling, bool urgent, bool failed);
bool o2n_reclaim_sched_due(O2nReclaimTier tier, bool prior, uint64_t elapsed_ns, uint64_t interval_ns);
O2nReclaimPlan o2n_reclaim_sched_plan(O2nReclaimSched *state, O2nReclaimTier tier,
                                      unsigned ready, unsigned limit);
bool o2n_reclaim_sched_take(O2nReclaimPlan *p, O2nReclaimDomain domain);
uint8_t o2n_reclaim_sched_empty(uint8_t previous, bool adaptive, uint64_t got, uint64_t left);
bool o2n_reclaim_sched_rescue(uint8_t empty, bool map, uint64_t left);

typedef enum {
    O2N_AGE_LT2, O2N_AGE_LT5, O2N_AGE_LT8, O2N_AGE_LT30, O2N_AGE_30PLUS, O2N_AGE_COUNT
} O2nRefaultAge;

typedef enum {
    O2N_HOT_ALLOW, O2N_HOT_HOLD, O2N_HOT_BYPASS
} O2nHotDecision;

O2nRefaultAge o2n_refault_age(uint32_t age_ms);
O2nHotDecision o2n_refault_guard(O2nRefaultAge age, uint32_t resident_ms,
                                  uint64_t left, bool failed);
bool o2n_reclaim_predict(uint64_t left, uint64_t drop, unsigned elapsed_ms);

/* Runtime lazy discovery and refault polling share the supervisor's guard.
   Both run under the reclaim busy token. */
bool o2n_reclaim_lazy_held(uint64_t idx, uint64_t left);
void o2n_lzram_clear_refault_skip(uint64_t idx);
