#pragma once

#include <stdbool.h>
#include <stdint.h>

/* A hot pool must not cancel an unrelated cold candidate in the same bucket. */
static inline void o2n_gpu_cancel_slot(uint64_t *candidate, uint32_t slot)
{
    uint64_t token = __atomic_load_n(candidate, __ATOMIC_ACQUIRE);
    if ((uint32_t)token == slot) {
        __atomic_compare_exchange_n(candidate, &token, 0, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
    }
}

/* Reject wrapped or empty spans before comparing pool and backing ranges. */
static inline bool o2n_gpu_span_valid(uint64_t base, uint64_t size)
{
    return size && size <= UINT64_MAX - base;
}

static inline bool o2n_gpu_span_contains(uint64_t base, uint64_t size,
                                         uint64_t addr, uint64_t length)
{
    return o2n_gpu_span_valid(base, size) && o2n_gpu_span_valid(addr, length) &&
           addr >= base && addr - base < size && length <= size - (addr - base);
}

static inline bool o2n_gpu_span_overlaps(uint64_t base, uint64_t size,
                                         uint64_t addr, uint64_t length)
{
    return o2n_gpu_span_valid(base, size) && o2n_gpu_span_valid(addr, length) &&
           base < addr + length && addr < base + size;
}
