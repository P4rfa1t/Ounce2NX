/*
 * The memory blocks over parts of a game's memory pool, and the index that
 * finds the one a buffer or texture lies in (src/runtime/nvn.c slot_range_addr,
 * nvn_dk.c range_get).
 *
 * The game's pools are larger than a Switch 1 has memory (3.5 GB, for one),
 * and the GPU needs memory behind every byte it maps, so only the 2 MiB
 * windows that textures, buffers and descriptor pools use get mapped. Blocks
 * overlap: a buffer that reaches over the end of the block it starts in gets
 * a new block over all of its windows, and the older one stays until the pool
 * goes.
 *
 * Games ask for a buffer's address for every draw. The index answers that
 * without a call to the service thread, so it has to know every range that a
 * block covers. It keeps two blocks per window: the largest, and the one that
 * reaches furthest. Blocks begin where a window begins, so a range that some
 * block covers lies in the furthest one of the window it starts in.
 *
 * The service thread writes the index; any thread reads it. Portable: tested
 * on the host.
 */
#ifndef O2N_RANGEWIN_H
#define O2N_RANGEWIN_H

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>

#define NVN_RANGE_SHIFT 21 /* 2 MiB */

struct tag_DkMemBlock;
struct NvnXImg;

/* One block (service thread makes it; game threads read it through the index
   once published). lo and hi are pool offsets, multiples of the window or the
   pool's end. */
typedef struct NvnRange {
    uint64_t lo, hi;
    struct tag_DkMemBlock *mb;
    uint64_t gpu;
    bool image; /* has deko3d's image mappings (textures can use it) */
    struct NvnXImg *ximg; /* else image mappings of the runtime's own, at the first texture */
    struct NvnRange *next;
} NvnRange;

/* Windows of a pool of size bytes. */
static inline uint32_t o2n_rangewin_count(uint64_t size)
{
    return (uint32_t)((size + (1ull << NVN_RANGE_SHIFT) - 1) >> NVN_RANGE_SHIFT);
}

/* An empty index over n windows: [0, n) the largest block of each, [n, 2n)
   the one that reaches furthest. free() gives it back. */
static inline NvnRange **o2n_rangewin_new(uint32_t n)
{
    return (NvnRange **)calloc((size_t)n * 2u, sizeof(NvnRange *));
}

/* Puts block e in. Returns the bytes of the windows no block covered before
   (size: the pool's). */
static inline uint64_t o2n_rangewin_add(NvnRange **win, uint32_t n, uint64_t size, NvnRange *e)
{
    uint64_t fresh = 0;
    for (uint64_t w = e->lo >> NVN_RANGE_SHIFT; w < n && w << NVN_RANGE_SHIFT < e->hi; w++) {
        const NvnRange *big = win[w], *far = win[n + w];
        if (!big) {
            uint64_t end = (w + 1) << NVN_RANGE_SHIFT;
            fresh += (end < size ? end : size) - (w << NVN_RANGE_SHIFT);
        }
        if (!big || big->hi - big->lo < e->hi - e->lo) {
            __atomic_store_n(&win[w], e, __ATOMIC_RELEASE);
        }
        if (!far || far->hi < e->hi) {
            __atomic_store_n(&win[n + w], e, __ATOMIC_RELEASE);
        }
    }
    return fresh;
}

/* A block that covers [off, off + size), NULL only if none does (or, on
   another thread than the writer's, none was seen yet). No acquire: an entry
   is read through its own address. */
static inline NvnRange *o2n_rangewin_find(NvnRange *const *win, uint32_t n, uint64_t off,
                                          uint64_t size)
{
    uint64_t w = off >> NVN_RANGE_SHIFT;
    if (!win || w >= n) {
        return NULL;
    }
    NvnRange *e = __atomic_load_n(&win[w], __ATOMIC_RELAXED);
    if (e && off + size <= e->hi) {
        return e;
    }
    e = __atomic_load_n(&win[n + w], __ATOMIC_RELAXED);
    return e && off + size <= e->hi ? e : NULL;
}

#endif
