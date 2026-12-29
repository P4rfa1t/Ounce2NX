#pragma once

#include <stdint.h>

/* One allocator, concurrent releases of distinct owned slots. Acquire
   pairs with release before reusing storage. Atomic bit updates preserve
   concurrent frees in the same word. One bit per zero-based slot, initially clear.
   Return n if no slot below n is free, including a partial last word. */
static inline uint32_t o2n_slotmap_first(const uint64_t *map, uint32_t n)
{
    for (uint64_t base = 0; base < n; base += 64u) {
        uint64_t available = ~__atomic_load_n(&map[base / 64u], __ATOMIC_ACQUIRE);
        if (available) {
            uint32_t i = base + (uint32_t)__builtin_ctzll(available);
            return i < n ? i : n;
        }
    }
    return n;
}

/* Earliest word worth scanning, initially zero. A release lowers the
   bound after clearing the bit. Only the allocator can raise it, by
   exchanging before the scan so concurrent releases cannot be lost. */
static inline void o2n_slotmap_note(uint32_t *first_word, uint32_t slot)
{
    uint32_t word = slot / 64u;
    uint32_t old = __atomic_load_n(first_word, __ATOMIC_RELAXED);
    /* Publish even an unchanged bound so the allocator acquires the
       preceding bit clear, or the exchange wins and we lower it again. */
    while (!__atomic_compare_exchange_n(first_word, &old, old < word ? old : word, true,
                                        __ATOMIC_RELEASE, __ATOMIC_RELAXED)) {
    }
}

static inline uint32_t o2n_slotmap_next(const uint64_t *map, uint32_t n, uint32_t *first_word)
{
    uint32_t word = __atomic_exchange_n(first_word, n / 64u + (n % 64u != 0), __ATOMIC_ACQ_REL);
    if (word >= n / 64u + (n % 64u != 0)) {
        return n;
    }
    uint32_t base = word * 64u;
    uint32_t slot = base + o2n_slotmap_first(map + word, n - base);
    /* Retry this word even if the caller fails to allocate the block. */
    if (slot < n) {
        o2n_slotmap_note(first_word, slot);
    }
    return slot;
}

static inline void o2n_slotmap_take(uint64_t *map, uint32_t i)
{
    __atomic_fetch_or(&map[i / 64u], UINT64_C(1) << (i % 64u), __ATOMIC_RELAXED);
}

static inline void o2n_slotmap_free(uint64_t *map, uint32_t i)
{
    __atomic_fetch_and(&map[i / 64u], ~(UINT64_C(1) << (i % 64u)), __ATOMIC_RELEASE);
}
