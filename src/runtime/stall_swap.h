#pragma once

#include <stdint.h>

/* Recognize the rewriter's 32-bit SWPAL loop, including the successful
   result move, from any of the four commonly sampled instructions.
   Return the base register and the value register of the exchange. */
static inline int o2n_stall_swap(const uint32_t *pc, unsigned *source)
{
    for (int i = 0; i <= 3; i++) {
        const uint32_t *p = pc - i;
        unsigned rn = (p[0] >> 5) & 31, old = p[0] & 31, status = (p[1] >> 16) & 31;
        if (rn < 29 && (p[0] & ~1023u) == 0x885ffc00u &&
            (p[1] & ~0x1f03ffu) == 0x8800fc00u && ((p[1] >> 5) & 31) == rn &&
            p[2] == (0x35ffffc0u | status) &&
            (p[3] & ~31u) == (0x2a0003e0u | (old << 16)) && (p[1] & 31) < 29) {
            *source = p[1] & 31;
            return (int)rn;
        }
    }
    return -1;
}

static inline int o2n_stall_shared_swap(uint64_t a, uint64_t b, uint64_t previous)
{
    return a && a == b && a == previous;
}
