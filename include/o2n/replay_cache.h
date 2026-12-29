#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include "o2n/spanset.h"
#include "o2n/nvn_ops.h"
#include "o2n/nvn_pack.h"
#include "o2n/vstates.h"

/* Time one occurrence per group of 16 for each opcode. Vary the position
   to avoid always measuring the same binding in a repeating sequence.
   The first occurrence of each window is always sampled. */
static inline bool o2n_replay_sample(uint64_t index)
{
    uint32_t group = (uint32_t)(index >> 4);
    return (index & 15u) == ((group * UINT32_C(2654435769)) >> 28);
}

/* CPU binding shadows or register setters only. Viewports may upload
   constants, descriptor pools bind GPU addresses and barriers must join. */
static inline bool o2n_copy_state(uint32_t op)
{
    return op == OP_UBO || op == OP_SSBO || op == OP_SCISSORS || op == OP_DEPTH_RANGES;
}

static inline bool o2n_bind_boundary(uint32_t op)
{
    switch (op) {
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

/* Pending vertex binds can be replaced, even by the last emitted extent.
   An invalid hardware slot must be sent before it can be compared again. */
static inline bool o2n_vbuf_bind_needed(uint32_t valid, uint32_t bit, uint64_t addr,
                                         uint32_t size, uint64_t sent, uint32_t sent_size)
{
    return !(valid & bit) || !o2n_bind_same(addr, size, sent, sent_size);
}

/* One producer's internal semaphore, acquired earlier in this consumer's
   command stream. The monotonically published signal serial prevents a
   wrapped semaphore value or a recycled queue from certifying newer work. */
typedef struct {
    uintptr_t semaphore;
    uint64_t serial;
    uint32_t epoch, value;
} O2nFenceAcquire;

static inline bool o2n_fence_acquired(const O2nFenceAcquire *a, O2nFenceAcquire want)
{
    return a && want.semaphore && want.serial && a->semaphore == want.semaphore &&
           a->epoch == want.epoch && a->serial >= want.serial &&
           (int32_t)(a->value - want.value) >= 0;
}

typedef struct {
    uint32_t ubo, sbuf, tex, img;
} O2nBindMasks;

static inline void o2n_bind_forget(O2nBindMasks *m)
{
    if (m) {
        *m = (O2nBindMasks){0};
    }
}

/* Changing a descriptor set or invalidating caches does not change the
   graphics constant/storage buffer register bindings. Revalidate extents
   on the next draw, but retain their emitted values for comparison. */
static inline void o2n_bind_forget_descriptors(O2nBindMasks *m)
{
    if (m) {
        m->tex = m->img = 0;
    }
}

typedef struct {
    uint64_t empty, prev_empty, attachmentless, fold_live, gs_off, unshown, capture, eligible_pairs;
    uint64_t tiled, disabled, malformed;
} O2nRtStats;

/* Count both sides of consecutive pairs. Reasons can overlap. */
static inline void o2n_rt_count(O2nRtStats *s, bool empty, bool prev_empty, bool attachmentless,
                                bool fold, bool gs, bool hidden, bool capture, bool eligible)
{
    if (!s) {
        return;
    }
    s->empty += empty;
    s->prev_empty += prev_empty;
    s->attachmentless += attachmentless;
    s->fold_live += fold;
    s->gs_off += gs;
    s->unshown += hidden;
    s->capture += capture;
    s->eligible_pairs += eligible;
}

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
    if (pending && emit && pending->record) {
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
    if (!emit) {
        return;
    }
    if (pending && record && op == OP_RENDER_TARGETS && defer) {
        if (pending->record && skipped) {
            (*skipped)++;
        }
        *pending = (O2nPendingRt){record, size};
        return;
    }
    o2n_rt_flush(pending, emit, ctx);
    emit(ctx, op, record, size);
}

/* Inline records have an eight-byte header followed by count items. */
static inline bool o2n_replay_words_fit(uint32_t size, uint32_t count, uint32_t stride)
{
    return size >= 8 && stride && count <= (size - 8) / stride;
}

/* The record counts descriptors, while the intern table counts words. */
static inline bool o2n_replay_vstate_fit(uint32_t op, uint32_t size, uint32_t count, uint32_t id)
{
    const uint32_t per = op == OP_VSTREAM ? 2 : 1;
    if (!id) {
        return o2n_replay_words_fit(size, count, per * sizeof(uint32_t));
    }
    return size >= 8 && id < O2N_VSTATES && count && count <= O2N_VSTATE_WORDS / per &&
           o2n_vstate(id)->n == count * per;
}

/* A service-thread memo of an indexed span. The writer can mark the set
   incomplete without changing its sequence; never use cached hits then.
   Range and lifetime checks at the caller still apply to the returned span. */
typedef struct {
    O2nSpan span;
    uint32_t seq;
} O2nReplaySpan;

static inline int o2n_replay_span_find(const O2nSpanSet *set, O2nReplaySpan *memo,
                                      uint64_t addr, O2nSpan *out)
{
    uint32_t seq = __atomic_load_n(&set->seq, __ATOMIC_ACQUIRE);
    if (!(seq & 1) && memo->seq == seq && addr >= memo->span.lo && addr < memo->span.hi &&
        !__atomic_load_n(&set->lost, __ATOMIC_ACQUIRE) &&
        seq == __atomic_load_n(&set->seq, __ATOMIC_ACQUIRE)) {
        *out = memo->span;
        return 1;
    }
    int result = o2n_spanset_find_span(set, addr, out);
    if (result == 1 && !(seq & 1) && seq == __atomic_load_n(&set->seq, __ATOMIC_ACQUIRE) &&
        !__atomic_load_n(&set->lost, __ATOMIC_ACQUIRE)) {
        memo->span = *out;
        memo->seq = seq;
    }
    return result;
}

/* Interned states are immutable until the game ends. For inline records
   (including a full interning table), compare the actual words as before. */
static inline bool o2n_replay_vstate_same(uint32_t id, uint32_t sent_id,
                                         uint32_t n, uint32_t sent_n,
                                         const uint32_t *words, const uint32_t *sent,
                                         uint32_t per)
{
    return n == sent_n && ((id && id < O2N_VSTATES && id == sent_id) ||
                          !memcmp(words, sent, n * per * sizeof(*words)));
}

/* These records affect only binding shadows or vertex registers. They
   do not consume pending target, compute or copy writes. */
static inline bool o2n_replay_binding_record(uint32_t op)
{
    return op == OP_UBO || op == OP_SSBO || op == OP_VBUF ||
           op == OP_VATTRIB || op == OP_VSTREAM;
}
