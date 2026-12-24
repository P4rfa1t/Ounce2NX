#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "o2n/nvn_abi.h"

/* Use the first mip that fits, bounded by the last available level.
 * Keep NPOT assets at full resolution until the source mip offsets and
 * GOB geometry are verified. Matching deko3d chain sizes alone cannot
 * establish that Switch 2 asset data has the expected layout.
 * At the lowest settings, protect strips at least 4:1 from dropping below
 * the short-side limit, with a long-side cap of 512. */
static inline uint32_t o2n_texture_mip_cut(uint32_t w, uint32_t h, uint32_t levels,
                                           uint32_t limit)
{
    if (!limit || !w || !h || (w & (w - 1)) || (h & (h - 1))) {
        return 0;
    }
    uint32_t side = w > h ? w : h;
    uint32_t shortest = w < h ? w : h;
    if (limit < 512 && side / shortest >= 4) {
        uint64_t wide_limit = (uint64_t)limit * (side / shortest);
        limit = wide_limit > 512 ? 512 : (uint32_t)wide_limit;
    }
    uint32_t cut = 0;
    while (side > limit && cut + 1 < levels) {
        side >>= 1;
        cut++;
    }
    return cut;
}

/* The only mixed pool combination exercised by the GPU check. Shader code
 * pools map individual image ranges, never the entire pool as code. */
#define O2N_CUT_MIXED_FLAGS (NVN_POOL_CPU_UNCACHED | NVN_POOL_GPU_CACHED | \
                             NVN_POOL_SHADER_CODE | NVN_POOL_COMPRESSIBLE)

typedef enum {
    O2N_CUT_OK,
    O2N_CUT_SINGLE_MIP,
    O2N_CUT_SHAPE,
    O2N_CUT_NPOT,
    O2N_CUT_LIMIT,
    O2N_CUT_DEPTH,
    O2N_CUT_SPARSE,
    O2N_CUT_TEX_FLAGS,
    O2N_CUT_POOL_FLAGS,
    O2N_CUT_NOT_BC,
    O2N_CUT_STORAGE,
    O2N_CUT_LAYOUT,
    O2N_CUT_SELFTEST,
    O2N_CUT_CPU_TEST,
    O2N_CUT_MIXED_TEST,
    O2N_CUT_RECLAIM,
    O2N_CUT_UNMAPPED,
    O2N_CUT_ZERO,
    O2N_CUT_ALIAS,
    O2N_CUT_REASONS
} O2nCutReason;

typedef struct {
    uint64_t count, bytes;
} O2nCutStat;

extern O2nCutStat g_o2n_cut_rejected[O2N_CUT_REASONS];
extern uint8_t g_o2n_cut_mixed_test;

static inline void o2n_cut_record(O2nCutStat *stats, O2nCutReason reason, uint64_t bytes)
{
    if (reason != O2N_CUT_OK) {
        __atomic_add_fetch(&stats[reason].bytes, bytes, __ATOMIC_RELAXED);
        __atomic_add_fetch(&stats[reason].count, 1, __ATOMIC_RELEASE);
    }
}

/* NVN format table (nvn_fmt.c). The deko3d enum has uncompressed RGBX
 * entries between the BC and ASTC families. */
static inline bool o2n_cut_block_format(uint32_t format)
{
    return (format >= 0x41 && format <= 0x50) || (format >= 0x79 && format <= 0x94);
}

/* Called for oversized textures.
 * IMAGE is inert on BC/ASTC (no load/store support). Sparse tile padding
 * is not implemented by layout_make, even in a nonvirtual pool. */
static inline O2nCutReason o2n_cut_candidate(const NvnTex *t, uint32_t limit,
                                            bool depth, uint32_t *cut)
{
    bool bc = o2n_cut_block_format(t->format);
    *cut = 0;
    if (t->levels < 2) {
        return O2N_CUT_SINGLE_MIP;
    }
    /* The cut drops one contiguous prefix. Cube array faces each have
       their own mip chain and retain the full face stride in views. */
    if (t->target != NVN_TARGET_2D || t->width <= 0 || t->height <= 0 ||
        t->depth != 1 || t->samples < 0 || t->samples > 1) {
        return O2N_CUT_SHAPE;
    }
    uint32_t w = t->width, h = t->height;
    if ((w & (w - 1)) || (h & (h - 1))) {
        return O2N_CUT_NPOT;
    }
    uint32_t k = o2n_texture_mip_cut(w, h, t->levels, limit);
    if (!k) {
        return O2N_CUT_LIMIT;
    }
    if (depth) {
        return O2N_CUT_DEPTH;
    }
    if ((t->flags & NVN_TEX_SPARSE) || (t->has_layout && (t->layout[1] & 15))) {
        return O2N_CUT_SPARSE;
    }
    if ((t->flags & (NVN_TEX_LINEAR | NVN_TEX_LINEAR_RENDER_TARGET | NVN_TEX_COMPRESSIBLE |
                     NVN_TEX_DISPLAY | NVN_TEX_VIDEO_DECODE)) ||
        ((t->flags & NVN_TEX_MINIMAL_LAYOUT) && !t->has_layout) ||
        ((t->flags & NVN_TEX_IMAGE) && !bc)) {
        return O2N_CUT_TEX_FLAGS;
    }
    const NvnPool *p = t->pool;
    if (!p || p->magic != NVN_POOL_MAGIC || !p->mem || t->off < 0) {
        return O2N_CUT_STORAGE;
    }
    bool mixed = (p->flags & NVN_POOL_COMPRESSIBLE) != 0;
    if ((p->flags & (NVN_POOL_PHYSICAL | NVN_POOL_VIRTUAL)) ||
        (mixed && p->flags != O2N_CUT_MIXED_FLAGS)) {
        return O2N_CUT_POOL_FLAGS;
    }
    if (!bc && (mixed || !t->has_layout)) {
        return O2N_CUT_NOT_BC;
    }
    if (mixed && (t->flags & ~(NVN_TEX_IMAGE | NVN_TEX_MINIMAL_LAYOUT))) {
        return O2N_CUT_TEX_FLAGS;
    }
    if (mixed && (t->levels > 31 || ((w > h ? w : h) >> (t->levels - 1)) == 0 ||
                  (t->has_layout && ((t->layout[0] & 15) > 5 || (t->layout[0] >> 4))))) {
        return O2N_CUT_LAYOUT;
    }
    *cut = k;
    return O2N_CUT_OK;
}

