#pragma once

#include <stdint.h>

/* The heap occupies the top of the kernel alias region. Optional side
 * mappings and compression storage extend the hidden suffix downwards. */
static inline uint64_t o2n_alias_end(uint64_t heap, uint64_t side, uint64_t arena)
{
    return arena ? arena : (side ? side : heap);
}

/* GetInfo(28) is the extra tail included in GetInfo(3). The SDK subtracts
 * it before building its allocator. Only report the part still visible. */
static inline uint64_t o2n_alias_extra(uint64_t size, uint64_t visible, uint64_t extra)
{
    uint64_t normal = extra < size ? size - extra : 0;
    return visible > normal ? visible - normal : 0;
}
