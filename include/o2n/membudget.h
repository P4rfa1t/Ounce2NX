#pragma once

#include <stdint.h>

/* Leave initial heap sizing alone. All quantities below are bytes. */
#define O2N_BUDGET_FROM (256ull << 20)

typedef struct {
    uint64_t queries_id7, queries_id22;
    uint64_t active_clamps, shadow_clamps, active_zero;
    uint64_t min_free; /* Initialize to UINT64_MAX before starting game threads. */
} O2nBudgetStats;

/* Both GetInfo pairs (6/7 and 21/22) expose total and used. Limit the
   difference without changing the total or the right to map more memory. */
static inline uint64_t o2n_budget_used(uint64_t total, uint64_t used, uint64_t mapped,
                                       uint64_t budget)
{
    if (!budget || mapped < O2N_BUDGET_FROM || used >= total) {
        return used;
    }
    uint64_t left = budget > mapped ? budget - mapped : 0;
    return total - used > left ? total - left : used;
}

/* Compare each threshold independently with the original answer. The minimum
   follows the shadow when configured, otherwise the game-visible answer. */
static inline uint64_t o2n_budget_query(O2nBudgetStats *s, uint32_t id, uint64_t total,
                                        uint64_t used, uint64_t mapped, uint64_t budget,
                                        uint64_t shadow)
{
    if (mapped < O2N_BUDGET_FROM || (id != 7 && id != 22)) {
        return used;
    }
    uint64_t answer = o2n_budget_used(total, used, mapped, budget);
    uint64_t trial = shadow ? o2n_budget_used(total, used, mapped, shadow) : answer;
    if (answer != used) {
        __atomic_add_fetch(&s->active_clamps, 1, __ATOMIC_RELAXED);
        if (answer == total) {
            __atomic_add_fetch(&s->active_zero, 1, __ATOMIC_RELAXED);
        }
    }
    if (shadow && trial != used) {
        __atomic_add_fetch(&s->shadow_clamps, 1, __ATOMIC_RELAXED);
    }
    uint64_t left = total > trial ? total - trial : 0;
    uint64_t min = __atomic_load_n(&s->min_free, __ATOMIC_RELAXED);
    while (left < min && !__atomic_compare_exchange_n(&s->min_free, &min, left, 1,
                                                       __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
        /* Another query lowered the minimum. Retry only if ours is smaller. */
    }
    __atomic_add_fetch(id == 7 ? &s->queries_id7 : &s->queries_id22, 1, __ATOMIC_RELAXED);
    return answer;
}
