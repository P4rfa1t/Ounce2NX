#pragma once

#include <stdint.h>

/* Use the first mip that fits, bounded by the last available level.
 * Keep NPOT assets at full resolution until the source mip offsets and
 * GOB geometry are verified. Matching deko3d chain sizes alone cannot
 * establish that Switch 2 asset data has the expected layout. */
static inline uint32_t o2n_texture_mip_cut(uint32_t w, uint32_t h, uint32_t levels,
                                           uint32_t limit)
{
    if (!limit || !w || !h || (w & (w - 1)) || (h & (h - 1))) {
        return 0;
    }
    uint32_t side = w > h ? w : h;
    uint32_t cut = 0;
    while (side > limit && cut + 1 < levels) {
        side >>= 1;
        cut++;
    }
    return cut;
}
