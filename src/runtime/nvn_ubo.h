#pragma once

#include <deko3d.h>
#include <stdbool.h>

static inline uint16_t o2n_ubo_slot_bit(uint32_t index, uint32_t base)
{
    uint32_t slot = index - base;
    return slot < 16 ? (uint16_t)(1u << slot) : 0;
}

/* The extent is replay state. An unaligned binding still gets staged on
   every use by emit_bindings, even when its extent has not changed. */
static inline bool o2n_ubo_shadow_set(uint64_t extent[2], uint64_t addr, uint64_t size)
{
    if (!extent || (extent[0] == addr && extent[1] == size)) {
        return false;
    }
    extent[0] = addr;
    extent[1] = size;
    return true;
}

/* Wrap only before the first allocation of a use. Later allocations may
   take dedicated slots, so no two live ring extents overlap. */
static inline bool o2n_ubo_ring_take(uint32_t *cursor, uint32_t capacity, uint32_t size,
                                    bool first, uint32_t *offset)
{
    if (!cursor || !offset || !size || size > DK_UNIFORM_BUF_MAX_SIZE) {
        return false;
    }
    uint32_t aligned = (size + DK_UNIFORM_BUF_ALIGNMENT - 1) & ~(DK_UNIFORM_BUF_ALIGNMENT - 1);
    if (aligned > capacity || *cursor > capacity || (*cursor & (DK_UNIFORM_BUF_ALIGNMENT - 1))) {
        return false;
    }
    uint32_t pos = *cursor;
    if (aligned > capacity - pos) {
        if (!first) {
            return false;
        }
        pos = 0;
    }
    *offset = pos;
    *cursor = pos + aligned;
    return true;
}

/* A single pair of barriers orders the previous users and GPU source
   writes before the copies, then the copies before the draw or dispatch. */
static inline bool o2n_ubo_stage_copy(DkCmdBuf cb, DkBufExtents *e, DkGpuAddr dst, bool *pending)
{
    if (!cb || !e || !pending || !dst || dst == DK_GPU_ADDR_INVALID ||
        (dst & (DK_UNIFORM_BUF_ALIGNMENT - 1)) || !e->addr ||
        e->addr == DK_GPU_ADDR_INVALID || !e->size || e->size > DK_UNIFORM_BUF_MAX_SIZE ||
        e->addr > UINT64_MAX - e->size) {
        return false;
    }
    uint32_t aligned = (e->size + DK_UNIFORM_BUF_ALIGNMENT - 1) & ~(DK_UNIFORM_BUF_ALIGNMENT - 1);
    if (dst > UINT64_MAX - aligned) {
        return false;
    }
    if (!*pending) {
        dkCmdBufBarrier(cb, DkBarrier_Full, 0);
        *pending = true;
    }
    dkCmdBufCopyBuffer(cb, e->addr, dst, e->size);
    e->addr = dst;
    e->size = aligned;
    return true;
}

static inline void o2n_ubo_stage_finish(DkCmdBuf cb, bool pending)
{
    if (cb && pending) {
        dkCmdBufBarrier(cb, DkBarrier_Full, DkInvalidateFlags_Shader);
    }
}

/* PushData addresses the real bytes without programming a CB selector.
   The recorder splits updates at 0x7000 and checks the original bounds. */
static inline void o2n_ubo_update(DkCmdBuf cb, DkGpuAddr addr, uint32_t extent, uint32_t off,
                                  uint32_t size, const void *data)
{
    if (!cb || !addr || addr == DK_GPU_ADDR_INVALID || !data || !size ||
        off > extent || size > extent - off ||
        addr > UINT64_MAX - extent) {
        return;
    }
    if (addr & (DK_UNIFORM_BUF_ALIGNMENT - 1)) {
        dkCmdBufBarrier(cb, DkBarrier_Full, 0);
        dkCmdBufPushData(cb, addr + off, data, size);
        dkCmdBufBarrier(cb, DkBarrier_Full, DkInvalidateFlags_Shader);
    } else {
        dkCmdBufPushConstants(cb, addr, extent, off, size, data);
    }
}
