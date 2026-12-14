#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "o2n/nvn_ops.h"

static inline bool o2n_bind_boundary(uint32_t op)
{
    switch (op) {
    case OP_PROGRAM:
    case OP_TEX_POOL:
    case OP_SAMP_POOL:
    case OP_DISPATCH:
    case OP_DISPATCH_INDIRECT:
    case OP_BARRIER:
    case OP_WAIT:
    case OP_EVENT:
    case OP_UPDATE_UBO:
    case OP_PUSH_CONST:
    case OP_COPY_BUF:
    case OP_COPY_B2T:
    case OP_COPY_T2B:
    case OP_COPY_T2T:
        return true;
    default:
        return false;
    }
}

/* A slot is valid only in this queue, stage and binding class. Buffer
   sizes matter even when the game reuses the same GPU address. */
static inline bool o2n_bind_same(uint64_t addr, uint32_t size, uint64_t prev, uint32_t prev_size)
{
    return addr == prev && size == prev_size;
}

typedef struct {
    uint32_t ubo, sbuf, tex, img;
} O2nBindMasks;

static inline void o2n_bind_forget(O2nBindMasks *m)
{
    *m = (O2nBindMasks){0};
}

typedef struct {
    uint64_t empty, prev_empty, attachmentless, fold_live, gs_off, unshown, capture, eligible_pairs;
    uint64_t tiled, disabled, malformed;
} O2nRtStats;

/* Count both sides of consecutive pairs. Reasons can overlap. */
static inline void o2n_rt_count(O2nRtStats *s, bool empty, bool prev_empty, bool attachmentless,
                                bool fold, bool gs, bool hidden, bool capture, bool eligible)
{
    s->empty += empty;
    s->prev_empty += prev_empty;
    s->attachmentless += attachmentless;
    s->fold_live += fold;
    s->gs_off += gs;
    s->unshown += hidden;
    s->capture += capture;
    s->eligible_pairs += eligible;
}

/* Only a plain target bind can replace a pending one. Every other record,
   including unknown operations and list end, first consumes the pending bind.
   The payload lives in immutable command memory for this walk only. */
typedef struct {
    const void *record;
    uint32_t size;
} O2nPendingRt;

static inline O2nPendingRt o2n_rt_step(O2nPendingRt *pending, uint32_t op, const void *record,
                                       uint32_t size, uint64_t *skipped)
{
    O2nPendingRt prev = *pending;
    *pending = (O2nPendingRt){op == OP_RENDER_TARGETS ? record : 0, size};
    if (pending->record && prev.record) {
        (*skipped)++;
        prev.record = NULL;
    }
    return prev;
}
