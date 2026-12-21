#pragma once

#include <stdint.h>

/* Recognize the rewriter's 32-bit SWPAL while PC is in its exclusive loop.
   The base and source registers are live there, including when one also
   receives the result after the loop. The caller checks the readable window.
   Return the base register and the value register of the exchange. */
static inline int o2n_stall_swap(const uint32_t *pc, unsigned *source)
{
    for (int i = 0; i <= 2; i++) {
        const uint32_t *p = pc - i;
        unsigned rn = (p[0] >> 5) & 31, old = p[0] & 31, status = (p[1] >> 16) & 31;
        unsigned rs = p[1] & 31;
        if (rn >= 29 || rs >= 29 || (p[0] & ~1023u) != 0x885ffc00u ||
            (p[1] & ~0x1f03ffu) != 0x8800fc00u || ((p[1] >> 5) & 31) != rn ||
            p[2] != (0x35ffffc0u | status)) {
            continue;
        }

        if (p[-1] == (0xa9bf7fe0u | status)) { /* stp xStatus, xzr, [sp, #-16]! */
            if (p[3] != (0xf84107e0u | status) || (p[4] >> 26) != 5) {
                continue;
            }
        } else {
            /* An aliased result uses a saved scratch register for the old value. */
            unsigned pair = (status << 10) | old;
            unsigned result = p[3] & 31;
            if (p[-1] != (0xa9bf03e0u | pair) ||
                (p[3] & ~31u) != (0x2a0003e0u | (old << 16)) ||
                (result != rn && result != rs) || p[4] != (0xa8c103e0u | pair) ||
                (p[5] >> 26) != 5) {
                continue;
            }
        }
        *source = rs;
        return (int)rn;
    }
    return -1;
}

static inline int o2n_stall_shared_swap(uint64_t a, uint64_t b, uint64_t previous)
{
    return a && a == b && a == previous;
}

/* Compare CPU time with elapsed time, independently of frame rate. */
static inline uint64_t o2n_stall_busy_ns(uint64_t prior, uint64_t cpu, uint64_t elapsed)
{
    return elapsed && cpu > elapsed * 9 / 10 ? prior + elapsed : 0;
}

static inline int o2n_stall_static_busy(uint64_t hot, uint64_t still)
{
    return hot > 10000000000ull && still > 10000000000ull;
}
