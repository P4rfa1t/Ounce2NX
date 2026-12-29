/*
 * o2n-local: cold pools. The parts of a memory pool its textures lie in, as
 * runs of whole GPU pages (64 KiB, counted from the pool's start), so that
 * just those are mapped for the GPU when a command uses them and taken out
 * again when nothing has for a while (nvn_cold.inc). Memory the GPU does not
 * map can be kept compressed (o2n/zram.h).
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "o2n/nvn_abi.h"
#include "o2n/nvn_fmt.h"

#define O2N_COLD_PAGE 0x10000ull
#define O2N_COLD_POOL_MIN (256ull << 10)
#define O2N_COLD_RETRY_NS 250000000ull

/* One pool can appear in many texture bindings and idle queue entries.
   Deadlines use the caller's clock, with the interval supplied in ticks. */
typedef struct {
    uint64_t until;
    uint32_t error;
    uint8_t shift;
    bool idle_failed;
} O2nColdRetry;

/* Give a short first-use failure one more chance before backing off.
   The caller releases its pin before yielding to the physical owner. */
static inline bool o2n_cold_retry_now(bool idle, bool stale, bool transient,
                                      unsigned attempt, uint64_t elapsed_ns)
{
    return !idle && !stale && transient && !attempt && elapsed_ns < 3000000;
}

static inline bool o2n_cold_retry_due(const O2nColdRetry *retry, uint64_t now, bool idle)
{
    return now >= retry->until && !(idle && retry->idle_failed);
}

void o2n_cold_retry_result(O2nColdRetry *retry, uint64_t now, uint64_t interval,
                           uint32_t error, bool pressure, bool idle);

/* Only complete physical pages wholly inside the allocation may be
   packed. A pool can begin or end on a 4 KiB boundary. */
static inline uint64_t o2n_cold_interior(uint64_t base, uint64_t size)
{
    uint64_t skip = -base & (O2N_COLD_PAGE - 1);
    if (!base || size > UINT64_MAX - base || size <= skip) {
        return 0;
    }
    return (size - skip) & ~(O2N_COLD_PAGE - 1);
}

static inline bool o2n_cold_owned_page(uint64_t base, uint64_t size, uint64_t addr,
                                       uint32_t epoch, uint32_t serial)
{
    return serial && serial <= epoch && !(addr & (O2N_COLD_PAGE - 1)) &&
           addr >= base && addr - base < size && size - (addr - base) >= O2N_COLD_PAGE;
}

static inline bool o2n_cold_fenced(uint64_t issued_at_use, uint64_t completed,
                                   uint64_t last_use_submit, uint64_t completed_submit)
{
    return completed > issued_at_use && completed_submit >= last_use_submit;
}

static inline bool o2n_cold_pool_flags(uint32_t flags)
{
    return (flags & ~NVN_POOL_COMPRESSIBLE) == (NVN_POOL_CPU_NO_ACCESS | NVN_POOL_GPU_CACHED);
}

/* Generic colour images may also be renderable. Replay warms and keeps
   the mapping before an attachment bind. Depth needs its own page kind. */
static inline bool o2n_cold_sampled(uint32_t pool, uint32_t flags, bool generic, uint32_t format_flags)
{
    return o2n_cold_pool_flags(pool) && generic && !(format_flags & O2N_FMT_DEPTH) &&
           !(flags & (NVN_TEX_DISPLAY | NVN_TEX_VIDEO_DECODE | NVN_TEX_COMPRESSIBLE |
                      NVN_TEX_LINEAR | NVN_TEX_SPARSE | NVN_TEX_LINEAR_RENDER_TARGET)) &&
           (!(pool & NVN_POOL_COMPRESSIBLE) || !(flags & NVN_TEX_IMAGE));
}

typedef enum {
    O2N_COLD_UNUSED,
    O2N_COLD_BORROW,
    O2N_COLD_RETRY,
    O2N_COLD_USED
} O2nColdBacking;

typedef struct {
    uint32_t state; /* 0 absent, 1 published, 2 failed */
    bool block, plain, retry, mixed, busy;
} O2nColdPoolUse;

/* A published pitch address may be in arbitrary shader data. Only defer
   its generic image mapping, using the same whole block without a tail
   copy. A transient failed query published no address. Neither exception
   permits physical reclaim or overrides a range, alias or other owner. */
