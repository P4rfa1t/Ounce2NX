#pragma once

#include <stdbool.h>
#include <stdint.h>
/* Recorded commands shared with the portable replay tests. */
enum {
    OP_RENDER_TARGETS = 1,
    OP_VIEWPORTS,
    OP_DEPTH_RANGES,
    OP_SCISSORS,
    OP_CLEAR_COLOR,
    OP_CLEAR_DS,
    OP_PROGRAM,
    OP_UBO,
    OP_SSBO,
    OP_TEXTURE,
    OP_IMAGE,
    OP_VBUF,
    OP_VATTRIB,
    OP_VSTREAM,
    OP_BLEND,
    OP_COLOR,
    OP_CHMASK,
    OP_DEPTH_STENCIL,
    OP_POLYGON,
    OP_MULTISAMPLE,
    OP_TEX_POOL,
    OP_SAMP_POOL,
    OP_DRAW,
    OP_DRAW_IDX,
    OP_DRAW_INDIRECT,
    OP_DRAW_IDX_INDIRECT,
    OP_DISPATCH,
    OP_BARRIER,
    OP_FENCE,
    OP_WAIT,
    OP_COPY_BUF,
    OP_COPY_B2T,
    OP_COPY_T2T,
    OP_PRIM_RESTART,
    OP_PATCH_SIZE,
    OP_POLY_OFFSET,
    OP_STENCIL,
    OP_RAST_DISCARD,
    OP_COUNTER,
    OP_DEPTH_BOUNDS,
    OP_TILED_CACHE, /* nvnCommandBufferSetTiledCacheAction / TileSize */
    OP_UNSUPPORTED, /* a command the replay cannot do: payload names it */
    OP_COPY_T2B,    /* nvnCommandBufferCopyTextureToBuffer */
    OP_STATE,       /* small dynamic state: RecWords, words[0] an ST_* */
    OP_CLEAR_TEX,   /* nvnCommandBufferClearTexture{,i,ui}: RecClearTex */
    OP_DISPATCH_INDIRECT, /* nvnCommandBufferDispatchComputeIndirect: RecBuffer addr */
    OP_UPDATE_UBO,  /* nvnCommandBufferUpdateUniformBuffer: RecUpdateUbo */
    OP_REPORT_VALUE, /* nvnCommandBufferReportValue: RecBuffer (slot = value, addr) */
    OP_RESOLVE,     /* nvnCommandBuffer{,Tiled}Downsample{,TextureView}: RecResolve */
    OP_EVENT,       /* nvnCommandBufferSignalEvent / WaitEvent: RecEvent */
    OP_CLEAR_BUF,   /* nvnCommandBufferClearBuffer: RecClearBuf */
    OP_MULTI_DRAW_COUNT, /* nvnCommandBufferMultiDraw{Arrays,Elements}IndirectCount */
    OP_SEP_TEXTURE, /* nvnCommandBufferBindSeparateTexture(s): RecHandle */
    OP_SEP_SAMPLER, /* nvnCommandBufferBindSeparateSampler(s): RecHandle */
    OP_COUNT
};

/* An empty unbind is replaceable until emitted. Once attachmentless,
   always execute the transition back through the normal bind path. */
typedef struct {
    bool enabled, tiled, capture, unshown, attachmentless, fold_live, gs_off;
} O2nRtPolicy;

static inline bool o2n_rt_defer(O2nRtPolicy p, bool valid)
{
    return valid && p.enabled && !p.tiled && !p.capture && !p.unshown &&
           !p.attachmentless && !p.fold_live && !p.gs_off;
}

/* The payload lives in immutable command memory for this walk only. */
typedef struct {
    const void *record;
    uint32_t size;
} O2nPendingRt;

typedef void (*O2nRtEmit)(void *, uint32_t, const void *, uint32_t);

static inline void o2n_rt_flush(O2nPendingRt *pending, O2nRtEmit emit, void *ctx)
{
    if (pending->record) {
        O2nPendingRt prev = *pending;
        *pending = (O2nPendingRt){0};
        emit(ctx, OP_RENDER_TARGETS, prev.record, prev.size);
    }
}

/* Every intervening record, including an unknown op, consumes the bind first. */
static inline void o2n_rt_step(O2nPendingRt *pending, uint32_t op, const void *record,
                               uint32_t size, bool defer, uint64_t *skipped,
                               O2nRtEmit emit, void *ctx)
{
    if (op == OP_RENDER_TARGETS && defer) {
        if (pending->record) {
            (*skipped)++;
        }
        *pending = (O2nPendingRt){record, size};
        return;
    }
    o2n_rt_flush(pending, emit, ctx);
    emit(ctx, op, record, size);
}
