#pragma once

#include <stdint.h>

/* One allocator, concurrent releases of distinct owned slots. Acquire
   pairs with release before reusing storage. Atomic bit updates preserve
   concurrent frees in the same word. One bit per zero-based slot, initially clear.
   Return n if no slot below n is free, including a partial last word. */
static inline uint32_t o2n_slotmap_first(const uint64_t *map, uint32_t n)
{
    for (uint32_t base = 0; base < n; base += 64u) {
        uint64_t available = ~__atomic_load_n(&map[base / 64u], __ATOMIC_ACQUIRE);
        if (available) {
            uint32_t i = base + (uint32_t)__builtin_ctzll(available);
            return i < n ? i : n;
        }
    }
    return n;
}

static inline void o2n_slotmap_take(uint64_t *map, uint32_t i)
{
    __atomic_fetch_or(&map[i / 64u], UINT64_C(1) << (i % 64u), __ATOMIC_RELAXED);
}

static inline void o2n_slotmap_free(uint64_t *map, uint32_t i)
{
    __atomic_fetch_and(&map[i / 64u], ~(UINT64_C(1) << (i % 64u)), __ATOMIC_RELEASE);
}
