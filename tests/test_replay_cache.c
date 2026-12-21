#include <assert.h>
#include <stddef.h>
#include "o2n/replay_cache.h"

typedef struct {
    O2nPendingRt pending;
    O2nRtPolicy policy;
    uint64_t skipped;
    unsigned count;
    uint32_t ops[4];
    bool attachmentless[4];
    const void *records[4];
} Trace;

static const int empty = 0, a = 1, b = 2;

static void emit(void *ctx, uint32_t op, const void *record, uint32_t size)
{
    Trace *t = ctx;
    assert(!t->pending.record && t->count < 4);
    if (op == OP_RENDER_TARGETS) {
        assert(size == sizeof(int));
        t->policy.attachmentless = record == &empty;
    }
    t->ops[t->count] = op;
    t->records[t->count] = record;
    t->attachmentless[t->count++] = t->policy.attachmentless;
}

static void step(Trace *t, uint32_t op, const int *record)
{
    bool defer = o2n_rt_defer(t->policy, op == OP_RENDER_TARGETS);
    o2n_rt_step(&t->pending, op, record, sizeof(int), defer, &t->skipped, emit, t);
}

static void test_rt_sequences(void)
{
    const Trace start = {.policy.enabled = true};
    Trace t = start;
    step(&t, OP_RENDER_TARGETS, &empty);
    assert(!t.count && !t.policy.attachmentless && t.pending.record == &empty);
    step(&t, OP_RENDER_TARGETS, &b);
    o2n_rt_flush(&t.pending, emit, &t);
    assert(t.skipped == 1 && t.count == 1 && t.records[0] == &b);

    t = start;
    step(&t, OP_RENDER_TARGETS, &a);
    step(&t, OP_RENDER_TARGETS, &empty);
    step(&t, OP_RENDER_TARGETS, &b);
    o2n_rt_flush(&t.pending, emit, &t);
    assert(t.skipped == 2 && t.count == 1 && t.records[0] == &b);

    /* Includes draws, clears, barriers, copies, markers and unknown ops. */
    for (unsigned op = 0; op <= OP_COUNT; op++) {
        if (op == OP_RENDER_TARGETS) {
            continue;
        }
        t = start;
        step(&t, OP_RENDER_TARGETS, &empty);
        step(&t, op, NULL);
        assert(t.count == 2 && t.records[0] == &empty && t.ops[1] == op);
        assert(t.attachmentless[0] && t.attachmentless[1]);
        step(&t, OP_RENDER_TARGETS, &b);
        assert(!t.skipped && t.count == 3 && t.records[2] == &b && !t.attachmentless[2]);
    }

    t = start;
    step(&t, OP_RENDER_TARGETS, &empty);
    step(&t, OP_RENDER_TARGETS, &empty);
    step(&t, OP_DRAW, NULL);
    assert(t.skipped == 1 && t.count == 2 && t.records[0] == &empty);
    assert(t.ops[1] == OP_DRAW && t.attachmentless[1]);

    t = start;
    step(&t, OP_RENDER_TARGETS, &empty);
    o2n_rt_flush(&t.pending, emit, &t);
    o2n_rt_flush(&t.pending, emit, &t);
    assert(!t.skipped && t.count == 1 && t.attachmentless[0] && !t.pending.record);
}

static void test_rt_guards(void)
{
    const O2nRtPolicy guards[] = {
        {0}, {.enabled = true, .tiled = true}, {.enabled = true, .capture = true},
        {.enabled = true, .fold_live = true}, {.enabled = true, .gs_off = true},
        {.enabled = true, .unshown = true}, {.enabled = true, .attachmentless = true},
    };
    assert(!o2n_rt_defer((O2nRtPolicy){.enabled = true}, false));
    for (size_t i = 0; i < sizeof(guards) / sizeof(guards[0]); i++) {
        Trace t = {.policy = guards[i]};
        step(&t, OP_RENDER_TARGETS, &empty);
        assert(t.count == 1 && t.attachmentless[0] && !t.pending.record);
        step(&t, OP_RENDER_TARGETS, &b);
        assert(t.count == 2 && !t.skipped && !t.attachmentless[1]);
    }
    Trace t = {.policy.enabled = true};
    o2n_rt_count(NULL, false, false, false, false, false, false, false, false);
    o2n_rt_flush(NULL, emit, &t);
    o2n_rt_step(NULL, OP_DRAW, NULL, 0, false, NULL, emit, &t);
    assert(t.count == 1);
    step(&t, OP_RENDER_TARGETS, &a);
    o2n_rt_flush(&t.pending, NULL, &t);
    assert(t.pending.record == &a && t.count == 1);
    o2n_rt_step(&t.pending, OP_RENDER_TARGETS, &b, sizeof(b), true, NULL, emit, &t);
    o2n_rt_flush(&t.pending, emit, &t);
    assert(t.count == 2 && t.records[1] == &b);
    assert(!o2n_replay_words_fit(0, 0, 4));
    assert(!o2n_replay_words_fit(8, 1, 4));
    assert(!o2n_replay_words_fit(16, 2, 8));
    assert(!o2n_replay_words_fit(16, 1, 0));
    assert(!o2n_replay_words_fit(16, UINT32_MAX, 4));
    assert(o2n_replay_words_fit(16, 2, 4));
}

