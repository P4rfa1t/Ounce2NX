#include <assert.h>
#include <stddef.h>
#include "o2n/replay_cache.h"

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
    O2nPendingRt p = {0};
    uint64_t skipped = 0;
    int a = 1, b = 2;
    assert(!o2n_rt_step(&p, OP_RENDER_TARGETS, &a, 8, &skipped).record);
    assert(!o2n_rt_step(&p, OP_RENDER_TARGETS, &b, 16, &skipped).record);
    O2nPendingRt final = o2n_rt_step(&p, 0, NULL, 0, &skipped);
    assert(skipped == 1 && final.record == &b && final.size == 16 && !p.record);
    /* Every intervening command, even an unknown one, consumes A first. */
    for (unsigned op = 0; op <= OP_COUNT; op++) {
        if (op == OP_RENDER_TARGETS) {
            continue;
        }
        assert(!o2n_rt_step(&p, OP_RENDER_TARGETS, &a, 8, &skipped).record);
        assert(o2n_rt_step(&p, op, &op, sizeof(op), &skipped).record == &a);
        assert(!o2n_rt_step(&p, OP_RENDER_TARGETS, &b, 8, &skipped).record);
        assert(o2n_rt_step(&p, 0, NULL, 0, &skipped).record == &b);
        assert(skipped == 1);
    }
    return 0;
}
