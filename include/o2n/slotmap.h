#pragma once

#include <stdint.h>

/* Caller serializes access. One bit per zero-based slot, initially clear.
   Return n if no slot below n is free, including a partial last word. */
static inline uint32_t o2n_slotmap_first(const uint64_t *map, uint32_t n)
{
    for (uint32_t base = 0; base < n; base += 64u) {
        uint64_t available = ~map[base / 64u];
        if (available) {
            uint32_t i = base + (uint32_t)__builtin_ctzll(available);
            return i < n ? i : n;
        }
    }
    return n;
}

static inline void o2n_slotmap_take(uint64_t *map, uint32_t i)
{
    map[i / 64u] |= UINT64_C(1) << (i % 64u);
}

static inline void o2n_slotmap_free(uint64_t *map, uint32_t i)
{
    map[i / 64u] &= ~(UINT64_C(1) << (i % 64u));
}
