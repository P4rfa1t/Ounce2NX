#pragma once

#include <stdbool.h>
#include <stdint.h>

/* Split texture/sampler handles in two std140 vec4s. Do not search arbitrary
   uniform words for plausible descriptor indices. */
static inline bool o2n_scene_handle(const uint32_t cb[16], uint32_t *id, uint32_t *sampler)
{
    if (!cb[8] || cb[8] >= (1u << 20) || (cb[12] & 0xfffffu)) {
        return false;
    }
    *id = cb[8];
    *sampler = cb[12] >> 20;
    return true;
}

/* The vertex transform selects a source rectangle. The fragment shader's
   texel size and half-texel clamps must independently describe that rectangle.
   Compare in texels so padding and viewport changes cannot be mistaken for
   a change to the allocation. */
static inline bool o2n_scene_rect(const float vs[12], const float ps[6],
                                  uint32_t tw, uint32_t th, uint32_t bw, uint32_t bh,
                                  uint32_t w, uint32_t h)
{
    if (w < 32 || h < 32 || w > bw || h > bh || bw >= tw || bh >= th ||
        (uint64_t)w * th > (uint64_t)(h + 2u) * tw ||
        (uint64_t)w * th < (uint64_t)(h - 2u) * tw) {
        return false;
    }
    for (unsigned i = 0; i < 2; i++) {
        float dst = (float)(i ? th : tw), tex = (float)(i ? bh : bw);
        float active = (float)(i ? h : w);
        if (!(vs[i] == dst && vs[2 + i] == 0 && vs[4 + i] == active && vs[6 + i] == 0 &&
              vs[8 + i] * dst >= 0.99999f && vs[8 + i] * dst <= 1.00001f &&
              vs[10 + i] * tex >= 0.99999f && vs[10 + i] * tex <= 1.00001f &&
              ps[i] * tex >= 0.99999f && ps[i] * tex <= 1.00001f &&
              ps[2 + i] * tex >= 0.49f && ps[2 + i] * tex <= 0.51f &&
              ps[4 + i] * tex >= active - 0.51f && ps[4 + i] * tex <= active - 0.49f)) {
            return false;
        }
    }
    return true;
}
