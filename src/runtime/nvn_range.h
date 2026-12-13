#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "o2n/nvn_abi.h"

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
#define O2N_NVN_LARGE_POOL_MIN (32ull << 20)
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
   any covered chunk was marked when querying, or marks all when setting. */
static inline bool o2n_nvn_range_bitmap(const uint64_t *bits, uint64_t *mark, uint64_t base,
                                        O2nNvnRangeBounds bytes, uint64_t chunk)
{
    if (bytes.lo >= bytes.hi) {
        return false;
    }
    uint64_t head = base & (chunk - 1);
    uint64_t first = (head + bytes.lo) / chunk;
    uint64_t last = (head + bytes.hi - 1) / chunk;
    for (uint64_t w = first / 64; w <= last / 64; w++) {
        uint64_t lo = w == first / 64 ? first % 64 : 0;
        uint64_t hi = w == last / 64 ? last % 64 : 63;
        uint64_t mask = o2n_nvn_range_word_mask(lo, hi);
        if (mark) {
            mark[w] |= mask;
        } else if (bits[w] & mask) {
            return true;
        }
    }
    return false;
}

static inline void o2n_nvn_range_mark(uint64_t *bits, uint64_t base, O2nNvnRangeBounds bytes,
                                      uint64_t chunk)
{
    o2n_nvn_range_bitmap(NULL, bits, base, bytes, chunk);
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
