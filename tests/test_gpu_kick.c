#include "o2n/gpu_kick.h"

#include <assert.h>

int main(void)
{
    O2nGpuKick batch = {0};
    uint32_t entries = 4, increments = 2, accepted_fence = 19;
    assert(!o2n_gpu_kick_begin(&batch, 0, increments, accepted_fence));
    assert(o2n_gpu_kick_begin(&batch, entries, increments, accepted_fence));
    assert(!o2n_gpu_kick_begin(&batch, 164, 82, accepted_fence));
    assert(o2n_gpu_kick_matches(&batch, entries, increments, accepted_fence));
    assert(!o2n_gpu_kick_rollback(&batch, &entries, &increments, accepted_fence));
    assert(entries == 4 && increments == 2 && batch.active);

    batch.refused = true;
    assert(!o2n_gpu_kick_rollback(&batch, &entries, &increments, accepted_fence + 1));
    assert(entries == 4 && increments == 2 && batch.active);
    assert(o2n_gpu_kick_rollback(&batch, &entries, &increments, accepted_fence));
    assert(entries == 0 && increments == 0 && !batch.active && accepted_fence == 19);
    assert(!o2n_gpu_kick_rollback(&batch, &entries, &increments, accepted_fence));
    assert(o2n_gpu_kick_begin(&batch, 2, 1, accepted_fence));
    assert(!batch.refused);
}
