#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Queue-local 3D slice scratch. Only the replay service touches this FIFO.
   The bound is for outstanding replacements, never lifetime growth. A batch
   shares one fence after the list that could still reference its old blocks.
   A recording that gets discarded can safely wait for the next submit too. */
#define O2N_QB_RETIRED 64u
#define O2N_QB_STEP 65536u

typedef struct {
    DkMemBlock mem;
    uint32_t size;
} O2nQueueBlock;

typedef struct {
    struct {
        DkMemBlock mem;
        DkFence fence;  /* meaningful only at the head of a submitted batch */
        uint32_t batch;
    } old[O2N_QB_RETIRED];
    uint32_t first, count, pending;
} O2nQueueRetire;

static inline void o2n_qb_collect(O2nQueueRetire *r, DkQueue queue)
{
    while (r->count > r->pending) {
        if (dkQueueIsInErrorState(queue) ||
            dkFenceWait(&r->old[r->first].fence, 0) != DkResult_Success) {
            return;
        }
        uint32_t n = r->old[r->first].batch;
        r->count -= n;
        while (n--) {
            dkMemBlockDestroy(r->old[r->first].mem);
            r->first = (r->first + 1) % O2N_QB_RETIRED;
        }
    }
}

/* Call after dkQueueSubmitCommands and before that queue's flush. A previous
   slice fence (or a timestamp that might be overwritten) is not sufficient. */
static inline void o2n_qb_submitted(O2nQueueRetire *r, DkQueue queue)
{
    if (r->pending && !dkQueueIsInErrorState(queue)) {
        uint32_t head = (r->first + r->count - r->pending) % O2N_QB_RETIRED;
        dkQueueSignalFence(queue, &r->old[head].fence, true);
        r->old[head].batch = r->pending;
        r->pending = 0;
    }
}

/* First allocation is exact. Subsequent growth targets 1.5x, with at most
   2 MiB extra, and falls back to exact if the optional headroom cannot fit. */
static inline bool o2n_qb_reserve(O2nQueueRetire *r, DkQueue queue, O2nQueueBlock *b,
                                  uint64_t bytes, bool *grown,
                                  DkMemBlock (*allocate)(uint32_t, bool))
{
    *grown = false;
    const uint32_t mask = O2N_QB_STEP - 1;
    if (!bytes || bytes > UINT32_MAX - mask) {
        return false;
    }
    if (bytes <= b->size) {
        return true;
    }
    o2n_qb_collect(r, queue);
    if (b->mem && r->count == O2N_QB_RETIRED) {
        return false; /* never wait on an unsubmitted list or a game event */
    }
    uint32_t exact = ((uint32_t)bytes + mask) & ~mask;
    uint32_t extra = b->size / 2;
    if (extra > (2u << 20)) {
        extra = 2u << 20;
    }
    uint64_t tier = ((uint64_t)b->size + extra + mask) & ~(uint64_t)mask;
    DkMemBlock mem = NULL;
    if (tier > exact && tier <= UINT32_MAX) {
        mem = allocate((uint32_t)tier, true);
    }
    if (!mem) {
        tier = exact;
        mem = allocate(exact, false);
    }
    if (!mem) {
        return false;
    }
    if (b->mem) {
        r->old[(r->first + r->count) % O2N_QB_RETIRED].mem = b->mem;
        r->count++;
        r->pending++;
    }
    b->mem = mem;
    b->size = (uint32_t)tier;
    *grown = true;
    return true;
}

/* Only after the queue and its command buffer have been torn down. */
static inline void o2n_qb_drain(O2nQueueRetire *r)
{
    while (r->count) {
        dkMemBlockDestroy(r->old[r->first].mem);
        r->first = (r->first + 1) % O2N_QB_RETIRED;
        r->count--;
    }
    r->pending = 0;
}
