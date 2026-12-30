/*
 * gpu_block_reuse (src/runtime/nvn_dk.c): the GPU memory blocks of a
 * finalized pool are kept, and a pool made again over the same memory with
 * the same flags gets them back instead of new ones. SDL's NVN backend makes
 * its command buffer's pools again for every frame, and a texture's pool for
 * each texture, at the few addresses its allocator hands out: in a battle of
 * Mewgenics 8 pools a frame, each block about 1 ms of the GPU driver's work
 * to make and to destroy while the game waits.
 *
 * The list itself: exact matches, overlaps, the oldest entry. The runtime
 * keeps it on the service thread and publishes the ranges for the gate and
 * the memory reclaim. Portable: tested on the host.
 */
#ifndef O2N_BLOCKKEEP_H
#define O2N_BLOCKKEEP_H

#include <stdbool.h>
#include <stdint.h>

/* Only the lazy heap participates in the kept-block SVC protocol.
   Test both ends against a single snapshot, including during shrink. */
static inline bool o2n_bk_in_heap(uint64_t base, uint64_t limit, uint64_t addr, uint64_t size)
{
    return addr >= base && size && size <= limit && addr - base <= limit - size;
}

/* SDL's small buffer pools (4 KiB and up) fill the slots long before the
   byte cap (nvn_dk.c BK_CAP) is reached. */
#define O2N_BK_MAX 128u

typedef struct {
    uint64_t addr, size; /* the CPU memory the block maps */
    uint64_t gpu;
    uint64_t stamp; /* when it was kept: the oldest goes first */
    void *mb;       /* the block (DkMemBlock) */
    uint32_t flags; /* the block's deko3d flags */
    uint32_t used;
} O2nBkEntry;

typedef struct {
    O2nBkEntry e[O2N_BK_MAX];
    uint32_t n;     /* entries used */
    uint64_t bytes; /* bytes kept */
    uint64_t stamp; /* the next stamp */
} O2nBlockKeep;

/* The entry kept over exactly [addr, addr + size) with these flags, or -1. */
static inline int o2n_bk_find(const O2nBlockKeep *k, uint64_t addr, uint64_t size,
                              uint32_t flags)
{
    for (uint32_t i = 0; i < O2N_BK_MAX && k->n; i++) {
        const O2nBkEntry *e = &k->e[i];
        if (e->used && e->addr == addr && e->size == size && e->flags == flags) {
            return (int)i;
        }
    }
    return -1;
}

/* The first entry from index `from` on that overlaps [addr, addr + size), or
   -1. */
static inline int o2n_bk_overlap(const O2nBlockKeep *k, uint64_t addr, uint64_t size,
                                 uint32_t from)
{
    for (uint32_t i = from; i < O2N_BK_MAX && k->n; i++) {
        const O2nBkEntry *e = &k->e[i];
        if (e->used && addr < e->addr + e->size && e->addr < addr + size) {
            return (int)i;
        }
    }
    return -1;
}

/* The entry kept longest, or -1 when there is none. */
static inline int o2n_bk_oldest(const O2nBlockKeep *k)
{
    int best = -1;
    for (uint32_t i = 0; i < O2N_BK_MAX && k->n; i++) {
        if (k->e[i].used && (best < 0 || k->e[i].stamp < k->e[best].stamp)) {
            best = (int)i;
        }
    }
    return best;
}

/* Whether a block of `size` bytes may join without going over `cap` bytes
   or O2N_BK_MAX blocks (the caller lets the oldest go until it may). */
static inline bool o2n_bk_room(const O2nBlockKeep *k, uint64_t size, uint64_t cap)
{
    return k->n < O2N_BK_MAX && k->bytes + size <= cap;
}

/* Adds a block: its index, or -1 with no free entry. */
static inline int o2n_bk_add(O2nBlockKeep *k, uint64_t addr, uint64_t size, uint32_t flags,
                             void *mb, uint64_t gpu)
{
    for (uint32_t i = 0; i < O2N_BK_MAX; i++) {
        O2nBkEntry *e = &k->e[i];
        if (!e->used) {
            e->addr = addr;
            e->size = size;
            e->flags = flags;
            e->mb = mb;
            e->gpu = gpu;
            e->stamp = ++k->stamp;
            e->used = 1;
            k->n++;
            k->bytes += size;
            return (int)i;
        }
    }
    return -1;
}

