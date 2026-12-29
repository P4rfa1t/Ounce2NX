#pragma once

#include <stdint.h>

/* Cleans the data cache over [p, p + n): a picture read lands in the game's
   memory, which the GPU reads next (one title's movie player copies it into
   textures with no flush of its own; a Switch 2's decoder output needs none).
   Game threads make no libnx calls, so not armDCacheFlush. */
static inline void o2n_video_clean(const void *p, uint64_t n)
{
    uintptr_t a = (uintptr_t)p & ~(uintptr_t)63, end = (uintptr_t)p + n;
    for (; a < end; a += 64) {
        __asm__ volatile("dc cvac, %0" ::"r"(a) : "memory");
    }
    __asm__ volatile("dsb ish" ::: "memory");
}
