#pragma once
#include "lab.h"

static inline unsigned o2n_lab_density(unsigned sec, unsigned mode)
{
    static const unsigned mix[] = {15, 45, 75, 100, 60, 90};
    if (mode == LAB_RAW) return 100;
    if (mode == LAB_EDGE) return 90;
    if (mode == LAB_HOT) return 35;
    return mode >= LAB_RAW ? mix[(sec / 15) % 6] : 20;
}

/* Independent word values allow a fast spot check after a demand restore. */
static inline uint32_t o2n_lab_word(uint32_t seed, unsigned k)
{
    uint32_t x = seed + k * 0x9e3779b9u;
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    return x ^ (x >> 16);
}

static inline void o2n_lab_fill(volatile uint32_t *p, uint32_t seed, unsigned percent)
{
    unsigned end = 3 + 1020 * percent / 100;
    p[2] = 0;
    for (unsigned k = 3; k < end; k++) p[k] = o2n_lab_word(seed, k);
}

static inline bool o2n_lab_verify(const volatile uint32_t *p, uint32_t seed, unsigned percent, unsigned dirty)
{
    unsigned count = 1020 * percent / 100;
    if (p[2] != dirty) return false;
    if (!count) return true;
    unsigned k = 3 + seed % count;
    return p[k] == o2n_lab_word(seed, k) && p[2 + count] == o2n_lab_word(seed, 2 + count);
}
