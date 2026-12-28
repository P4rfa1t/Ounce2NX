#pragma once

#include "o2n/commit.h"
#include "o2n/commit_boot.h"
#include <stdbool.h>
#include <stdint.h>

/* Supervisor only. A full queue falls back to the ordinary lap. Entries
   are hints, never permission to reclaim a possibly reused chunk. */
#define O2N_REVIEW_CAP 512u
typedef struct {
    uint32_t read, write;
    struct {
        uint32_t index, sampled_ms;
    } items[O2N_REVIEW_CAP];
} O2nReview;

static inline void o2n_review_add(O2nReview *q, uint32_t idx, uint32_t ms)
{
    if (q->write - q->read < O2N_REVIEW_CAP) {
        unsigned at = q->write++ % O2N_REVIEW_CAP;
        q->items[at].index = idx;
        q->items[at].sampled_ms = ms;
    }
}

static inline bool o2n_review_due(O2nReview *q, uint32_t ms, uint64_t *idx)
{
    unsigned at = q->read % O2N_REVIEW_CAP;
    if (q->read == q->write || ms - q->items[at].sampled_ms < 250u) {
        return false;
    }
    *idx = q->items[at].index;
    q->read++;
    return true;
}

/* Direct heap only. Keep four separately releasable chunks in the tail
   excluded from store_alloc. The caller serializes map/unmap and updates
   held only after the corresponding SVC succeeds. */
#define O2N_RESTORE_SLOTS 4u
static inline bool o2n_restore_refill(unsigned held, uint64_t free_bytes, bool urgent)
{
    return !urgent && held < O2N_RESTORE_SLOTS && free_bytes >= (32ull << 20);
}

static inline bool o2n_restore_take(unsigned held, uint32_t rc)
{
    return held && o2n_commit_rc_waits(rc);
}

/* Store allocations are charged before any rollback. A failed unmap
   quarantines the run until process exit: keep both its bits and charge.
   Reserve pages have a permanent mapping, but only active copies count. */
static inline bool o2n_store_release(uint64_t *bits, uint64_t *charged, uint64_t *quarantined,
                                     uint64_t store, uint32_t reserve, uint32_t p, uint32_t n)
{
    if (p < reserve && o2n_commit_svc_unmap(store + (uint64_t)p * 4096, (uint64_t)n * 4096)) {
        __atomic_add_fetch(quarantined, n, __ATOMIC_RELAXED);
        return false;
    }
    for (uint32_t k = 0; k < n; k++) {
        __atomic_fetch_and(&bits[(p + k) / 64], ~(1ull << ((p + k) % 64)), __ATOMIC_ACQ_REL);
    }
    __atomic_sub_fetch(charged, n, __ATOMIC_RELAXED);
    return true;
}
