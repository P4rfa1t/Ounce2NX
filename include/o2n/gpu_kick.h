#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint32_t entries, increments, accepted_fence;
    bool active, refused;
} O2nGpuKick;

static inline bool o2n_gpu_kick_begin(O2nGpuKick *batch, uint32_t entries,
                                     uint32_t increments, uint32_t accepted_fence)
{
    if (batch->active || !entries) {
        return false;
    }
    *batch = (O2nGpuKick){entries, increments, accepted_fence, true, false};
    return true;
}

static inline bool o2n_gpu_kick_matches(const O2nGpuKick *batch, uint32_t entries,
                                       uint32_t increments, uint32_t accepted_fence)
{
    return batch->active && batch->entries == entries && batch->increments == increments &&
           batch->accepted_fence == accepted_fence;
}

/* Only the driver's explicit whole-batch refusal authorizes discarding
   entries. An ambiguous result keeps the batch and its storage sealed. */
static inline bool o2n_gpu_kick_rollback(O2nGpuKick *batch, uint32_t *entries,
                                        uint32_t *increments, uint32_t accepted_fence)
{
    if (!batch->refused || !o2n_gpu_kick_matches(batch, *entries, *increments, accepted_fence)) {
        return false;
    }
    *entries = 0;
    *increments = 0;
    batch->active = false;
    return true;
}
