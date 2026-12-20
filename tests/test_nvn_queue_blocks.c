/* gcc -std=c11 -Wall -Wextra -Werror -Isrc/runtime tests/test_nvn_queue_blocks.c */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

typedef struct TestBlock { bool alive; } *DkMemBlock;
typedef struct TestQueue { unsigned sent, done; bool failed; } *DkQueue;
typedef struct { DkQueue owner; unsigned seq; } DkFence;
enum { DkResult_Success, DkResult_Timeout, DkResult_Error };
static bool no_slack, no_memory, wait_error;
static unsigned made, freed, attempts, speculative, polls;
static struct TestBlock arena[2048];

static DkMemBlock allocate(uint32_t bytes, bool extra)
{
    assert(bytes && !(bytes % 65536));
    attempts++;
    speculative += extra;
    if (no_memory || (extra && no_slack)) {
        return NULL;
    }
    assert(made < sizeof(arena) / sizeof(*arena));
    DkMemBlock block = &arena[made++];
    block->alive = true;
    return block;
}

static void dkMemBlockDestroy(DkMemBlock b)
{
    assert(b->alive);
    b->alive = false;
    freed++;
}

static bool dkQueueIsInErrorState(DkQueue q) { return q->failed; }
static void dkQueueSignalFence(DkQueue q, DkFence *f, bool flush)
{
    assert(flush && !q->failed);
    *f = (DkFence){q, ++q->sent};
}

static int dkFenceWait(DkFence *f, int64_t timeout)
{
    assert(f->owner && f->seq && !timeout);
    polls++;
    if (wait_error) {
        return DkResult_Error;
    }
    return f->seq <= f->owner->done ? DkResult_Success : DkResult_Timeout;
}

#include "nvn_queue_blocks.h"

int main(void)
{
    O2nQueueRetire r = {0};
    O2nQueueBlock b[4] = {0};
    struct TestQueue queue = {0};
    DkQueue q = &queue;
    bool grown;
    for (unsigned i = 1; i <= 10; i++) {
        assert(o2n_qb_reserve(&r, q, b, i * O2N_QB_STEP, &grown, allocate));
        assert(b[0].size >= i * O2N_QB_STEP);
    }
    assert(made < 10 && r.pending == made - 1 && !freed && !polls);
    printf("10 increasing sizes: %u allocations, %u pending\n", made, r.pending);
    unsigned first_batch = r.pending;
    o2n_qb_submitted(&r, q);
    assert(q->sent == 1 && !r.pending);
    o2n_qb_collect(&r, q);
    assert(!freed);
    no_slack = true;
    unsigned old_attempts = attempts;
    assert(o2n_qb_reserve(&r, q, b, b[0].size + 1, &grown, allocate));
    assert(grown && attempts == old_attempts + 2 && speculative);
    q->done = 1;
    wait_error = true;
    o2n_qb_collect(&r, q);
    assert(!freed);
    wait_error = false;
    o2n_qb_collect(&r, q);
    assert(freed == first_batch && r.count == 1 && r.pending == 1);
    o2n_qb_submitted(&r, q);
    /* Keep the second batch in flight. Repeated growth in a single list
       must not evict an older unfenced block, even on FIFO wrap. */
    for (unsigned i = 0; r.count < O2N_QB_RETIRED; i++) {
        O2nQueueBlock *v = &b[i % 4];
        assert(o2n_qb_reserve(&r, q, v, v->size + 1, &grown, allocate) && grown);
    }
    DkMemBlock keep = b[0].mem;
    assert(!o2n_qb_reserve(&r, q, b, b[0].size + 1, &grown, allocate));
    assert(!grown && b[0].mem == keep && keep->alive);
    assert(o2n_qb_reserve(&r, q, b, 1, &grown, allocate) && !grown);
    q->done = 2;
    assert(o2n_qb_reserve(&r, q, b, b[0].size + 1, &grown, allocate));
    assert(r.count == r.pending && keep->alive);
    o2n_qb_submitted(&r, q);
    q->done = q->sent;
    q->failed = true;
    o2n_qb_collect(&r, q);
    assert(keep->alive);
    q->failed = false;
    o2n_qb_collect(&r, q);
    assert(!keep->alive && !r.count && made - freed == 4);
    for (unsigned i = 0; i < 512; i++) {
        assert(o2n_qb_reserve(&r, q, b, b[0].size + 1, &grown, allocate));
        o2n_qb_submitted(&r, q);
        q->done = q->sent;
    }
    o2n_qb_collect(&r, q);
    assert(!r.count && made - freed == 4);
    /* Finishing a different queue must not release either batch here. */
    struct TestQueue other = {0};
    O2nQueueRetire second = {0};
    O2nQueueBlock scratch = {0};
    for (unsigned i = 0; i < 3; i++) {
        assert(o2n_qb_reserve(&second, &other, &scratch, scratch.size + 1, &grown, allocate));
        o2n_qb_submitted(&second, &other);
        o2n_qb_submitted(&second, &other);
        assert(other.sent == i);
    }
    o2n_qb_collect(&r, q);
    assert(second.count == 2 && made - freed == 7);
    other.done = 1;
    o2n_qb_collect(&second, &other);
    assert(second.count == 1 && made - freed == 6);
    other.done = 2;
    o2n_qb_collect(&second, &other);
    assert(!second.count && scratch.mem->alive);
    dkMemBlockDestroy(scratch.mem);
    old_attempts = attempts;
    assert(!o2n_qb_reserve(&r, q, b, UINT64_MAX, &grown, allocate));
    assert(!o2n_qb_reserve(&r, q, b, UINT32_MAX, &grown, allocate));
    assert(!o2n_qb_reserve(&r, q, b, 0, &grown, allocate) && old_attempts == attempts);
    keep = b[0].mem;
    no_memory = true;
    assert(!o2n_qb_reserve(&r, q, b, b[0].size + 1, &grown, allocate));
    assert(!grown && b[0].mem == keep && keep->alive && !r.count);
    no_memory = false;
    assert(o2n_qb_reserve(&r, q, b, UINT32_MAX - 65535u, &grown, allocate));
    o2n_qb_drain(&r);
    for (unsigned i = 0; i < 4; i++) {
        dkMemBlockDestroy(b[i].mem);
    }
    assert(!r.count && !r.pending && made == freed);
    printf("queue scratch growth, rollback, batch fences, wrap and close: %u/%u freed\n", freed, made);
}
