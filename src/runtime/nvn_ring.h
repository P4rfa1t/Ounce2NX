#pragma once

#include <stdbool.h>
#include <stdint.h>

#define O2N_RING_BLOCK (256u << 10)
#define O2N_RING_START (4u << 10)

/* Only a list's first allocation can be small. An add-memory callback
   may require the whole block. Never rewind an unfinished recording. */
static inline uint32_t o2n_ring_room(uint32_t used, bool recording, bool retired, bool first)
{
    if (recording) {
        return 0;
    }
    uint32_t size = first ? O2N_RING_START : O2N_RING_BLOCK;
    return retired || used <= O2N_RING_BLOCK - size ? size : 0;
}

/* A reused timestamp slot proves completion of its old owner. Only use
   this ordering inside a half-range of the queue's sequence counter. */
static inline bool o2n_ring_completed(uint32_t seq, uint32_t completed)
{
    return completed && completed - seq - 1 < (1u << 31);
}
