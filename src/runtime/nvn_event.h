#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <deko3d.h>

/* A bottom signal follows all the producer's work. On queues that need
   explicit publication, drain and write back before releasing the word
   from the command processor, where the other queue acquires it. */
static inline void o2n_event_signal(DkCmdBuf cb, const DkVariable *var, uint32_t value,
                                    uint32_t mode, DkPipelinePos pos, bool ordered)
{
    if (ordered && pos == DkPipelinePos_Bottom) {
        dkCmdBufBarrier(cb, DkBarrier_Full, DkInvalidateFlags_L2Cache);
        pos = DkPipelinePos_Top;
    }
    dkCmdBufSignalVariable(cb, var, mode ? DkVarOp_Add : DkVarOp_Set, value, pos);
}
