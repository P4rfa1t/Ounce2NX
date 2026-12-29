/* Zero fills of lazy memory: see include/o2n/zerofill.h. A game-thread
   object: no libnx, no newlib, no FP registers. */
#include "o2n/zerofill.h"

#include "o2n/commit.h"

O2nZeroFill g_o2n_zero_fill;

static void fill(void *ctx, uint64_t addr, uint64_t size)
{
    (void)ctx;
    o2n_memset_fill((void *)(uintptr_t)addr, 0, (size_t)size);
}

void *o2n_zero_fill(void *dst, int c, size_t n)
{
    (void)c;
    uint64_t skipped = o2n_commit_zero_fill(&g_o2n_commit, (uintptr_t)dst, n, fill, NULL);
    if (skipped) {
        __atomic_fetch_add(&g_o2n_zero_fill.skipped, skipped, __ATOMIC_RELAXED);
    }
    return dst;
}
