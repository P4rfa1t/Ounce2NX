#pragma once

/* Recorded command numbers, shared with the portable replay tests. */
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
    OP_PUSH_CONST,  /* nvnCommandBufferPush{Graphics,Compute}Constants: RecPushConst */
    OP_COUNT,
    OP_DEFER = OP_COUNT, /* runtime wrapper around a submit-time operand */
    NVN_OP_COUNT
};
