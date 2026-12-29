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

static void test_vertex_records(uint32_t op, uint32_t per)
{
    const uint32_t words[O2N_VSTATE_WORDS] = {32, 1, 16, 0};
    const uint32_t count = 2;
    const uint32_t size = 8 + count * per * sizeof(uint32_t);
    const uint32_t id = o2n_vstate_id(words, count * per);
    assert(id);
    assert(o2n_replay_vstate_fit(op, size, count, 0));
    assert(!o2n_replay_vstate_fit(op, size - 1, count, 0));
    assert(!o2n_replay_vstate_fit(op, 8, count, 0));
    assert(o2n_replay_vstate_fit(op, 8, 0, 0));
    assert(o2n_replay_vstate_fit(op, 8, count, id));
    assert(!o2n_replay_vstate_fit(op, 7, count, id));
    assert(!o2n_replay_vstate_fit(op, 8, count + 1, id));
    assert(!o2n_replay_vstate_fit(op, 8, 0, id));
    assert(!o2n_replay_vstate_fit(op, 8, count, O2N_VSTATES));
    assert(!o2n_replay_vstate_fit(op, 8, count, O2N_VSTATES - 1));
    assert(!o2n_replay_vstate_fit(op, 8, UINT32_MAX, id));
    const uint32_t full = o2n_vstate_id(words, O2N_VSTATE_WORDS);
    assert(full && o2n_replay_vstate_fit(op, 8, O2N_VSTATE_WORDS / per, full));
}

static void test_span_memo(void)
{
    static O2nSpanSet spans;
    O2nReplaySpan memo = {0};
    O2nSpan span;
    assert(o2n_replay_span_find(&spans, &memo, 0x1010, &span) == 0);
    assert(o2n_spanset_add(&spans, 0x1000, 0x1800, 1, 7));
    assert(o2n_spanset_add(&spans, 0x1800, 0x2000, 2, 9));
    assert(o2n_replay_span_find(&spans, &memo, 0x1010, &span) == 1 && span.tag == 1);
    assert(o2n_replay_span_find(&spans, &memo, 0x17ff, &span) == 1 && span.aux == 7);
    assert(o2n_replay_span_find(&spans, &memo, 0x1800, &span) == 1 && span.tag == 2);
    assert(o2n_replay_span_find(&spans, &memo, 0x2000, &span) == 0);

    /* Reusing a GPU address must invalidate its cached owner and offset. */
    assert(o2n_spanset_remove(&spans, 0x1800, 2));
    assert(o2n_spanset_add(&spans, 0x1800, 0x2000, 3, 11));
    assert(o2n_replay_span_find(&spans, &memo, 0x1800, &span) == 1 &&
           span.tag == 3 && span.aux == 11);
    uint32_t seq = spans.seq;
    /* An overlap sets lost without advancing seq. Previously cached hits
       must take the same no-answer path as the underlying span index. */
    assert(!o2n_spanset_add(&spans, 0x1900, 0x2100, 4, 0));
    assert(spans.seq == seq);
    assert(o2n_replay_span_find(&spans, &memo, 0x1800, &span) == -1);
    o2n_spanset_clear(&spans);
    assert(o2n_replay_span_find(&spans, &memo, 0x1800, &span) == 0);
    assert(o2n_spanset_add(&spans, 0x1800, 0x2800, 5, 13));
    assert(o2n_replay_span_find(&spans, &memo, 0x1800, &span) == 1 && span.tag == 5);
}

static void test_binding_records(void)
{
    for (uint32_t op = 0; op <= OP_COUNT; op++) {
        assert(o2n_replay_binding_record(op) ==
               (op == OP_UBO || op == OP_SSBO || op == OP_VBUF ||
                op == OP_VATTRIB || op == OP_VSTREAM));
    }
    const uint32_t words[] = {32, 0, 16, 1};
    const uint32_t changed[] = {32, 0, 16, 2};
    uint32_t id = o2n_vstate_id(words, 4);
    uint32_t other = o2n_vstate_id(changed, 4);
    assert(id && other && id != other);
    assert(o2n_replay_vstate_same(id, id, 2, 2, words, words, 2));
    assert(!o2n_replay_vstate_same(id, id, 2, 1, words, words, 2));
    assert(!o2n_replay_vstate_same(id, other, 2, 2, words, changed, 2));
    assert(o2n_replay_vstate_same(0, id, 2, 2, words, words, 2));
    assert(!o2n_replay_vstate_same(0, 0, 2, 2, words, changed, 2));
    assert(!o2n_replay_vstate_same(UINT32_MAX, UINT32_MAX, 2, 2, words, changed, 2));
}

int main(void)
{
    test_span_memo();
    test_binding_records();
    test_vertex_records(OP_VATTRIB, 1);
    test_vertex_records(OP_VSTREAM, 2);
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