int main(void)
{
    const uint32_t edges[] = {OP_TEX_POOL, OP_SAMP_POOL, OP_DISPATCH,
                              OP_DISPATCH_INDIRECT, OP_BARRIER, OP_WAIT, OP_EVENT,
                              OP_UPDATE_UBO, OP_PUSH_CONST, OP_COPY_BUF, OP_COPY_T2T,
                              OP_COPY_B2T, OP_COPY_T2B};
    for (size_t i = 0; i < sizeof(edges) / sizeof(edges[0]); i++) {
        O2nBindMasks m = {1, 2, 4, 8};
        assert(o2n_bind_boundary(edges[i]));
        o2n_bind_forget(&m);
        assert(!(m.ubo | m.sbuf | m.tex | m.img));
    }
    assert(!o2n_bind_boundary(OP_DRAW));
    assert(!o2n_bind_boundary(OP_PROGRAM));
    assert(o2n_bind_same(256, 16, 256, 16));
    assert(!o2n_bind_same(256, 16, 256, 32));
    assert(!o2n_bind_same(256, 16, 512, 16));
    /* Same address with a new size needs a bind; returning to the emitted
       extent cancels a pending bind. A submit/held-state reset loses proof. */
    assert(o2n_vbuf_bind_needed(0, 4, 256, 16, 256, 16));
    assert(!o2n_vbuf_bind_needed(4, 4, 256, 16, 256, 16));
    assert(o2n_vbuf_bind_needed(4, 4, 256, 32, 256, 16));
    assert(o2n_vbuf_bind_needed(4, 4, 512, 16, 256, 16));
    assert(!o2n_vbuf_bind_needed(4, 4, 0, 0, 0, 0));
    assert(o2n_vbuf_bind_needed(0, 4, 0, 0, 0, 0));
    /* An earlier acquire only proves signals of that semaphore and queue
       lifetime, including older publications around 32-bit wrap. */
    const O2nFenceAcquire acquired = {1, 10, 2, 1};
    assert(o2n_fence_acquired(&acquired, acquired));
    assert(o2n_fence_acquired(&acquired, (O2nFenceAcquire){1, 9, 2, UINT32_MAX}));
    assert(!o2n_fence_acquired(&acquired, (O2nFenceAcquire){1, 11, 2, 1}));
    assert(!o2n_fence_acquired(&acquired, (O2nFenceAcquire){1, 9, 2, 2}));
    assert(!o2n_fence_acquired(&acquired, (O2nFenceAcquire){2, 9, 2, 1}));
    assert(!o2n_fence_acquired(&acquired, (O2nFenceAcquire){1, 9, 3, 1}));
    assert(!o2n_fence_acquired(&acquired, (O2nFenceAcquire){0}));
    assert(!o2n_fence_acquired(NULL, acquired));
    O2nBindMasks descriptor_change = {1, 2, 4, 8};
    o2n_bind_forget_descriptors(&descriptor_change);
    assert(descriptor_change.ubo == 1 && descriptor_change.sbuf == 2);
    assert(!descriptor_change.tex && !descriptor_change.img);
    o2n_bind_forget_descriptors(NULL);
    o2n_bind_forget(NULL);
    O2nRtStats stats = {0};
    o2n_rt_count(&stats, false, true, true, false, false, false, false, false);
    o2n_rt_count(&stats, false, false, false, false, false, false, false, true);
    assert(stats.prev_empty == 1 && !stats.empty && stats.attachmentless == 1);
    assert(stats.eligible_pairs == 1 && !stats.capture && !stats.gs_off);
    test_rt_sequences();
    test_rt_guards();
    return 0;
}
