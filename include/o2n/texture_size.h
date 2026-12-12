#pragma once

#include <stdint.h>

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