static inline O2nColdBacking o2n_cold_backing(uint32_t flags, uint64_t size, O2nColdPoolUse use)
{
    if (use.busy || !o2n_cold_pool_flags(flags) || !size) {
        return O2N_COLD_USED;
    }
    if (!use.state && !use.block && !use.mixed) {
        return O2N_COLD_UNUSED;
    }
    if ((flags & NVN_POOL_COMPRESSIBLE) && !(size & (O2N_COLD_PAGE - 1))) {
        if (use.state == 1 && use.block && use.plain) {
            return O2N_COLD_BORROW;
        }
        if (use.state == 2 && !use.block && use.retry && !use.mixed) {
            return O2N_COLD_RETRY;
        }
    }
    return O2N_COLD_USED;
}

/* An unused sampled chain can be cooled even when it contains mips.
   Borrowed mappings must retain their published pitch address. */
static inline bool o2n_cold_sparse(bool enabled, uint64_t size, O2nColdBacking backing,
                                   bool compressed, uint32_t levels)
{
    return enabled && size >= O2N_COLD_POOL_MIN && backing == O2N_COLD_UNUSED &&
           (levels <= 1 || compressed);
}

/* Unmarked, single-level colour may be a dynamic attachment. Without
   evidence of asset data, only allow it over an already resident block.
   A later render pass must warm and retain that image mapping. */
static inline bool o2n_cold_asset(uint32_t pool, const NvnTex *t, uint64_t off, bool blocks,
                                  O2nColdBacking backing)
{
    return t->target != NVN_TARGET_BUFFER && t->samples <= 1 && !(off & 511) &&
           (t->has_layout || blocks ||
            ((pool & NVN_POOL_COMPRESSIBLE) && (t->levels > 1 || backing == O2N_COLD_BORROW)));
}

/* The runtime uses generic, uncompressed mappings even for compressible
   colour storage. A render bind must warm and retain it before writing.
   Require complete pages so a later write never goes to a tail copy. */
static inline bool o2n_cold_generic_colour(uint32_t pool, const NvnTex *t, uint64_t off,
                                           uint64_t size, O2nColdBacking backing, bool generic,
                                           uint32_t format_flags)
{
    return backing == O2N_COLD_UNUSED && (pool & NVN_POOL_COMPRESSIBLE) &&
           t->target == NVN_TARGET_2D && t->samples <= 1 && t->levels == 1 &&
           !(off & 511) && !(size & (O2N_COLD_PAGE - 1)) &&
           o2n_cold_sampled(pool, t->flags & ~NVN_TEX_COMPRESSIBLE, generic, format_flags);
}

typedef struct {
    uint64_t lo, hi; /* pool offsets, multiples of O2N_COLD_PAGE */
    void *map;       /* its GPU mapping (NULL: none) */
} O2nColdRun;

typedef struct {
    O2nColdRun *run; /* by offset, no two overlap */
    uint32_t n, cap;
} O2nCold;

static inline bool o2n_cold_can_warm(const O2nCold *c, bool tail, bool stale)
{
    return !stale && (c->n || tail);
}

/* A device-mapped attribute transition inside a GPU page cannot be
   represented by one fixed page mapping without changing another owner's
   CPU attributes. Offsets are relative to the sparse pool. */
static inline bool o2n_cold_boundary(uint64_t off, uint32_t before, uint32_t after,
                                      uint32_t device)
{
    return (off & (O2N_COLD_PAGE - 1)) && ((before | after) & device);
}

/* Limit an unmapped run to whole GPU pages in one kernel memory region. */
bool o2n_cold_split(O2nCold *c, uint32_t i, uint64_t region_end);

/* Covers the whole pages of a pool of pool_size bytes that [off, off + size)
   touches. Pages a run has already stay as they are, the rest get runs with no
   mapping. The pool's last page, when it ends inside one, is never part of a
   run (o2n_cold_tail). false: no memory for the list. */
bool o2n_cold_add(O2nCold *c, uint64_t off, uint64_t size, uint64_t pool_size);
/* Whether [off, off + size) reaches the pool's last page and the pool ends
   inside it; *lo: where that page starts. */
bool o2n_cold_tail(uint64_t off, uint64_t size, uint64_t pool_size, uint64_t *lo);
/* Makes one run of neighbours that have no mapping. */
void o2n_cold_join(O2nCold *c);
/* Whether a run overlaps [lo, hi). */
bool o2n_cold_hit(const O2nCold *c, uint64_t lo, uint64_t hi);
/* Every byte of the requested range is covered by mapped runs. */
bool o2n_cold_mapped(const O2nCold *c, uint64_t lo, uint64_t size);
/* Bytes in runs (mapped: only in those that have a mapping). */
uint64_t o2n_cold_bytes(const O2nCold *c, bool mapped);
/* The list only: mappings are the caller's. */
void o2n_cold_free(O2nCold *c);
