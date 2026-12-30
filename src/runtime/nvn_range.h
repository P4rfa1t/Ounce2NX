#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifndef __cplusplus
#include <stdatomic.h>
#endif

#include "o2n/gpu_cold_pool.h"
#include "o2n/lend.h"
#include "o2n/nvn_abi.h"

/* Only in-place layout failures may use a separate image. The game
   allocation must still fit the pool, even when the image would not.
   Zero initial bytes and an empty touch history cannot exclude later
   direct access through a retained CPU pointer. Never relocate HW_CPU. */
enum { HW_ENABLED, HW_CPU, HW_SIZE, HW_FORMAT, HW_STORE, HW_MAPPING, HW_COUNT };

static inline bool o2n_nvn_own_candidate(unsigned reason, uint32_t flags, uint64_t offset,
                                         uint64_t bytes, uint64_t pool)
{
    return (reason == HW_SIZE || reason == HW_MAPPING) &&
           (flags & ~NVN_POOL_COMPRESSIBLE) == (NVN_POOL_CPU_NO_ACCESS | NVN_POOL_GPU_CACHED) &&
           bytes && offset < pool && bytes <= pool - offset;
}

/* The candidate span is validated. An unknown peer span vetoes relocation,
   including a finalized texture whose commands may still be in flight. */
static inline bool o2n_nvn_own_conflict(uint64_t off, uint64_t bytes, int64_t peer, uint64_t size)
{
    if (peer < 0 || !size) {
        return true;
    }
    uint64_t start = (uint64_t)peer;
    return start < off ? off - start < size : start - off < bytes;
}

/* Only formats with an independent exact readback test may opt in. */
static inline bool o2n_nvn_copy_format(uint32_t format)
{
    return format == NVN_FORMAT_RGBA8 || format == NVN_FORMAT_RGBA8_SRGB ||
           format == NVN_FORMAT_R8 || format == NVN_FORMAT_R16F ||
           format == NVN_FORMAT_RGBA16F || format == NVN_FORMAT_DEPTH32F;
}

static inline bool o2n_nvn_copy_pair(uint32_t src, uint32_t dst, const bool *verified)
{
    return src == dst && o2n_nvn_copy_format(src) && verified[src];
}

/* Called after both full-surface checks. Only raw 1:1 RGBA16F was probed. */
static inline bool o2n_nvn_rgba16f_raw(const NvnCopyRegion *src, const NvnCopyRegion *dst,
                                       uint32_t flags)
{
    return !flags && src->width == dst->width && src->height == dst->height;
}

/* Only the nearest steps covered by the boot readbacks, on both axes.
   Called after the full-surface check has established positive sizes. */
static inline bool o2n_nvn_depth_copy_step(const NvnCopyRegion *src, const NvnCopyRegion *dst)
{
    int64_t w = src->width, h = src->height, dw = dst->width, dh = dst->height;
    return (w == dw && h == dh) || (2 * w == dw && 2 * h == dh) ||
           (4 * w == 3 * dw && 4 * h == 3 * dh);
}

static inline bool o2n_nvn_copy_2d_side(uint32_t format, uint32_t target, uint32_t samples,
                                        uint32_t layers, uint32_t levels, uint32_t width,
                                        uint32_t height, const NvnCopyRegion *r)
{
    return (o2n_nvn_copy_format(format) || format == NVN_FORMAT_RG11B10F) &&
           target == NVN_TARGET_2D && samples <= 1 &&
           layers == 1 && levels == 1 && !r->x && !r->y && !r->z && r->depth == 1 &&
           r->width > 0 && r->height > 0 && (uint32_t)r->width == width &&
           (uint32_t)r->height == height;
}

/* After checking both full surfaces and their backing ranges. This pair
   already uses BlitImage on the graphics channel, even at equal sizes. */
static inline bool o2n_nvn_direct_conversion(uint32_t src, uint32_t dst, uint32_t flags,
                                             bool in_run, bool overlap)
{
    return !in_run && !overlap && src == NVN_FORMAT_RGBA16F && dst == NVN_FORMAT_RG11B10F &&
           !(flags & ~(NVN_COPY_LINEAR_FILTER | NVN_COPY_ENGINE_2D));
}

static inline bool o2n_nvn_depth_draw_ok(const NvnCopyRegion *src, const NvnCopyRegion *dst,
                                        uint32_t flags, bool verified, bool in_run, bool overlap)
{
    return verified && !in_run && !overlap && !flags && o2n_nvn_depth_copy_step(src, dst);
}

/* For a single-level, single-layer 2D image an explicit base
   view with count zero (all remaining) also selects just the base.
   Linear and sRGB aliases are interchangeable only for raw copies.
   The caller must still compare the two effective view formats. */
static inline bool o2n_nvn_copy_base_view(const NvnView *v, uint32_t format)
{
    return !(v->set & ~(NVN_VIEW_LEVELS | NVN_VIEW_LAYERS | NVN_VIEW_FORMAT | NVN_VIEW_TARGET)) &&
           (!(v->set & NVN_VIEW_LEVELS) || (!v->base_level && v->nlevels <= 1)) &&
           (!(v->set & NVN_VIEW_LAYERS) || (!v->min_layer && v->nlayers <= 1)) &&
           (!(v->set & NVN_VIEW_FORMAT) || v->format == format ||
            (format == NVN_FORMAT_RGBA8 && v->format == NVN_FORMAT_RGBA8_SRGB) ||
            (format == NVN_FORMAT_RGBA8_SRGB && v->format == NVN_FORMAT_RGBA8)) &&
           (!(v->set & NVN_VIEW_TARGET) || v->target == NVN_TARGET_2D);
}

static inline uint32_t o2n_nvn_observe_slots(uint32_t active, uint32_t *dirty, bool full)
{
    uint32_t mask = full ? active : active & *dirty;
    *dirty = 0;
    return mask;
}

