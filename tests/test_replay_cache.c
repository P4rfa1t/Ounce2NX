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
}

int main(void)
{
    const uint32_t edges[] = {OP_PROGRAM, OP_TEX_POOL, OP_SAMP_POOL, OP_DISPATCH,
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
    assert(o2n_bind_same(256, 16, 256, 16));
    assert(!o2n_bind_same(256, 16, 256, 32));
    assert(!o2n_bind_same(256, 16, 512, 16));

    O2nRtStats stats = {0};
    o2n_rt_count(&stats, false, true, true, false, false, false, false, false);
    o2n_rt_count(&stats, false, false, false, false, false, false, false, true);
    assert(stats.prev_empty == 1 && !stats.empty && stats.attachmentless == 1);
    assert(stats.eligible_pairs == 1 && !stats.capture && !stats.gs_off);
    test_rt_sequences();
    test_rt_guards();
    return 0;
}
