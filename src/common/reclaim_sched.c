#include "o2n/reclaim_sched.h"
#include "o2n/giveback.h"
#include "o2n/reclaim.h"
#include "o2n/rpace.h"

O2nReclaimTier o2n_reclaim_sched_tier(uint64_t left, bool falling, bool urgent, bool failed)
{
    if (failed) {
        return O2N_SCHED_OOM;
    }
    if (urgent || falling || left < O2N_SCHED_CRITICAL) {
        return O2N_SCHED_URGENT;
    }
    if (left < (160ull << 20)) {
        return O2N_SCHED_TIGHT;
    }
    return left < O2N_SCHED_WATCH_BELOW ? O2N_SCHED_WATCH : O2N_SCHED_NORMAL;
}

bool o2n_reclaim_sched_due(O2nReclaimTier tier, bool prior, uint64_t elapsed_ns, uint64_t interval_ns)
{
    /* OOM retry backoff and demand work are handled before this gate. */
    if (tier == O2N_SCHED_URGENT && interval_ns > 100000000ull) {
        interval_ns = 100000000ull;
    }
    return tier == O2N_SCHED_OOM || !prior || elapsed_ns >= interval_ns;
}

bool o2n_reclaim_heap_scan_due(uint64_t left, uint64_t last_got, bool pressure,
                               uint64_t elapsed_ns)
{
    /* A discovery slice covers only a few chunks. Keep it shorter than a
       full zero-page pass, but let empty rounds rest while RAM is plentiful. */
    if (pressure || left < O2N_RPACE_LOW) {
        return true;
    }
    uint64_t every = left < O2N_RPACE_SHORT && last_got ? 50000000ull : 250000000ull;
    return elapsed_ns >= every;
}

uint8_t o2n_reclaim_sched_empty(uint8_t previous, bool adaptive, uint64_t got, uint64_t left)
{
    if (!adaptive || got || left >= O2N_GB_CHUNK) {
        return 0;
    }
    return previous < 4 ? previous + 1 : 4;
}

bool o2n_reclaim_sched_rescue(uint8_t empty, bool map, uint64_t left)
{
    return map && empty >= 4 && left < O2N_GB_CHUNK;
}

O2nReclaimPlan o2n_reclaim_sched_plan(O2nReclaimSched *state, O2nReclaimTier tier,
                                      unsigned ready, unsigned limit)
{
    static const unsigned limits[] = {48, 96, 192, 512, 1024};
    if ((unsigned)tier > O2N_SCHED_OOM) {
        return (O2nReclaimPlan){0};
    }
    if (limit > limits[tier]) {
        limit = limits[tier];
    }
    static const unsigned caps[][O2N_SCHED_COUNT] = {
        {2, 4, 32, 16, 1, 1},
        {4, 6, 64, 32, 1, 1},
        {8, 8, 128, 96, 1, 1},
        {32, 8, 384, 256, 1, 1},
        {64, 8, 512, 512, 1, 1},
    };
    static const O2nReclaimDomain normal[] = {
        O2N_SCHED_LAZY, O2N_SCHED_ZERO, O2N_SCHED_OWN, O2N_SCHED_GPU, O2N_SCHED_SPILL
    };
    static const O2nReclaimDomain pressure[] = {
        O2N_SCHED_ZERO, O2N_SCHED_LAZY, O2N_SCHED_GPU, O2N_SCHED_OWN, O2N_SCHED_SPILL
    };
    const O2nReclaimDomain *rank = tier >= O2N_SCHED_URGENT ? pressure : normal;
    O2nReclaimPlan p = {.tier = tier, .limit = limit};
    /* Rescue owns the same writer as spill. Demand and raw copies still win
       at dispatch. Reserve one turn per eligible domain before distributing
       the remainder. Under smaller caps the longest waiter moves forward. */
    if (ready & O2N_SCHED_BIT(O2N_SCHED_RESCUE)) {
        ready &= ~O2N_SCHED_BIT(O2N_SCHED_SPILL);
        p.order[p.count++] = O2N_SCHED_RESCUE;
    }
    unsigned first = p.count;
    for (unsigned i = 0; i < O2N_SCHED_COUNT - 1; i++) {
        O2nReclaimDomain d = rank[i];
        if (!(ready & O2N_SCHED_BIT(d))) {
            continue;
        }
        unsigned j = p.count++;
        while (j > first && state->wait[d] >= 3 && state->wait[d] > state->wait[p.order[j - 1]]) {
            p.order[j] = p.order[j - 1];
            j--;
        }
        p.order[j] = d;
    }
    for (unsigned i = 0; i < p.count && limit; i++, limit--) {
        p.budget[p.order[i]]++;
    }
    for (unsigned i = 0; i < p.count && limit; i++) {
        O2nReclaimDomain d = p.order[i];
        unsigned extra = caps[tier][d] - p.budget[d];
        if (extra > limit) {
            extra = limit;
        }
        p.budget[d] += extra;
        limit -= extra;
    }
    for (unsigned i = 0; i < O2N_SCHED_COUNT; i++) {
        if (!(ready & O2N_SCHED_BIT(i)) || p.budget[i] >= caps[tier][i] ||
            (p.budget[i] && p.limit <= p.count)) {
            state->wait[i] = 0;
        } else if (state->wait[i] < UINT8_MAX) {
            state->wait[i]++;
        }
    }
    return p;
}

