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

/* Without lazy memory: the start of the range at the top of the alias region
 * [alias, alias + size) that the runtime keeps for its own svcMapPhysicalMemory
 * mappings (its GPU arena and video memory), `keep` bytes ending at the
 * region's end rounded down to `step` (a power of two). The alias region the
 * game sees then ends at the returned start (gate.c). 0 when there is no
 * region, keep is 0, or the range would take more than half the region. */
static inline uint64_t o2n_alias_keep_start(uint64_t alias, uint64_t size, uint64_t step,
                                            uint64_t keep)
{
    uint64_t end = (alias + size) & ~(step - 1);
    if (!size || !keep || end <= alias || end - alias < 2 * keep) {
        return 0;
    }
    return end - keep;
}