enum { O2N_COPY_INLINE_FILL_MAX = 24 * 1024 };

static inline bool o2n_nvn_copy_inline_fill(uint64_t dst, uint64_t size)
{
    return dst && !(dst & 3) && size && !(size & 3) && size <= O2N_COPY_INLINE_FILL_MAX;
}

/* Check the base before adding a texture or view offset. GPU addresses
   are 40-bit on Maxwell; a missing base must never become a small VA. */
static inline uint64_t o2n_nvn_image_address(uint64_t base, uint64_t off, uint64_t size)
{
    const uint64_t end = 1ull << 40;
    return base && base < end && off < end - base && size && size <= end - base - off
               ? base + off : 0;
}

/* A null base plus any legal NVN pool offset is below 4 GiB. A genuine
   low mapping still wins, but no untracked low TIC can reach the GPU. */
static inline uint64_t o2n_nvn_tic_limit(uint64_t failed)
{
    return failed < (1ull << 32) ? (1ull << 32) : failed;
}

/* A descriptor rejection has its own diagnostic. Count it as a skipped
   dispatch without labelling the descriptor as a buffer. */
#define O2N_NVN_DESCRIPTOR_SKIP UINT64_MAX

/* Register-indexed texture and image instructions can read descriptors
   which are absent from the CPU-visible binding records. Decode Maxwell
   high words (the scheduling word is handled by the caller). */
static inline bool o2n_nvn_opaque_texture_op(uint32_t op)
{
    switch (op & 0xfff80000u) {
    case 0xdeb80000u: /* TEX.B */
    case 0xdef80000u: /* TLD4.B */
    case 0xde780000u: /* TXD.B */
    case 0xdf600000u: /* TMML.B */
    case 0xdf500000u: /* TXQ.B */
        return true;
    }
    return (op & 0xff780000u) == 0xdd380000u || /* TLD.B, optional LOD */
           (op & 0xffe80000u) == 0xeb000000u || /* SULD register handle */
           (op & 0xffe80000u) == 0xeb200000u || /* SUST register handle */
           (op & 0xfff80000u) == 0xeb500000u || /* SURED.B */
           (op & 0xff000000u) == 0xea000000u;   /* SUATOM register handle */
}

/* A failed whole mapping has exactly one retry deadline per generation.
   A nonzero deadline is required even for explicit address demand. */
static inline bool o2n_nvn_pool_retry_due(uint64_t retry, uint64_t now)
{
    return retry && now >= retry;
}

/* Non-sparse 2D mip storage in deko3d 0.5.0. Each level starts on a
   512-byte GOB, with the block height reduced independently per level. */
typedef struct {
    uint64_t offset, bytes;
    uint32_t columns, rows, gob_rows;
} O2nNvnCopyMip;

static inline bool o2n_nvn_copy_mip(O2nNvnCopyMip *m, uint32_t width, uint32_t height,
                                    uint32_t level, uint32_t bw, uint32_t bh, uint32_t bpb,
                                    uint32_t tile_h, uint64_t storage, const NvnCopyRegion *r)
{
    if (!width || !height || level >= 32 || !bw || !bh || !bpb || bpb > 16 || tile_h > 5 ||
        r->x < 0 || r->y < 0 || r->z || r->depth != 1 || r->width <= 0 || r->height <= 0) {
        return false;
    }
    uint64_t offset = 0;
    for (uint32_t i = 0; i <= level; i++) {
        uint32_t cols = (width - 1) / bw + 1, rows = (height - 1) / bh + 1;
        while (tile_h && (8u << (tile_h - 1)) >= rows) {
            tile_h--;
        }
        uint32_t gob_rows = 8u << tile_h;
        uint64_t pitch = ((uint64_t)cols * bpb + 63) & ~63ull;
        uint64_t padded = ((uint64_t)rows + gob_rows - 1) & ~(uint64_t)(gob_rows - 1);
        if (pitch > (storage - offset) / padded) {
            return false;
        }
        uint64_t bytes = pitch * padded;
        if (i == level) {
            if ((uint64_t)r->x + r->width > width || (uint64_t)r->y + r->height > height ||
                r->x % bw || r->y % bh) {
                return false;
            }
            *m = (O2nNvnCopyMip){offset, bytes, cols, rows, gob_rows};
            return true;
        }
        offset += bytes;
        width = width > 1 ? width >> 1 : 1;
        height = height > 1 ? height >> 1 : 1;
    }
    return false;
}

static inline bool o2n_nvn_copy_whole_mip(const O2nNvnCopyMip *s, const O2nNvnCopyMip *d,
                                          const NvnCopyRegion *sr, const NvnCopyRegion *dr,
                                          uint32_t bw, uint32_t bh)
{
    return !sr->x && !sr->y && !dr->x && !dr->y && s->bytes == d->bytes &&
           s->columns == d->columns && s->rows == d->rows && s->gob_rows == d->gob_rows &&
           ((uint32_t)sr->width - 1) / bw + 1 == s->columns &&
           ((uint32_t)sr->height - 1) / bh + 1 == s->rows &&
           ((uint32_t)dr->width - 1) / bw + 1 == d->columns &&
           ((uint32_t)dr->height - 1) / bh + 1 == d->rows;
}

/* Each pool generation owns its outstanding exports. A failed address
   query says nothing about which TIC a register-indexed shader will use. */
typedef struct {
    uint64_t request[4];
    uint64_t overflow;
    uint32_t pending;
} O2nNvnExportFailures;

#define O2N_NVN_EXPORT_POOL UINT64_MAX
#define O2N_NVN_EXPORT_TEXTURE (1ull << 63)

