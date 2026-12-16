#pragma once

#include <deko3d.h>
#include <stdbool.h>

/* A destination belongs to one hardware binding on one physical queue.
   A full barrier protects its previous reader and orders GPU writes to
   the source. Copy only the declared range, even at the end of a map. */
static inline bool o2n_ubo_stage(DkCmdBuf cb, DkBufExtents *e, DkGpuAddr dst)
{
    if (!dst || (dst & (DK_UNIFORM_BUF_ALIGNMENT - 1)) || !e->addr || !e->size ||
        e->size > DK_UNIFORM_BUF_MAX_SIZE) {
        return false;
    }
    dkCmdBufBarrier(cb, DkBarrier_Full, 0);
    dkCmdBufCopyBuffer(cb, e->addr, dst, e->size);
    dkCmdBufBarrier(cb, DkBarrier_Full, DkInvalidateFlags_Shader);
    e->addr = dst;
    e->size = (e->size + DK_UNIFORM_BUF_ALIGNMENT - 1) & ~(DK_UNIFORM_BUF_ALIGNMENT - 1);
    return true;
}

/* PushData addresses the real bytes without programming a CB selector.
   The recorder splits updates at 0x7000 and checks the original bounds. */
static inline void o2n_ubo_update(DkCmdBuf cb, DkGpuAddr addr, uint32_t extent, uint32_t off,
                                  uint32_t size, const void *data)
{
    if (addr & (DK_UNIFORM_BUF_ALIGNMENT - 1)) {
        dkCmdBufBarrier(cb, DkBarrier_Full, 0);
        dkCmdBufPushData(cb, addr + off, data, size);
        dkCmdBufBarrier(cb, DkBarrier_Full, DkInvalidateFlags_Shader);
    } else {
        dkCmdBufPushConstants(cb, addr, extent, off, size, data);
    }
}
