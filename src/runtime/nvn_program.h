#pragma once

#include <stddef.h>
#include <stdint.h>
#include <deko3d.h>

/* Slot zero is an explicit unbind. A later partial shader bind leaves every
   stage outside its mask untouched, so disable live optional stages here,
   before bind_program returns without a program to load. deko3d cannot
   disable vertex. draw_ready rejects draws with no vertex program. */
static inline void o2n_nvn_program_slots(DkCmdBuf cb, uint32_t mask, uint32_t slot,
                                         uint32_t *slots, uint8_t *over, uint8_t *gs_off)
{
    uint32_t disable = 0;
    for (uint32_t todo = mask & DkStageFlag_GraphicsMask; todo; todo &= todo - 1u) {
        uint32_t st = (uint32_t)__builtin_ctz(todo);
        uint32_t bit = 1u << st;
        if (!slot && slots[st] && st != DkStage_Vertex) {
            disable |= bit;
        }
        slots[st] = slot;
        over[st] = 0;
    }
    if (!slot && (mask & DkStageFlag_Geometry) && *gs_off) {
        /* A folded draw already disabled geometry. Cancel its restore. */
        disable &= ~DkStageFlag_Geometry;
        *gs_off = 0;
    }
    if (disable) {
        dkCmdBufBindShaders(cb, disable, NULL, 0);
    }
}