static inline uint64_t o2n_nvn_texture_export(uint32_t slot, uint32_t gen)
{
    return O2N_NVN_EXPORT_TEXTURE | ((uint64_t)gen << 24) | slot;
}

static inline uint64_t o2n_nvn_buffer_export(uint64_t off, uint64_t size)
{
    /* Store the size as well so a shorter retry cannot resolve a larger
       failure. An unrepresentable request requires a whole-pool mapping. */
    if (!size) {
        size = 1;
    }
    return off < (1ull << 31) && size <= UINT32_MAX ? (off << 32) | size : O2N_NVN_EXPORT_POOL;
}

static inline void o2n_nvn_export_result(O2nNvnExportFailures *f, uint64_t key, bool mapped)
{
    uint32_t *pending = &f->pending;
    unsigned free_slot = 4;
    for (unsigned i = 0; i < 4; i++) {
        uint64_t old = __atomic_load_n(&f->request[i], __ATOMIC_ACQUIRE);
        if (old == key) {
            if (mapped && __atomic_compare_exchange_n(&f->request[i], &old, 0, false,
                                                      __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
                __atomic_sub_fetch(pending, 1, __ATOMIC_RELEASE);
            }
            return;
        }
        if (!old && free_slot == 4) {
            free_slot = i;
        }
    }
    if (mapped) {
        return;
    }
    /* If the first free slot was claimed concurrently, retry the other
       slots before requiring a whole-pool mapping or retirement. */
    __atomic_add_fetch(pending, 1, __ATOMIC_ACQ_REL);
    for (unsigned i = free_slot; i < 4; i++) {
        uint64_t empty = 0;
        if (__atomic_compare_exchange_n(&f->request[i], &empty, key, false,
                                        __ATOMIC_RELEASE, __ATOMIC_RELAXED)) {
            return;
        }
        if (empty == key) {
            __atomic_sub_fetch(pending, 1, __ATOMIC_RELEASE);
            return;
        }
    }
    uint64_t bit = key == O2N_NVN_EXPORT_POOL || key < O2N_NVN_EXPORT_TEXTURE ? 1 : 2;
    if (__atomic_fetch_or(&f->overflow, bit, __ATOMIC_ACQ_REL) & bit) {
        __atomic_sub_fetch(pending, 1, __ATOMIC_RELEASE);
    }
}

/* The physical owner rejected a stale allocation. No address from that
   generation can become valid by retrying the old request. */
static inline bool o2n_nvn_pool_export_result(O2nNvnExportFailures *f, uint32_t rc, bool stale,
                                              bool mapped)
{
    /* BadInput also covers unrelated mapping failures. Only the service
       can identify a retired generation or a changed physical owner. */
    stale = stale && rc != 0;
    if (!mapped || __atomic_load_n(&f->pending, __ATOMIC_ACQUIRE)) {
        o2n_nvn_export_result(f, O2N_NVN_EXPORT_POOL, mapped || stale);
    }
    return !mapped && !stale;
}

/* A window can cover the entire pool even without a whole-pool block. */
static inline void o2n_nvn_export_mapped(O2nNvnExportFailures *f, uint64_t lo, uint64_t hi,
                                         uint64_t pool_size)
{
    uint32_t *pending = &f->pending;
    bool whole = !lo && hi >= pool_size;
    if (!__atomic_load_n(pending, __ATOMIC_ACQUIRE)) {
        return;
    }
    if (whole && (__atomic_fetch_and(&f->overflow, ~1ull, __ATOMIC_ACQ_REL) & 1)) {
        __atomic_sub_fetch(pending, 1, __ATOMIC_RELEASE);
    }
    for (unsigned i = 0; i < 4; i++) {
        uint64_t key = __atomic_load_n(&f->request[i], __ATOMIC_ACQUIRE);
        uint64_t off = key >> 32;
        if ((key == O2N_NVN_EXPORT_POOL && whole) ||
            (key && key < O2N_NVN_EXPORT_TEXTURE && off >= lo && off < hi &&
             (uint32_t)key <= hi - off)) {
            if (__atomic_compare_exchange_n(&f->request[i], &key, 0, false,
                                            __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
                __atomic_sub_fetch(pending, 1, __ATOMIC_RELEASE);
            }
        }
    }
}

static inline void o2n_nvn_export_finish(O2nNvnExportFailures *f)
{
    uint64_t overflow = __atomic_exchange_n(&f->overflow, 0, __ATOMIC_ACQ_REL);
    unsigned released = (overflow & 1) + (overflow >> 1);
    for (unsigned i = 0; i < 4; i++) {
        released += __atomic_exchange_n(&f->request[i], 0, __ATOMIC_ACQ_REL) != 0;
    }
    if (released) {
        __atomic_sub_fetch(&f->pending, released, __ATOMIC_RELEASE);
    }
}

/* Unmapped render pools still have an allocation identity. Engines use
   GetBufferAddress instead of Map to release that backing after Finalize.
   The address is a token, not permission to read CPU-inaccessible bytes. */
static inline uint64_t o2n_nvn_pool_address(const NvnPool *p, uint64_t gpu)
{
    const uint32_t render = NVN_POOL_CPU_NO_ACCESS | NVN_POOL_COMPRESSIBLE;
    const uint32_t separate = NVN_POOL_VIRTUAL | NVN_POOL_PHYSICAL | NVN_POOL_SHADER_CODE |
                              NVN_POOL_GPU_NO_ACCESS | NVN_POOL_CPU_CACHED | NVN_POOL_CPU_UNCACHED;
    return gpu && p && p->mem && p->size && (p->flags & (render | separate)) == render
               ? (uintptr_t)p->mem : gpu;
}

/* NVN2 clients can use a buffer address as a CPU pointer. Keep the GPU
   mapping for replay and shader address translation, but expose the backing
   bytes for ordinary mapped buffers. Special pools have separate addressing. */
static inline uint64_t o2n_nvn_buffer_address(const NvnBuf *buf, uint64_t gpu, bool mapped)
{
    if (!mapped) {
        return gpu;
    }
    const NvnPool *p = buf->pool;
    if (!gpu || !p || !p->mem || !(p->flags & (NVN_POOL_CPU_CACHED | NVN_POOL_CPU_UNCACHED)) ||
        (p->flags & (NVN_POOL_CPU_NO_ACCESS | NVN_POOL_GPU_NO_ACCESS | NVN_POOL_VIRTUAL |
                     NVN_POOL_PHYSICAL | NVN_POOL_SHADER_CODE | NVN_POOL_COMPRESSIBLE)) ||
        buf->off < 0 || (uint64_t)buf->off >= p->size || buf->size > p->size - (uint64_t)buf->off) {
        return gpu;
    }
    return (uintptr_t)(p->mem + buf->off);
}

typedef struct {
    uint64_t lo, hi, gpu;
    uint32_t win;
} RawEnt;

/* Choose the lowest uncovered GPU block as the next base. Never split
   a block across bindings, even when it straddles the 4 GiB boundary. */
static inline bool o2n_raw_fits(RawEnt r, uint64_t base)
{
    return r.gpu >= base && r.gpu - base < (1ull << 32) &&
           r.hi - r.lo <= (1ull << 32) - (r.gpu - base);
}

static inline void o2n_raw_windows(RawEnt *e, uint32_t n, uint64_t bases[3])
{
    for (uint32_t i = 0; i < n; i++) {
        e[i].win = 3;
    }
    for (uint32_t w = 0; w < 3; w++) {
        uint64_t base = UINT64_MAX;
        for (uint32_t i = 0; i < n; i++) {
            if (e[i].win == 3 && e[i].gpu < base && e[i].hi - e[i].lo <= (1ull << 32)) {
                base = e[i].gpu;
            }
        }
        bases[w] = base == UINT64_MAX ? 0 : base;
        for (uint32_t i = 0; i < n; i++) {
            if (e[i].win == 3 && o2n_raw_fits(e[i], base)) {
                e[i].win = w;
            }
        }
    }
}

/* Filter before trimming. An older shader can still use a shorter
   mapping when the expanded alias needs a window it cannot address. */
static inline bool o2n_raw_clip(RawEnt *r, uint32_t windows, uint64_t end)
{
    if (r->win >= windows || r->hi <= end) {
        return false;
    }
    if (r->lo < end) {
        r->gpu += end - r->lo;
        r->lo = end;
    }
    return true;
}

/* Each lookup must find a unique interval. Keep uncovered suffixes when
   overlapping partial mappings share the same CPU backing. Input is sorted
   by start, longest first on ties. */
static inline uint32_t o2n_raw_disjoint(RawEnt *e, uint32_t n)
{
    uint32_t out = 0;
    for (uint32_t i = 0; i < n; i++) {
        RawEnt r = e[i];
        if (!o2n_raw_clip(&r, 3, out ? e[out - 1].hi : 0)) {
            continue;
        }
        e[out++] = r;
    }
    return out;
}

#define NVN_BUF_GRAIN (256ull << 10)
#define NVN_RANGE_SHIFT 21 /* 2 MiB lookup slots and default windows */
#define NVN_RANGE_TEXTURE_SHIFT 18 /* 256 KiB windows in pools with capped textures */
#define NVN_RANGE_COALESCE_CAP (512ull << 10)
#define NVN_RANGE_TEXTURE_CLASS UINT32_MAX

/* An optional build-time cap. Zero disables speculative pool mapping. */
#ifndef O2N_NVN_PREMAP_CAP
#define O2N_NVN_PREMAP_CAP (512u << 10)
#endif
#define O2N_NVN_PREMAP_COUNT 8u
#define O2N_NVN_PREMAP_NS 2000000ull
#define O2N_NVN_LARGE_POOL_MIN O2N_GPU_COLD_MIN
#define O2N_NVN_PREMAP_FLAGS (NVN_POOL_CPU_CACHED | NVN_POOL_GPU_CACHED)
#define O2N_NVN_LARGE_POOL_FLAGS (NVN_POOL_CPU_NO_ACCESS | NVN_POOL_GPU_CACHED)

typedef struct {
    uint64_t ns;
    uint32_t frame, attempts;
} O2nNvnPremapBudget;

typedef enum {
    O2N_PM_FLAGS, O2N_PM_SIZE, O2N_PM_INVALID, O2N_PM_LAZY, O2N_PM_CUT,
    O2N_PM_MAPPED, O2N_PM_DEVICE, O2N_PM_ALIAS, O2N_PM_ALLOC,
    O2N_PM_TIME, O2N_PM_ATTEMPTS, O2N_PM_PENDING,
    O2N_PM_SMALL, O2N_PM_MEDIUM, O2N_PM_LARGE, O2N_PM_HUGE, O2N_PM_COUNT
} O2nPremapStat;

static inline O2nPremapStat o2n_nvn_premap_bucket(uint64_t size)
{
    return size <= (512u << 10) ? O2N_PM_SMALL : size <= (2u << 20) ? O2N_PM_MEDIUM
           : size <= (8u << 20) ? O2N_PM_LARGE : O2N_PM_HUGE;
}

static inline bool o2n_nvn_premap_candidate(uint32_t flags, uint64_t base, uint64_t size,
                                            uint64_t cap)
{
    return flags == O2N_NVN_PREMAP_FLAGS && base && size && size <= cap && size <= UINT64_MAX - base &&
           !((base | size) & 0xfffull);
}

static inline O2nPremapStat o2n_nvn_premap_limit(const O2nNvnPremapBudget *budget,
                                                uint32_t outstanding)
{
    if (budget->ns >= O2N_NVN_PREMAP_NS) {
        return O2N_PM_TIME;
    }
    if (budget->attempts >= O2N_NVN_PREMAP_COUNT) {
        return O2N_PM_ATTEMPTS;
    }
    return outstanding >= O2N_NVN_PREMAP_COUNT ? O2N_PM_PENDING : O2N_PM_COUNT;
}

static inline bool o2n_nvn_premap_begin(O2nNvnPremapBudget *budget, uint32_t frame,
                                       uint32_t outstanding, bool pressure)
{
    if (budget->frame != frame) {
        *budget = (O2nNvnPremapBudget){.frame = frame};
    }
    if (pressure || o2n_nvn_premap_limit(budget, outstanding) != O2N_PM_COUNT) {
        return false;
    }
    budget->attempts++;
    return true;
}

typedef struct {
    uint64_t lo, hi;
} O2nNvnRangeBounds;

/* Bounds relative to a single deko3d block (at most 0xfffff000 bytes).
   Only the bytes checked for display aliases may bypass the service. */
typedef struct {
    uint32_t start, size;
} O2nNvnPinnedBuffer;

static inline uint64_t o2n_nvn_pinned_gpu(O2nNvnPinnedBuffer pin, uint64_t lo, uint64_t gpu,
                                           uint64_t off, uint64_t size)
{
    if (!size || off < lo || off - lo < pin.start || size > pin.size ||
        off - lo - pin.start > pin.size - size) {
        return 0;
    }
    return gpu + (off - lo);
}

/* Service thread appends alias-checked intervals. A nonzero GPU
   start publishes immutable bounds. A full cache simply falls back to
   NC_RANGE. No entry references a block that can retire independently. */
#define O2N_NVN_WINDOW_PINS 128u
typedef struct {
    O2nNvnPinnedBuffer bytes[O2N_NVN_WINDOW_PINS];
    uint64_t gpu[O2N_NVN_WINDOW_PINS];
} O2nNvnWindowPins;

static inline uint64_t o2n_nvn_window_gpu(const O2nNvnWindowPins *pins, uint64_t off,
                                          uint64_t size)
{
    for (unsigned i = 0; pins && i < O2N_NVN_WINDOW_PINS; i++) {
        uint64_t gpu = __atomic_load_n(&pins->gpu[i], __ATOMIC_ACQUIRE);
        if (!gpu) {
            break;
        }
        O2nNvnPinnedBuffer b = pins->bytes[i];
        uint64_t addr = o2n_nvn_pinned_gpu((O2nNvnPinnedBuffer){0, b.size}, b.start,
                                           gpu, off, size);
        if (addr) {
            return addr;
        }
    }
    return 0;
}

static inline void o2n_nvn_window_pin(O2nNvnWindowPins *pins, uint64_t off, uint64_t size,
                                       uint64_t gpu)
{
    if (!pins || !gpu || !size || off > UINT32_MAX || size > UINT32_MAX ||
        o2n_nvn_window_gpu(pins, off, size)) {
        return;
    }
    for (unsigned i = 0; i < O2N_NVN_WINDOW_PINS; i++) {
        if (!__atomic_load_n(&pins->gpu[i], __ATOMIC_RELAXED)) {
            pins->bytes[i] = (O2nNvnPinnedBuffer){(uint32_t)off, (uint32_t)size};
            __atomic_store_n(&pins->gpu[i], gpu, __ATOMIC_RELEASE);
            break;
        }
    }
}

/* One release publication covers all sub-buffers of a permanent block.
   A request may cross a window boundary but must fit one mapping. Never
   combine adjacent mappings or authorize unchecked padding. */
static inline void o2n_nvn_pin_block(O2nNvnWindowPins *pins, O2nNvnRangeBounds block,
                                      uint64_t gpu, uint64_t off, uint64_t size,
                                      bool alias_free)
{
    if (!gpu || !size || off < block.lo || off >= block.hi || size > block.hi - off ||
        block.hi - block.lo - 1 > UINT64_MAX - gpu) {
        return;
    }
    if (alias_free && block.hi - block.lo <= UINT32_MAX) {
        o2n_nvn_window_pin(pins, block.lo, block.hi - block.lo, gpu);
    } else {
        o2n_nvn_window_pin(pins, off, size, gpu + (off - block.lo));
    }
}

typedef struct {
    uint32_t textures; /* live images and images retained after finalize */
    bool has_buf;      /* a raw address may still be in a recorded command */
} O2nNvnRangeUsers;

/* Cover a valid nonempty pool range with power-of-two aligned boundaries.
   Pass the pool's CPU address for physical chunks, or 0 for pool-relative
   windows. The pool's own start and end may be only 4 KiB aligned. */
static inline O2nNvnRangeBounds o2n_nvn_range_bounds(uint64_t base, uint64_t pool_size,
                                                     uint64_t off, uint64_t size, uint64_t align)
{
    uint64_t end = off + size, mask = align - 1;
    uint64_t head = (base + off) & mask, tail = -(base + end) & mask;
    return (O2nNvnRangeBounds){head <= off ? off - head : 0,
                               tail <= pool_size - end ? end + tail : pool_size};
}

static inline uint64_t o2n_nvn_range_window(uint32_t flags, bool range_gb, uint32_t texture_size)
{
    if (texture_size && !range_gb && (flags & NVN_POOL_CPU_NO_ACCESS) &&
        !(flags & (NVN_POOL_SHADER_CODE | NVN_POOL_VIRTUAL))) {
        return 1ull << NVN_RANGE_TEXTURE_SHIFT;
    }
    return 1ull << NVN_RANGE_SHIFT;
}

/* A raw buffer request can span consecutive capped texture windows.
   Probe up to one normal lookup slot, still subject to all resident,
   cut, alias, pressure and lifetime checks in range_coalesce. */
static inline uint64_t o2n_nvn_buffer_growth(uint64_t cap, uint64_t window, bool plain,
                                             bool buffer)
{
    return cap && plain && buffer && window == (1ull << NVN_RANGE_TEXTURE_SHIFT)
               ? 1ull << NVN_RANGE_SHIFT : cap;
}

static inline bool o2n_nvn_range_overlaps(O2nNvnRangeBounds a, O2nNvnRangeBounds b)
{
    return a.lo < a.hi && b.lo < b.hi && a.lo < b.hi && b.lo < a.hi;
}

static inline bool o2n_nvn_range_contains(O2nNvnRangeBounds outer, O2nNvnRangeBounds inner)
{
    return outer.lo <= inner.lo && inner.hi <= outer.hi;
}

/* Drop optional window padding at a loan boundary. Keep the entire
   page-aligned request together, including its pool-relative alignment. */
static inline O2nNvnRangeBounds o2n_nvn_lend_window(uint64_t base, O2nNvnRangeBounds window,
                                                    O2nNvnRangeBounds seed)
{
    if (g_o2n_lent && o2n_nvn_range_contains(window, seed) &&
        o2n_lend_edge(base + window.lo, base + window.hi)) {
        return seed;
    }
    return window;
}

static inline bool o2n_nvn_range_covers(O2nNvnRangeBounds block, O2nNvnRangeBounds need,
                                       uint64_t align)
{
    return o2n_nvn_range_contains(block, need) && !(block.lo & (align - 1));
}

static inline bool o2n_nvn_premap_reusable(uint64_t pool_size, uint64_t off, uint64_t size,
                                          bool cut)
{
    return !cut && off < pool_size && size <= pool_size - off;
}

/* Prefer forward growth for ascending allocations. Preserve the block
   start's alignment and allow a page-aligned end at the pool boundary. */
static inline O2nNvnRangeBounds o2n_nvn_range_coalesce(O2nNvnRangeBounds need,
                                                      O2nNvnRangeBounds resident,
                                                      O2nNvnRangeBounds cuts,
                                                      uint64_t cap, uint64_t align)
{
    if (need.lo >= need.hi || need.lo < resident.lo || need.hi > resident.hi ||
        need.hi - need.lo >= cap || o2n_nvn_range_overlaps(need, cuts)) {
        return need;
    }
    if (cuts.lo < cuts.hi) {
        if (cuts.hi <= need.lo && cuts.hi > resident.lo) {
            resident.lo = cuts.hi;
        }
        if (cuts.lo >= need.hi && cuts.lo < resident.hi) {
            resident.hi = cuts.lo;
        }
    }
    uint64_t grow = cap - (need.hi - need.lo);
    uint64_t tail = resident.hi - need.hi;
    uint64_t hi = need.hi + ((tail < grow ? tail : grow) & ~0xfffull);
    grow = cap - (hi - need.lo);
    uint64_t head = need.lo - resident.lo;
    uint64_t lo = need.lo - ((head < grow ? head : grow) & ~(align - 1));
    return (O2nNvnRangeBounds){lo, hi};
}

typedef O2nNvnRangeBounds (*O2nNvnRangeQuery)(void *ctx, uint64_t off, bool padding);

/* A physical unmap announces itself before scanning the
   fixed slots. Either it sees our reservation and drains it via the service,
   or we see the unmap and decline before querying any pages. */
typedef struct {
    O2nNvnRangeBounds pins[O2N_NVN_PREMAP_COUNT];
    uint32_t unmapping;
} O2nPremapPins;

static inline void o2n_nvn_unpin(O2nPremapPins *p, unsigned i)
{
    __atomic_store_n(&p->pins[i].lo, 0, __ATOMIC_SEQ_CST);
}

static inline bool o2n_nvn_pinned(const O2nPremapPins *p, uint64_t addr, uint64_t size)
{
    for (unsigned i = 0; i < O2N_NVN_PREMAP_COUNT; i++) {
        uint64_t lo = __atomic_load_n(&p->pins[i].lo, __ATOMIC_SEQ_CST);
        if (lo == UINT64_MAX) {
            return true; /* a writer is still publishing its bounds */
        }
        if (lo && lo < addr + size && addr < __atomic_load_n(&p->pins[i].hi, __ATOMIC_SEQ_CST)) {
            return true;
        }
    }
    return false;
}

static inline unsigned o2n_nvn_pin(O2nPremapPins *p, uint64_t addr, uint64_t size)
{
    if (!addr || !size || size > UINT64_MAX - addr) {
        return O2N_NVN_PREMAP_COUNT;
    }
    for (unsigned i = 0; i < O2N_NVN_PREMAP_COUNT; i++) {
        /* Reserve before writing hi so concurrent claimants cannot replace
           each other's bounds or clear another lookup's successful pin. */
        uint64_t empty = 0;
        if (__atomic_compare_exchange_n(&p->pins[i].lo, &empty, UINT64_MAX, false,
                                        __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) {
            __atomic_store_n(&p->pins[i].hi, addr + size, __ATOMIC_SEQ_CST);
            __atomic_store_n(&p->pins[i].lo, addr, __ATOMIC_SEQ_CST);
            if (!__atomic_load_n(&p->unmapping, __ATOMIC_SEQ_CST)) {
                return i;
            }
            o2n_nvn_unpin(p, i);
            break;
        }
    }
    return O2N_NVN_PREMAP_COUNT;
}

/* Local to one resident walk. The seed may be device mapped, while
   padding never may. Keep both edge results, including negative ones. */
typedef struct {
    O2nNvnRangeBounds first, last;
    bool first_device, last_device;
} O2nNvnSeedEdges;

static inline void o2n_nvn_seed_note(O2nNvnSeedEdges *edges, O2nNvnRangeBounds run, bool device)
{
    if (!edges->first.hi) {
        edges->first = run;
        edges->first_device = device;
    }
    edges->last = run;
    edges->last_device = device;
}

static inline bool o2n_nvn_padding_cached(const O2nNvnSeedEdges *edges, uint64_t off,
                                          O2nNvnRangeBounds *out)
{
    if (off >= edges->last.lo && off < edges->last.hi) {
        *out = edges->last_device ? (O2nNvnRangeBounds){0} : edges->last;
        return true;
    }
    if (off >= edges->first.lo && off < edges->first.hi) {
        *out = edges->first_device ? (O2nNvnRangeBounds){0} : edges->first;
        return true;
    }
    return false;
}

static inline bool o2n_nvn_premap_backed(uint64_t size, O2nNvnRangeQuery query, void *ctx)
{
    for (uint64_t off = 0; off < size;) {
        O2nNvnRangeBounds run = query(ctx, off, true);
        if (run.lo > off || run.hi <= off || run.hi > size) {
            return false;
        }
        off = run.hi;
    }
    return size != 0;
}


/* Query the seed and then contiguous padding. Kernel region boundaries
   can also mark changes in attributes or reference counts within a run. */
static inline O2nNvnRangeBounds o2n_nvn_range_resident(
    O2nNvnRangeBounds need, O2nNvnRangeBounds pool, O2nNvnRangeBounds cuts,
    uint64_t cap, uint64_t align, O2nNvnRangeQuery query, void *ctx)
{
    uint64_t end = need.lo;
    while (end < need.hi) {
        O2nNvnRangeBounds run = query(ctx, end, false);
        if (run.lo > end || run.hi <= end) {
            return need;
        }
        end = run.hi;
    }
    O2nNvnRangeBounds want = o2n_nvn_range_coalesce(need, pool, cuts, cap, align);
    uint64_t hi = need.hi;
    while (hi < want.hi) {
        O2nNvnRangeBounds run = query(ctx, hi, true);
        if (run.lo > hi || run.hi <= hi) {
            break;
        }
        hi = run.hi < want.hi ? run.hi : want.hi;
    }
    want = o2n_nvn_range_coalesce(need, (O2nNvnRangeBounds){pool.lo, hi}, cuts, cap, align);
    uint64_t lo = need.lo;
    while (lo > want.lo) {
        O2nNvnRangeBounds run = query(ctx, lo - 1, true);
        if (run.lo >= lo || run.hi < lo) {
            break;
        }
        lo = run.lo > want.lo ? run.lo : want.lo;
    }
    return o2n_nvn_range_coalesce(need, (O2nNvnRangeBounds){lo, hi}, cuts, cap, align);
}

static inline uint32_t o2n_nvn_range_texture_class(uint32_t flags, bool returnable,
                                                   uint32_t attachment_format)
{
    if (flags & (NVN_POOL_SHADER_CODE | NVN_POOL_GPU_NO_ACCESS |
                 NVN_POOL_VIRTUAL | NVN_POOL_PHYSICAL | NVN_POOL_CPU_UNCACHED)) {
        return 0;
    }
    if (returnable) {
        return flags & NVN_POOL_COMPRESSIBLE ? attachment_format : 0;
    }
    return NVN_RANGE_TEXTURE_CLASS;
}

/* Expanded blocks stay out of raw buffer lookup. Independently returnable
   pools additionally restrict reuse to the original attachment format. */
static inline bool o2n_nvn_range_class_matches(uint32_t range_class, uint32_t request_class)
{
    return !range_class || range_class == request_class;
}

static inline bool o2n_nvn_range_owns_gpu(uint64_t gpu, uint64_t size, uint64_t address)
{
    return address >= gpu && address - gpu < size;
}

/* A later block may overlap a live texture. Check the revision before
   reading even the pointer, since an old range may already be gone. */
typedef struct {
    O2nNvnRangeUsers *sole;
    uint64_t revision;
} O2nNvnRangeRef;

static inline void o2n_nvn_range_remember(O2nNvnRangeRef *ref, O2nNvnRangeUsers *users,
                                          unsigned matches, uint64_t revision)
{
    ref->sole = users;
    ref->revision = matches == 1 ? revision : 0;
}

static inline bool o2n_nvn_range_release_cached(O2nNvnRangeRef *ref, uint64_t current)
{
    if (!ref->revision || ref->revision != current) {
        return false;
    }
    ref->sole->textures--;
    ref->revision = 0;
    return true;
}

static inline void o2n_nvn_range_ref(O2nNvnRangeUsers *users, O2nNvnRangeBounds range,
                                     O2nNvnRangeBounds texture, bool add)
{
    if (o2n_nvn_range_overlaps(range, texture)) {
        if (add) {
            users->textures++;
        } else {
            users->textures--;
        }
    }
}

static inline bool o2n_nvn_range_unused(O2nNvnRangeUsers users)
{
    return !users.has_buf && !users.textures;
}

#ifndef __cplusplus
/* Close the same gate that o2n_nvn_pin checks after publishing its slot.
   Either that pin vetoes unlink or the lookup sees the closed gate. Only
   the service can publish a permanent address, before returning it to a
   game thread. Never hold the gate over a driver call. */
static inline void o2n_nvn_winrel_end(O2nPremapPins *p)
{
    __atomic_sub_fetch(&p->unmapping, 1, __ATOMIC_SEQ_CST);
}

static inline bool o2n_nvn_winrel_begin(O2nPremapPins *p, O2nNvnRangeBounds bytes,
                                        O2nNvnRangeUsers users, bool live_image, bool fenced)
{
    uint32_t open = 0;
    if (!fenced || live_image || !o2n_nvn_range_unused(users) || bytes.lo >= bytes.hi ||
        !__atomic_compare_exchange_n(&p->unmapping, &open, 1, false,
                                     __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) {
        return false;
    }
    atomic_thread_fence(memory_order_seq_cst);
    if (o2n_nvn_pinned(p, bytes.lo, bytes.hi - bytes.lo)) {
        o2n_nvn_winrel_end(p);
        return false;
    }
    return true;
}
#endif

/* Bit zero covers the physical chunk containing the pool start. Both bitmaps
   use this origin, including any partial chunks at the pool's ends. */
static inline uint64_t o2n_nvn_range_chunk_words(uint64_t base, uint64_t size, uint64_t chunk)
{
    uint64_t end = (base & (chunk - 1)) + size;
    return size ? ((end - 1) / chunk) / 64 + 1 : 0;
}

/* Inclusive bit indices within one word. Avoid a shift by 64 at its end. */
static inline uint64_t o2n_nvn_range_word_mask(uint64_t first, uint64_t last)
{
    return (UINT64_MAX << first) & (UINT64_MAX >> (63 - last));
}

/* Valid pool-relative byte offsets, with an exclusive end. Returns whether
   any covered chunk was marked when querying, or changed when setting. */
static inline bool o2n_nvn_range_bitmap(const uint64_t *bits, uint64_t *mark, uint64_t base,
                                        O2nNvnRangeBounds bytes, uint64_t chunk)
{
    if (bytes.lo >= bytes.hi) {
        return false;
    }
    bool changed = false;
    uint64_t head = base & (chunk - 1);
    uint64_t first = (head + bytes.lo) / chunk;
    uint64_t last = (head + bytes.hi - 1) / chunk;
    for (uint64_t w = first / 64; w <= last / 64; w++) {
        uint64_t lo = w == first / 64 ? first % 64 : 0;
        uint64_t hi = w == last / 64 ? last % 64 : 63;
        uint64_t mask = o2n_nvn_range_word_mask(lo, hi);
        if (mark) {
            changed |= (mark[w] & mask) != mask;
            mark[w] |= mask;
        } else if (bits[w] & mask) {
            return true;
        }
    }
    return changed;
}

/* A repeated buffer note need not revisit every block in the pool. */
static inline bool o2n_nvn_range_mark(uint64_t *bits, uint64_t base, O2nNvnRangeBounds bytes,
                                      uint64_t chunk)
{
    return o2n_nvn_range_bitmap(NULL, bits, base, bytes, chunk);
}

static inline bool o2n_nvn_range_marked(const uint64_t *bits, uint64_t base,
                                        O2nNvnRangeBounds bytes, uint64_t chunk)
{
    return bits && o2n_nvn_range_bitmap(bits, NULL, base, bytes, chunk);
}

/* No chunk in an expanded block may become independently returnable
   while another attachment using the same block is still alive. */
static inline bool o2n_nvn_range_coalesce_lifetime(const uint64_t *returnable,
                                                  uint64_t base, O2nNvnRangeBounds bytes,
                                                  uint64_t chunk)
{
    return !o2n_nvn_range_marked(returnable, base, bytes, chunk);
}

static inline bool o2n_nvn_range_keep_expired(bool urgent, uint32_t frames, uint32_t fini_frame,
                                              uint64_t elapsed_ns)
{
    return frames - fini_frame >= (urgent ? 1u : 4u) ||
           elapsed_ns >= (urgent ? 100000000ull : 1000000000ull);
}

/* Only whole physical chunks inside the retired block can be given back. */
static inline O2nNvnRangeBounds o2n_nvn_range_full_chunks(O2nNvnRangeBounds bytes, uint64_t chunk)
{
    uint64_t mask = chunk - 1;
    return (O2nNvnRangeBounds){(bytes.lo + mask) & ~mask, bytes.hi & ~mask};
}

/* The interior has already been handled in whole chunks. Split the remaining
   complete pages at a chunk boundary, even when there is no interior. */
static inline unsigned o2n_nvn_cut_edges(O2nNvnRangeBounds pages, O2nNvnRangeBounds whole,
                                         O2nNvnRangeBounds edges[2])
{
    if (pages.lo >= pages.hi) {
        return 0;
    }
    if (whole.lo > whole.hi) {
        edges[0] = pages;
        return 1;
    }
    unsigned count = 0;
    if (pages.lo < whole.lo) {
        edges[count++] = (O2nNvnRangeBounds){pages.lo, whole.lo};
    }
    if (whole.hi < pages.hi) {
        edges[count++] = (O2nNvnRangeBounds){whole.hi, pages.hi};
    }
    return count;
}

/* A pool has cuts or has given back memory. Preserve the normal windows
   where they neither touch a cut nor need extra physical memory. */
static inline bool o2n_nvn_range_prefer_tight(uint64_t base, O2nNvnRangeBounds window,
                                             O2nNvnRangeBounds tight, O2nNvnRangeBounds cuts,
                                             uint64_t (*uncommitted)(uint64_t, uint64_t))
{
    return (cuts.lo < cuts.hi && o2n_nvn_range_overlaps(window, cuts)) ||
           uncommitted(base + window.lo, window.hi - window.lo) >
               uncommitted(base + tight.lo, tight.hi - tight.lo);
}

/* Expand only a proven ascending run. The caller still verifies residency,
   aliases, lifetimes, exclusions and pressure for the complete window. */
static inline uint64_t o2n_nvn_batch_cap(uint64_t cap, uint64_t end, uint64_t off,
                                         bool same, bool plain)
{
    if (!same || !plain || !cap || off < end || off - end > 65536 ||
        cap >= (1ull << NVN_RANGE_SHIFT)) {
        return cap;
    }
    return cap > (1ull << (NVN_RANGE_SHIFT - 1)) ? 1ull << NVN_RANGE_SHIFT : cap * 2;
}
