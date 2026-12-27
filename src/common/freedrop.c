/* Large frees of lazy memory: see include/o2n/freedrop.h. Portable; runs on
   game threads (GAME_THREAD_OBJS: no libc, no SIMD). */
#include "o2n/freedrop.h"

#include "o2n/blockkeep.h"
#include "o2n/commit.h"
#include "o2n/freekeep.h"

O2nFreeDrop g_o2n_free_drop;
O2nBkPub g_o2n_bk_pub;

typedef uint64_t (*SizeOfFn)(const void *alloc, const void *p);

void o2n_free_drop(void *alloc, void *p)
{
    O2nFreeDrop *d = &g_o2n_free_drop;
    const uint64_t a = (uint64_t)(uintptr_t)p;
    if (!a || !o2n_commit_inside(d->give.commit, a)) {
        return;
    }
    const uint64_t n = ((SizeOfFn)(uintptr_t)d->size_of)(alloc, p);
    if (n < O2N_FREE_DROP_MIN || o2n_free_keep_take(&g_o2n_free_keep, a, n)) {
        return;
    }
    /* A GPU block kept over it (gpu_block_reuse) maps it still: the kernel
       would refuse to give it back, and the pool may come again. */
    if (o2n_bk_pub_overlap(&g_o2n_bk_pub, a, n)) {
        return;
    }
    o2n_free_give(&d->give, a + O2N_COMMIT_PAGE, a + n, n);
}
