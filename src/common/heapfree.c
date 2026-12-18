/* What the game's own heaps free. See o2n/heapfree.h. Portable; runs on game
   threads (GAME_THREAD_OBJS: no libc, no SIMD). */

#include "o2n/heapfree.h"

O2nHeapFree g_o2n_heap_free;

typedef uint64_t (*JoinFn)(void *heap, uint64_t block);

/* The address after the block whose header is at b. */
static uint64_t block_end(uint64_t b)
{
    const O2nHeapBlock *h = (const O2nHeapBlock *)(uintptr_t)b;
    return b + sizeof(*h) + h->skipped + h->size;
}

#define LEVEL_BITS 3u
#define LEVEL_MAX ((1u << LEVEL_BITS) - 1)
#define AGE_MASK (0xFFFFu >> LEVEL_BITS)

bool o2n_heap_free_due(uint16_t *stamp, uint32_t now)
{
    const uint32_t s = __atomic_load_n(stamp, __ATOMIC_RELAXED);
    const uint32_t age = (now - (s >> LEVEL_BITS)) & AGE_MASK;
    uint32_t level = s & LEVEL_MAX, wait = 1u << level;
    if (s && age < wait) {
        return false;
    }
    if (s && age < 2 * wait) {
        level += level < LEVEL_MAX;
    } else {
        level -= level > 0;
    }
    uint32_t next = (now & AGE_MASK) << LEVEL_BITS | level;
    /* 0 is for never: the next longer wait instead. */
    next = next ? next : 1u;
    __atomic_store_n(stamp, (uint16_t)next, __ATOMIC_RELAXED);
    return true;
}

typedef struct {
    uint16_t *stamp;
    uint32_t now;
    bool all;
} Due;

static bool due(void *ctx, uint64_t idx)
{
    const Due *d = ctx;
    return o2n_heap_free_due(&d->stamp[idx], d->now) || d->all;
}

void o2n_free_give(O2nFreeGive *g, uint64_t lo, uint64_t hi, uint64_t size)
{
    O2nCommit *c = g->commit;
    if (lo >= hi || !o2n_commit_inside(c, lo) || !g->may_svc()) {
        return;
    }
    const uint64_t t0 = g->ticks();
    Due d = {g->stamp, (uint32_t)(t0 >> O2N_HEAP_FREE_TIME), false};
    d.all = size >= O2N_HEAP_FREE_ALL && o2n_heap_free_due(&g->last, d.now);
    O2nCommitDrops n;
    o2n_commit_drop_range(c, lo, hi - lo, g->unmap, due, &d, &n);
    __atomic_fetch_add(&g->kept, n.kept, __ATOMIC_RELAXED);
    __atomic_fetch_add(&g->refused, n.refused, __ATOMIC_RELAXED);
    if (!n.dropped) {
        return;
    }
    const uint64_t dt = g->ticks() - t0;
    g->freed(size, n.dropped, dt);
    __atomic_fetch_add(&g->frees, 1, __ATOMIC_RELAXED);
    __atomic_fetch_add(&g->dropped, n.dropped, __ATOMIC_RELAXED);
    __atomic_fetch_add(&g->spent, dt, __ATOMIC_RELAXED);
    uint64_t m = __atomic_load_n(&g->longest, __ATOMIC_RELAXED);
    while (dt > m && !__atomic_compare_exchange_n(&g->longest, &m, dt, true, __ATOMIC_RELAXED,
                                                  __ATOMIC_RELAXED)) {
    }
}

/* The block [block, end) was freed and is part of the free block at all. */
static void give_back(O2nFreeGive *g, uint64_t block, uint64_t end, uint64_t all)
{
    const uint64_t chunk = 1ULL << g->commit->shift;
    /* The chunks it was in: the others of the free block were given back when
       they were freed, or left then. */
    uint64_t lo = block & ~(chunk - 1), hi = (end + chunk - 1) & ~(chunk - 1);
    const uint64_t from = all + sizeof(O2nHeapBlock), to = block_end(all);
    lo = lo > from ? lo : (from + chunk - 1) & ~(chunk - 1);
    hi = hi < to ? hi : to & ~(chunk - 1);
    o2n_free_give(g, lo, hi, end - block);
}

uint64_t o2n_heap_free_entry(void *heap, uint64_t block)
{
    O2nHeapFree *h = &g_o2n_heap_free;
    const uint64_t end = block_end(block); /* read before the block may be joined to another */
    const uint64_t all = ((JoinFn)(uintptr_t)h->body)(heap, block);
    if (__atomic_load_n(&h->on, __ATOMIC_ACQUIRE)) {
        give_back(&h->give, block, end, all);
    }
    return all;
}