static inline void o2n_bk_remove(O2nBlockKeep *k, int i)
{
    if (i < 0 || (uint32_t)i >= O2N_BK_MAX || !k->e[i].used) {
        return;
    }
    k->e[i].used = 0;
    k->n--;
    k->bytes -= k->e[i].size;
}

/* The kept ranges as other threads read them (the gate, the memory reclaim,
   the large-free drop): one writer; a sequence count, odd while it writes.
   The readers need no libc and no FP registers (game-thread objects). */
typedef struct {
    uint32_t seq, n;
    uint64_t lo[O2N_BK_MAX], hi[O2N_BK_MAX];
} O2nBkPub;

extern O2nBkPub g_o2n_bk_pub; /* src/common/freedrop.c */

static inline void o2n_bk_publish(O2nBkPub *p, const O2nBlockKeep *k)
{
    const uint32_t s = p->seq;
    __atomic_store_n(&p->seq, s + 1u, __ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    uint32_t n = 0;
    for (uint32_t i = 0; i < O2N_BK_MAX; i++) {
        if (k->e[i].used) {
            __atomic_store_n(&p->lo[n], k->e[i].addr, __ATOMIC_RELAXED);
            __atomic_store_n(&p->hi[n], k->e[i].addr + k->e[i].size, __ATOMIC_RELAXED);
            n++;
        }
    }
    __atomic_store_n(&p->n, n, __ATOMIC_RELAXED);
    __atomic_store_n(&p->seq, s + 2u, __ATOMIC_RELEASE);
}

/* A whole copy of the ranges: their count, or -1 while the writer is in the
   middle of a write (try again). */
static inline int o2n_bk_pub_read(const O2nBkPub *p, uint64_t *lo, uint64_t *hi)
{
    const uint32_t s = __atomic_load_n(&p->seq, __ATOMIC_ACQUIRE);
    if (s & 1u) {
        return -1;
    }
    uint32_t n = __atomic_load_n(&p->n, __ATOMIC_RELAXED);
    n = n < O2N_BK_MAX ? n : O2N_BK_MAX;
    for (uint32_t i = 0; i < n; i++) {
        lo[i] = __atomic_load_n(&p->lo[i], __ATOMIC_RELAXED);
        hi[i] = __atomic_load_n(&p->hi[i], __ATOMIC_RELAXED);
    }
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    return __atomic_load_n(&p->seq, __ATOMIC_RELAXED) == s ? (int)n : -1;
}

/* Whether a kept range overlaps [addr, addr + size). A read the writer
   keeps interrupting counts as one: the callers then only leave the memory
   as it is, or ask for a drop that finds nothing. */
static inline bool o2n_bk_pub_overlap(const O2nBkPub *p, uint64_t addr, uint64_t size)
{
    if (!size || !__atomic_load_n(&p->n, __ATOMIC_ACQUIRE)) {
        return false; /* a pool's blocks are published before its finalize returns */
    }
    for (uint32_t t = 0; t < 8; t++) {
        const uint32_t s = __atomic_load_n(&p->seq, __ATOMIC_ACQUIRE);
        if (s & 1u) {
            continue;
        }
        uint32_t n = __atomic_load_n(&p->n, __ATOMIC_RELAXED);
        n = n < O2N_BK_MAX ? n : O2N_BK_MAX;
        bool hit = false;
        for (uint32_t i = 0; i < n && !hit; i++) {
            hit = addr < __atomic_load_n(&p->hi[i], __ATOMIC_RELAXED) &&
                  __atomic_load_n(&p->lo[i], __ATOMIC_RELAXED) < addr + size;
        }
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (__atomic_load_n(&p->seq, __ATOMIC_RELAXED) == s) {
            return hit;
        }
    }
    return true;
}

#endif