static inline O2nCutReason o2n_cut_tests(uint32_t flags, uint8_t base, uint8_t cpu, uint8_t mixed)
{
    if (base == 3 && !(flags & NVN_POOL_COMPRESSIBLE)) {
        return O2N_CUT_OK; /* existing nonmixed boot fixture only */
    }
    if (base != 1) {
        return O2N_CUT_SELFTEST;
    }
    if (!(flags & NVN_POOL_CPU_NO_ACCESS) && cpu != 1) {
        return O2N_CUT_CPU_TEST;
    }
    return (flags & NVN_POOL_COMPRESSIBLE) && mixed != 1 ? O2N_CUT_MIXED_TEST : O2N_CUT_OK;
}

static inline O2nCutReason o2n_cut_layout(const NvnTex *t, uint64_t all, uint64_t head,
                                         uint64_t tail, uint32_t a, uint32_t ah, uint32_t at)
{
    uint64_t off = (uint64_t)t->off;
    uintptr_t base = (uintptr_t)t->pool->mem;
    if (((t->pool->flags & NVN_POOL_COMPRESSIBLE) && all > UINT32_MAX) ||
        off > t->pool->size || all > t->pool->size - off ||
        off > UINTPTR_MAX - base || all > UINTPTR_MAX - base - off) {
        return O2N_CUT_STORAGE;
    }
    if (a != 512 || ah != 512 || at != 512 || ((base | off | head | tail) & 511) ||
        !head || !tail || head >= all || tail != all - head) {
        return O2N_CUT_LAYOUT;
    }
    return O2N_CUT_OK;
}

/* Check each page touched, including a partial first and last page. */
static inline O2nCutReason o2n_cut_tail(const uint8_t *p, uint64_t size,
                                       bool (*writable)(uint64_t, uint64_t),
                                       bool (*mapped)(const void *),
                                       uint64_t (*signature)(const uint8_t *, uint64_t))
{
    /* A mapped lazy chunk may still have holes. Query actual permissions
       over the whole range before touching any sample. */
    if (!writable((uintptr_t)p, size)) {
        return O2N_CUT_UNMAPPED;
    }
    for (uint64_t i = 0; i < size; i += 4096 - ((uintptr_t)(p + i) & 4095)) {
        if (!mapped(p + i)) {
            return O2N_CUT_UNMAPPED;
        }
    }
    return signature(p, size) ? O2N_CUT_OK : O2N_CUT_ZERO;
}

static inline bool o2n_cut_mip_boundary(uint64_t lead, uint64_t start, uint64_t end,
                                        uint64_t all, uint64_t prefix)
{
    return start >= lead && end > start && end < all && !(end & 511) && end - lead == prefix;
}

static inline O2nCutReason o2n_cut_reclaim(uint64_t base, uint64_t head,
                                          bool (*may_drop)(uint64_t))
{
    return may_drop(base) && may_drop(base + head - 1) ? O2N_CUT_OK : O2N_CUT_RECLAIM;
}

/* A previous conversion starting at a different mip cannot be recognized
 * reliably once its signature includes pages that have been given back. */
static inline O2nCutReason o2n_cut_prior(uint64_t skip, uint64_t old_skip, uint64_t old_size)
{
    return old_size > skip && old_skip != skip ? O2N_CUT_ALIAS : O2N_CUT_OK;
}

/* Boot fixture only. Convert the reference chain and the retained range
 * using the same 128-byte exchange as raw_init. */
bool o2n_cut_fixture_convert(uint8_t *whole, uint8_t *partial, uint64_t size, uint64_t skip);
