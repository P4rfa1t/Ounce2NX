#pragma once

#include <stdbool.h>
#include <stdint.h>

/* Serialized by the GPU burst try-lock. Times are monotonic milliseconds.
   The last four adjacent deficits predict demand even without a caller hint. */
typedef struct {
    uint64_t recent[4], last_ms, futile_until, free_after;
    uint32_t frame, next, count;
    bool retried;
} O2nReclaimBurst;

static inline uint64_t o2n_reclaim_burst_goal(O2nReclaimBurst *b, uint64_t need, uint64_t hint,
                                               uint32_t frame, uint64_t ms, uint64_t available,
                                               bool final_retry)
{
    const uint64_t cap = 24ull << 20, cushion = 4ull << 20;
    if (frame != b->frame || ms - b->last_ms >= 200) {
        b->count = b->next = 0;
        b->futile_until = 0;
    }
    b->frame = frame;
    b->last_ms = ms;
    if (!final_retry) {
        b->recent[b->next++ % 4] = need < cap ? need : cap;
        if (b->count < 4) {
            b->count++;
        }
    }
    if (ms >= b->futile_until || available > b->free_after) {
        b->futile_until = 0;
        b->retried = false;
    } else if (!final_retry || !need || b->retried) {
        return 0;
    }
    uint64_t estimate = 0;
    for (unsigned i = 0; i < b->count; i++) {
        estimate += b->recent[i];
    }
    estimate = estimate < hint ? hint : estimate;
    estimate = estimate < need ? need : estimate;
    return estimate >= cap - cushion ? cap : estimate + cushion;
}

static inline void o2n_reclaim_burst_finish(O2nReclaimBurst *b, uint64_t got,
                                            uint64_t ms, uint64_t available)
{
    b->last_ms = ms;
    if (got) {
        b->futile_until = 0;
    } else if (b->futile_until) {
        b->retried = true; /* A final retry never extends the original window. */
    } else {
        b->futile_until = ms + 200;
        b->free_after = available;
        b->retried = false;
    }
}
