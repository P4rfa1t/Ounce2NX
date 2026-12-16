#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <deko3d.h>

typedef struct {
    unsigned rgb_nz, a_nz, amin, amax;
} O2nUiGrid;

static inline void o2n_ui_sample(O2nUiGrid *g, uint32_t rgba)
{
    unsigned a = rgba >> 24;
    g->rgb_nz += (rgba & 0x00ffffffu) != 0;
    g->a_nz += a != 0;
    if (a < g->amin) {
        g->amin = a;
    }
    if (a > g->amax) {
        g->amax = a;
    }
}

typedef enum {
    UI_OFF, UI_BASE, UI_FULL, UI_BARRIERS, UI_STATE, UI_PROGRAM, UI_RASTER,
    UI_OUTPUT, UI_TARGETS, UI_READBACK, UI_IDLE, UI_COUNT
} O2nUiTrial;

/* Two sweeps in opposite orders. Six presents per trial, then twelve ordinary
   presents. Only the second triplet adds pass counters to isolated trials. */
static inline O2nUiTrial o2n_ui_trial(bool enabled, uint64_t n)
{
    if (!enabled || n < 240) {
        return UI_OFF;
    }
    bool reverse = n >= 720;
    uint64_t d = n - (reverse ? 720 : 240);
    if (d / 18 >= UI_COUNT - 1 || d % 18 >= 6) {
        return UI_OFF;
    }
    return (O2nUiTrial)(reverse ? UI_COUNT - 1 - d / 18 : 1 + d / 18);
}

static inline bool o2n_ui_measured(uint64_t n)
{
    return o2n_ui_trial(true, n) && (n - (n >= 720 ? 720 : 240)) % 18 >= 3;
}

static inline bool o2n_ui_capture(uint64_t present)
{
    return present == 66 || present == 900;
}

static inline bool o2n_ui_probe(bool diagnostics, uint64_t present)
{
    return diagnostics && o2n_ui_capture(present);
}

/* Sample recovery after a black capture without repeating the control draw. */
static inline bool o2n_ui_followup(uint64_t trigger, uint64_t present)
{
    uint64_t elapsed = present - trigger;
    return present > trigger && (elapsed == 30 || elapsed == 90 || elapsed == 180);
}

/* The first writer sample is the center. Keep the remaining 4x4 cell centers. */
static inline DkImageRect o2n_ui_point(DkImageRect area, unsigned i)
{
    unsigned x = i ? 2 * (i % 4) + 1 : 4;
    unsigned y = i ? 2 * (i / 4) + 1 : 4;
    return (DkImageRect){area.x + x * area.width / 8, area.y + y * area.height / 8,
                         area.z, 1, 1, 1};
}

/* The transfer engines do not sample through a texture descriptor. Write
   the scanout alpha explicitly, independent of the source format or filter. */
static inline void o2n_ui_opaque(DkCmdBuf cb, const DkImageView *screen, DkScissor extent)
{
    dkCmdBufBindRenderTargets(cb, &screen, 1, NULL);
    dkCmdBufSetScissors(cb, 0, &extent, 1);
    dkCmdBufClearColorFloat(cb, 0, DkColorMask_A, 0, 0, 0, 1);
}

static inline void o2n_ui_marker(DkCmdBuf cb, const DkImageView *screen)
{
    DkScissor corner = {0, 0, 160, 160};
    dkCmdBufBindRenderTargets(cb, &screen, 1, NULL);
    dkCmdBufSetScissors(cb, 0, &corner, 1);
    dkCmdBufClearColorFloat(cb, 0, DkColorMask_RGBA, 1, 0, 1, 1);
}

static inline bool o2n_ui_override(bool enabled, bool window, bool blending, DkBlendState *b)
{
    if (!enabled || !window || !blending || b->srcColorBlendFactor != DkBlendFactor_DstAlpha ||
        b->dstColorBlendFactor != DkBlendFactor_InvDstAlpha || b->colorBlendOp != DkBlendOp_Add) {
        return false;
    }
    b->srcColorBlendFactor = DkBlendFactor_One;
    b->dstColorBlendFactor = DkBlendFactor_Zero;
    b->srcAlphaBlendFactor = DkBlendFactor_Zero;
    b->dstAlphaBlendFactor = DkBlendFactor_One;
    b->alphaBlendOp = DkBlendOp_Add;
    return true;
}