bool o2n_reclaim_sched_take(O2nReclaimPlan *p, O2nReclaimDomain d)
{
    if ((unsigned)d >= O2N_SCHED_COUNT || !p->budget[d]) {
        return false;
    }
    p->budget[d]--;
    return true;
}

O2nRefaultAge o2n_refault_age(uint32_t age_ms)
{
    if (age_ms < 2000) return O2N_AGE_LT2;
    if (age_ms < 5000) return O2N_AGE_LT5;
    if (age_ms < 8000) return O2N_AGE_LT8;
    return age_ms < 30000 ? O2N_AGE_LT30 : O2N_AGE_30PLUS;
}

O2nHotDecision o2n_refault_guard(O2nRefaultAge age, uint32_t resident_ms,
                                  uint64_t left, bool failed)
{
    if (age > O2N_AGE_LT8 || resident_ms >= O2N_HOT_GUARD_MS) {
        return O2N_HOT_ALLOW;
    }
    /* A burst, a high profile watermark or a forecast alone never qualifies. */
    return resident_ms >= O2N_HOT_EMERGENCY_MS && (failed || left < O2N_SCHED_CRITICAL)
               ? O2N_HOT_BYPASS : O2N_HOT_HOLD;
}

bool o2n_reclaim_predict(uint64_t left, uint64_t drop, unsigned elapsed_ms)
{
    if (elapsed_ms < 50 || elapsed_ms >= 300 || !drop || left == UINT64_MAX) {
        return false;
    }
    /* Short, steep loading bursts can consume the watch margin well
       before the old 250 ms watermark extrapolation fires. Require a
       meaningful absolute drop as well as a high rate in the fast path. */
    uint64_t projected = drop > UINT64_MAX / 250 ? UINT64_MAX : drop * 250 / elapsed_ms;
    if (drop >= (32ull << 20) && projected >= (192ull << 20) &&
        (left <= O2N_SCHED_WATCH_BELOW ||
         projected >= (left - O2N_SCHED_WATCH_BELOW) / 9)) {
        /* At this rate a loading burst reaches the watch mark within
           approximately 2.25 s, even when the current sample looks calm. */
        return true;
    }
    if (left < O2N_SCHED_WATCH_BELOW && drop >= (16ull << 20) &&
        projected >= (48ull << 20) && left > (128ull << 20) &&
        projected >= (left - (128ull << 20) + 1) / 2) {
        return true;
    }
    return (left > (128ull << 20) && projected >= left - (128ull << 20)) ||
           (left < O2N_SCHED_WATCH_BELOW && projected >= (96ull << 20));
}
