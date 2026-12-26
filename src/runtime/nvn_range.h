#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "o2n/gpu_cold_pool.h"
#include "o2n/nvn_abi.h"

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
/* Blind initialization-time offers cost an nvmap even for never-used
   pools. Keep the experiment opt-in until a predictor proves useful. */
#ifndef O2N_NVN_SPECULATIVE_PREMAP
#define O2N_NVN_SPECULATIVE_PREMAP 0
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

/* One service writer. A physical unmap announces itself before scanning the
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
        if (lo && lo < addr + size && addr < __atomic_load_n(&p->pins[i].hi, __ATOMIC_SEQ_CST)) {
            return true;
        }
    }
    return false;
}

static inline unsigned o2n_nvn_pin(O2nPremapPins *p, uint64_t addr, uint64_t size)
{
    for (unsigned i = 0; i < O2N_NVN_PREMAP_COUNT; i++) {
        if (!__atomic_load_n(&p->pins[i].lo, __ATOMIC_SEQ_CST)) {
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
