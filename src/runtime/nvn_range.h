#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "o2n/nvn_abi.h"

#define NVN_RANGE_SHIFT 21 /* 2 MiB lookup slots and default windows */
#define NVN_RANGE_TEXTURE_SHIFT 18 /* 256 KiB windows in pools with capped textures */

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
