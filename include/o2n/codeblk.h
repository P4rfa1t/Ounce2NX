#pragma once

/*
 * Shader code blocks (nvn_dk.c code_alloc, code_ahead): when the next block
 * is made at a present, and what a shader load tries when none is ready.
 *
 * EVT218 (Hyrule Field, Lon Lon Ranch): a burst of 196 shader loads in one
 * frame filled the block in use before a present saw it half full, so the
 * load made block 8 itself, at 0 MiB free: deko3d's allocation waited for
 * reclaim passes and packed chunks to go, 2004 ms; block 9 took 2969 ms.
 * The GPU arena had about 4 MiB free inside it then, in pieces.
 *
 * shader_code_ahead (o2n/config.h): off, half (EVT217: the next block once
 * the current one is half full) or on (one block is kept made ahead at all
 * times: a present makes it as soon as a load took the last one). A try
 * that found no room waits that many presents before the next one.
 *
 * shader_code_small: a load that finds no block made ahead first tries the
 * GPU arena without waiting for memory, a whole block and then halves of it
 * down to what the shader needs (o2n_codeblk_smaller); only when none fits
 * does it make a whole block the way that waits for memory.
 *
 * Portable: tested on the host (tests/codeblk.c).
 */

#include <stdbool.h>
#include <stdint.h>

#define O2N_CODE_AHEAD_OFF 0u
#define O2N_CODE_AHEAD_HALF 1u
#define O2N_CODE_AHEAD_ON 2u

/* Presents to skip after a try that found no room. */
#define O2N_CODE_AHEAD_SKIP_HALF 600u
#define O2N_CODE_AHEAD_SKIP_ON 60u

/* The smallest block a load tries without waiting (a shader larger than
   that gets its own size). */
#define O2N_CODE_SMALL_MIN (256u << 10)
/* Block sizes are multiples of this (deko3d's DK_MEMBLOCK_ALIGNMENT is
   4 KiB; 64 KiB keeps the arena's pieces few). */
#define O2N_CODE_GRAIN (64u << 10)

/* Whether a present makes the next block now: mode O2N_CODE_AHEAD_*, the
   current block's used and size bytes (size 0: none yet), a block already
   made ahead (spare), the presents still to skip. */
static inline bool o2n_codeblk_ahead_due(uint32_t mode, uint32_t used, uint32_t size, bool spare,
                                         uint32_t skip)
{
    if (mode == O2N_CODE_AHEAD_OFF || spare || !size || skip) {
        return false;
    }
    if (mode == O2N_CODE_AHEAD_HALF) {
        return (uint64_t)used * 2u >= size;
    }
    return true;
}

/* The presents to skip after a try that found no room, by mode. */
static inline uint32_t o2n_codeblk_ahead_skip(uint32_t mode)
{
    return mode == O2N_CODE_AHEAD_HALF ? O2N_CODE_AHEAD_SKIP_HALF : O2N_CODE_AHEAD_SKIP_ON;
}

/* need rounded up to O2N_CODE_GRAIN, 0 past 4 GiB. */
static inline uint32_t o2n_codeblk_round(uint32_t need)
{
    uint64_t r = ((uint64_t)need + O2N_CODE_GRAIN - 1u) & ~(uint64_t)(O2N_CODE_GRAIN - 1u);
    return r > 0xFFFFFFFFull ? 0u : (uint32_t)r;
}

/* The size a load tries after a block of bs bytes found no room, for a
   shader of need bytes (with deko3d's unusable tail): half of bs, not below
   O2N_CODE_SMALL_MIN nor below need (rounded to O2N_CODE_GRAIN); 0 when bs
   is that floor already. A sequence from a whole block never repeats a size
   and ends at the floor. */
static inline uint32_t o2n_codeblk_smaller(uint32_t bs, uint32_t need)
{
    uint32_t floor = o2n_codeblk_round(need);
    if (!floor) {
        return 0;
    }
    if (floor < O2N_CODE_SMALL_MIN) {
        floor = O2N_CODE_SMALL_MIN;
    }
    if (bs <= floor) {
        return 0;
    }
    uint32_t half = (bs / 2u) & ~(O2N_CODE_GRAIN - 1u);
    return half > floor ? half : floor;
}
