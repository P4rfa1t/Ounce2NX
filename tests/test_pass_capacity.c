#include <assert.h>
#include <stddef.h>
#include "o2n/nvn_abi.h"
#include "o2n/nvn_ops.h"
#ifndef O2N_PT_SHAPES
#include "o2n/passtime.h"
_Static_assert(O2N_PT_SHAPES == 250u, "default pass table capacity");
#else
#include "o2n/passtime.h"
#endif

static void game_barrier_policy(void)
{
    const uint32_t writes[] = {
        OP_DRAW, OP_DRAW_IDX, OP_DRAW_INDIRECT, OP_DRAW_IDX_INDIRECT,
        OP_MULTI_DRAW_COUNT, OP_DISPATCH, OP_DISPATCH_INDIRECT, OP_COPY_BUF,
        OP_COPY_B2T, OP_COPY_T2B, OP_COPY_T2T, OP_CLEAR_COLOR, OP_CLEAR_DS,
        OP_CLEAR_TEX, OP_CLEAR_BUF, OP_RESOLVE, OP_RENDER_TARGETS, OP_PROGRAM,
        OP_TEXTURE, OP_IMAGE, OP_TEX_POOL, OP_SAMP_POOL, OP_FENCE, OP_WAIT,
        OP_EVENT, OP_TILED_CACHE, OP_VIEWPORTS, OP_UPDATE_UBO, OP_PUSH_CONST,
        OP_REPORT_VALUE, OP_COUNTER, NVN_OP_COUNT
    };
    for (unsigned i = 0; i < sizeof(writes) / sizeof(writes[0]); i++) {
        assert(!o2n_game_barrier_keeps(writes[i], false));
    }
    assert(o2n_game_barrier_keeps(OP_BARRIER, false));
    assert(o2n_game_barrier_keeps(OP_UBO, false));
    assert(o2n_game_barrier_keeps(OP_SSBO, false));
    assert(o2n_game_barrier_keeps(OP_BLEND, false));
    assert(o2n_game_barrier_keeps(OP_SCISSORS, false));
    assert(o2n_game_barrier_keeps(OP_STATE, true));
    assert(!o2n_game_barrier_keeps(OP_STATE, false));

    const O2nBarrierOrder order[] = {
        O2N_BARRIER_NONE, O2N_BARRIER_PRIMITIVES, O2N_BARRIER_FRAGMENTS,
        O2N_BARRIER_PRIMITIVES, O2N_BARRIER_TILES, O2N_BARRIER_PRIMITIVES,
        O2N_BARRIER_FRAGMENTS, O2N_BARRIER_PRIMITIVES
    };
    for (uint32_t bits = 0; bits < 0x200; bits++) {
        O2nGameBarrier b = o2n_game_barrier(bits, false);
        assert(b.order == ((bits & NVN_BARRIER_ORDER_INDIRECT_DATA)
                          ? O2N_BARRIER_FULL : order[bits & 7]));
        assert(b.inv == (bits >> 4)); /* NVN invalidate bits map one to one. */
        O2nGameBarrier extra = o2n_game_barrier(bits, true);
        assert(extra.order == b.order);
        assert(extra.inv == (b.inv | ((b.inv & 3) ? O2N_BARRIER_INV_L2 : 0)));

        O2nGameBarrier covered = b;
        O2nGameBarrier delta = o2n_game_barrier_delta(&covered, b, false);
        assert(delta.order == b.order && delta.inv == b.inv);
        assert(!covered.order && !covered.inv);
        delta = o2n_game_barrier_delta(NULL, b, true);
        assert(delta.order == b.order && delta.inv == b.inv);
        covered = b;
        delta = o2n_game_barrier_delta(&covered, b, true);
        if (b.order == O2N_BARRIER_FULL || b.order == O2N_BARRIER_TILES ||
            (b.inv & O2N_BARRIER_INV_L2)) {
            assert(delta.order == b.order && delta.inv == b.inv);
            assert(!covered.order && !covered.inv);
        } else {
            assert(!delta.order && !delta.inv);
        }
    }
    O2nGameBarrier covered = {0};
    O2nGameBarrier fragment = {O2N_BARRIER_FRAGMENTS, O2N_BARRIER_INV_IMAGE};
    O2nGameBarrier delta = o2n_game_barrier_delta(&covered, fragment, true);
    assert(delta.order == fragment.order && delta.inv == fragment.inv);
    delta = o2n_game_barrier_delta(&covered, (O2nGameBarrier){
        O2N_BARRIER_FRAGMENTS, O2N_BARRIER_INV_IMAGE | O2N_BARRIER_INV_SHADER}, true);
    assert(!delta.order && delta.inv == O2N_BARRIER_INV_SHADER);
    delta = o2n_game_barrier_delta(&covered, fragment, true);
    assert(!delta.order && !delta.inv);
    /* A stronger wait must repeat invalidations after the new ordering. */
    O2nGameBarrier primitive = {O2N_BARRIER_PRIMITIVES, O2N_BARRIER_INV_IMAGE};
    delta = o2n_game_barrier_delta(&covered, primitive, true);
    assert(delta.order == primitive.order && delta.inv == primitive.inv);
    delta = o2n_game_barrier_delta(&covered, fragment, true);
    assert(!delta.order && !delta.inv);
    delta = o2n_game_barrier_delta(&covered, (O2nGameBarrier){
        O2N_BARRIER_NONE, O2N_BARRIER_INV_SHADER}, true);
    assert(!delta.order && delta.inv == O2N_BARRIER_INV_SHADER);
    /* A draw, clear, copy, dispatch or list boundary resets coverage. */
    covered = (O2nGameBarrier){0};
    delta = o2n_game_barrier_delta(&covered, fragment, true);
    assert(delta.order == fragment.order && delta.inv == fragment.inv);
    /* A completed full writeback can cover a later lighter request. */
    covered = (O2nGameBarrier){O2N_BARRIER_FULL, O2N_BARRIER_INV_IMAGE |
                              O2N_BARRIER_INV_SHADER | O2N_BARRIER_INV_L2};
    delta = o2n_game_barrier_delta(&covered, fragment, true);
    assert(!delta.order && !delta.inv);
    delta = o2n_game_barrier_delta(&covered, primitive, false);
    assert(delta.order == primitive.order && delta.inv == primitive.inv);
    assert(!covered.order && !covered.inv);
}

static void barrier_sources(void)
{
    static O2nDrawTable dt;
    uint64_t ts[2 * O2N_DT_BARRIER_SOURCES + 2];
    uint16_t ent[2 * O2N_DT_BARRIER_SOURCES + 2];
    bool start[2 * O2N_DT_BARRIER_SOURCES + 2] = {true};
    unsigned n = 1;
    ts[0] = 100;
    ent[0] = O2N_DT_NONE;
    uint64_t sum = 0;
    for (unsigned i = 0; i < O2N_DT_BARRIER_SOURCES; i++) {
        ts[n] = ts[n - 1] + 1;
        ent[n++] = (uint16_t)(O2N_DT_BARRIER - i);
        ts[n] = ts[n - 1] + i + 2;
        ent[n++] = O2N_DT_NONE;
        sum += i + 2;
    }
    ts[n] = ts[n - 1] + 1;
    ent[n++] = O2N_DT_NONE;
    uint64_t busy;
    o2n_dt_init(&dt);
    assert(o2n_dt_charge(&dt, ts, ent, start, NULL, n, NULL, &busy));
    assert(busy == sum + O2N_DT_BARRIER_SOURCES + 1);
    assert(dt.outside[O2N_DT_OUT_BARRIER] == sum);
    for (unsigned i = 0; i < O2N_DT_BARRIER_SOURCES; i++) {
        assert(dt.barrier[i].count == 1 && dt.barrier[i].ticks == i + 2);
    }
    o2n_dt_reset(&dt, 0);
    for (unsigned i = 0; i < O2N_DT_BARRIER_SOURCES; i++) {
        assert(!dt.barrier[i].count && !dt.barrier[i].ticks);
    }
    ts[2] = 0;
    assert(o2n_dt_charge(&dt, ts, ent, start, NULL, n, NULL, &busy));
    assert(!dt.barrier[O2N_DT_BARRIER_RUNTIME].count);
    assert(dt.outside[O2N_DT_OUT_BARRIER] == sum - 2);
}

static void outside_passes(void)
{
    static O2nDrawTable dt;
    static O2nDrawPassSum sums[O2N_PT_SHAPES];
    o2n_dt_init(&dt);
    assert(o2n_dt_find(&dt, O2N_PT_SHAPES, 1, 2, 1) == O2N_DT_NONE);
    uint16_t draw = o2n_dt_find(&dt, 4, 1, 2, 1);
    uint64_t ts[] = {10, 12, 17, 20, 24, 30, 100, 103, 109, 110};
    uint16_t entries[] = {O2N_DT_NONE, draw, O2N_DT_CLEAR, O2N_DT_COPY,
                          O2N_DT_BARRIER, O2N_DT_NONE, O2N_DT_NONE, draw,
                          O2N_DT_NONE, O2N_DT_NONE};
    bool start[] = {true, false, false, false, false, false, true, false, false, false};
    uint64_t busy, all;
    assert(!o2n_dt_order(NULL, &draw, 1));
    assert(!o2n_dt_groups(&dt, true, NULL, 1));
    assert(!o2n_dt_charge(&dt, ts, entries, NULL, NULL, 10, NULL, &busy));
    assert(o2n_dt_charge(&dt, ts, entries, start, NULL, 10, NULL, &busy));
    assert(busy == 30 && dt.busy == 30);
    assert(o2n_dt_by_pass(&dt, sums, &all) == 1 && all == 11);
    assert(sums[0].draws == 2);
    assert(!o2n_dt_order(&dt, NULL, 1));
    assert(!o2n_dt_by_pass(&dt, NULL, &all));
    assert(dt.outside[O2N_DT_OUT_CLEAR] == 3);
    assert(dt.outside[O2N_DT_OUT_COPY] == 4);
    assert(dt.outside[O2N_DT_OUT_BARRIER] == 6);
    assert(dt.outside[O2N_DT_OUT_OTHER] == 6);
    o2n_dt_reset(&dt, 0);
    for (unsigned i = 0; i < O2N_DT_OUT_COUNT; i++) {
        assert(!dt.outside[i]);
    }
    /* An incomplete interior interval belongs to the unattributed total. */
    ts[2] = 0;
    assert(o2n_dt_charge(&dt, ts, entries, start, NULL, 10, NULL, &busy));
    assert(dt.outside[O2N_DT_OUT_OTHER] == 14 && dt.lost == 1);
    ts[9] = 0;
    assert(!o2n_dt_charge(&dt, ts, entries, start, NULL, 10, NULL, &busy));
    assert(!o2n_dt_charge(NULL, ts, entries, start, NULL, 10, NULL, &busy));
    assert(dt.frames == 1);
}

static void draw_wait_attribution(void)
{
    static O2nDrawTable dt;
    const uint16_t ent[] = {
        O2N_DT_QUEUE_WAIT, O2N_DT_NONE, O2N_DT_OP_WAIT, O2N_DT_BIG_SCRATCH_WAIT, O2N_DT_UPSCALE_WAIT,
        O2N_DT_RT_BIND, O2N_DT_VIEW_STATE, O2N_DT_QUERY, O2N_DT_NONE
    };
    const uint64_t ts[] = {100, 102, 200, 203, 207, 212, 218, 225, 233};
    const bool start[] = {true, false, true, false, false, false, false, false, false};
    const uint16_t pass[] = {O2N_PT_OTHER, 0, 3, 4, 3, 3, 4, O2N_PT_SHAPES, 4};
    uint64_t busy;
    o2n_dt_init(&dt);
    assert(o2n_dt_charge(&dt, ts, ent, start, pass, 9, NULL, &busy));
    assert(busy == 35); /* The 98 ticks between lists are excluded. */
    for (unsigned i = 0; i < 7; i++) {
        assert(dt.outside[O2N_DT_OUT_QUEUE_WAIT + i] == i + 2);
        assert(dt.outside_count[O2N_DT_OUT_QUEUE_WAIT + i] == 1);
    }
    assert(!dt.outside[O2N_DT_OUT_OTHER] && !dt.outside[O2N_DT_OUT_BARRIER]);
    assert(dt.pass_outside[O2N_PT_OTHER][O2N_DT_OUT_QUEUE_WAIT] == 2);
    assert(dt.pass_outside[3][O2N_DT_OUT_OP_WAIT] == 3);
    assert(dt.pass_outside[4][O2N_DT_OUT_BIG_SCRATCH_WAIT] == 4);
    assert(dt.pass_outside[3][O2N_DT_OUT_UPSCALE_WAIT] == 5);
    assert(dt.pass_outside[3][O2N_DT_OUT_RT_BIND] == 6);
    assert(dt.pass_outside[4][O2N_DT_OUT_VIEW_STATE] == 7);
    assert(!dt.pass_outside[4][O2N_DT_OUT_QUERY]);
    o2n_dt_reset(&dt, 0);
    assert(!dt.pass_outside[3][O2N_DT_OUT_OP_WAIT]);
    assert(!dt.outside_count[O2N_DT_OUT_OP_WAIT]);
    assert(!dt.outside_count[O2N_DT_OUT_BIG_SCRATCH_WAIT]);

    const uint16_t pairs[] = {
        o2n_dt_wait_pair(2, 1), o2n_dt_wait_pair(1, 1), o2n_dt_wait_pair(0, 1), O2N_DT_NONE
    };
    const bool pair_start[] = {true, false, false, false};
    const uint64_t pair_ts[] = {100, 109, 113, 120};
    const uint16_t pair_pass[] = {3, 4, 3, 0};
    assert(o2n_dt_wait_pair(O2N_DT_WAIT_QUEUES, 1) == O2N_DT_OP_WAIT);
    assert(o2n_dt_wait_pair(1, O2N_DT_WAIT_QUEUES) == O2N_DT_OP_WAIT);
    assert(o2n_dt_charge(&dt, pair_ts, pairs, pair_start, pair_pass, 4, NULL, &busy));
    assert(busy == 20 && dt.outside[O2N_DT_OUT_OP_WAIT] == 20);
    assert(dt.outside_count[O2N_DT_OUT_OP_WAIT] == 3);
    assert(dt.wait[2 * O2N_DT_WAIT_QUEUES + 1].ticks == 9);
    assert(dt.wait[O2N_DT_WAIT_QUEUES + 1].ticks == 4);
    assert(dt.wait[1].ticks == 7 && dt.wait[1].count == 1);
    assert(dt.pass_outside[3][O2N_DT_OUT_OP_WAIT] == 16);
    o2n_dt_reset(&dt, 0);
    assert(!dt.wait[1].ticks && !dt.wait[1].count);
}

static void replay_gaps(void)
{
    const uint64_t ts[] = {10, 20, 25, 30, 37, 40, 51, 60, 72, 80};
    const uint8_t kind[] = {
        O2N_PT_SUBMIT_START, O2N_PT_SUBMIT_END, O2N_PT_SUBMIT_START, O2N_PT_SUBMIT_END,
        O2N_PT_SUBMIT_START, O2N_PT_SUBMIT_END, O2N_PT_SUBMIT_START, O2N_PT_SUBMIT_END,
        O2N_PT_SUBMIT_START, O2N_PT_SUBMIT_END
    };
    const uint8_t from[] = {
        O2N_PT_FROM_SUBMIT, 0, O2N_PT_FROM_SPLIT | O2N_PT_FROM_UNSHOWN, 0,
        O2N_PT_FROM_SUBMIT, 0, O2N_PT_FROM_RESUME, 0, O2N_PT_FROM_SCENE, 0
    };
    uint64_t split, unshown, submit, resume, first;
    o2n_pt_gaps(ts, kind, from, 10, &split, &unshown, &submit, &resume, &first);
    assert(first == 10 && split == 5 && unshown == 5 && submit == 7 && resume == 23);
    assert(o2n_pt_scene_ticks(ts, kind, from, 10) == 12);
}

int main(void)
{
    draw_wait_attribution();
    replay_gaps();
    game_barrier_policy();
    barrier_sources();
    outside_passes();
    unsigned due = 0;
    for (unsigned f = 0; f < 2400; f++) {
        assert(!o2n_dt_due(false, f, 16));
        if (o2n_dt_due(true, f, 16)) {
            assert(f % 16 != 15);
            due++;
        }
    }
    assert(due == 16 && o2n_dt_due(true, 976, 16));
    static O2nDrawTable dt;
    dt.e[0] = (O2nDrawEnt){.used=true, .vs=1, .ps=4, .ticks=3, .draws=2};
    dt.e[1] = (O2nDrawEnt){.used=true, .vs=2, .ps=4, .ticks=5, .draws=1};
    dt.e[2] = (O2nDrawEnt){.used=true, .vs=1, .ps=5, .ticks=6};
    dt.e[3] = (O2nDrawEnt){.used=true, .ps=4, .ticks=100}; /* compute */
    O2nDrawGroup top[2];
    assert(o2n_dt_groups(&dt, false, top, 2) == 2);
    assert(top[0].key == 4 && top[0].ticks == 8 && top[0].draws == 3);
    assert(o2n_dt_groups(&dt, true, top, 1) == 1 && top[0].key == 1 && top[0].ticks == 9);
    assert(!o2n_dt_groups(&dt, true, NULL, 0));
    static O2nPassTable t;
    uint16_t order[O2N_PT_SHAPES];
    o2n_pt_init(NULL);
    o2n_pt_reset(NULL);
    assert(o2n_pt_find(&t, NULL, 1, 0) == O2N_PT_OTHER);
    assert(!o2n_pt_order(&t, NULL, O2N_PT_SHAPES));
    assert(!o2n_pt_runs(&t, NULL, NULL, NULL, 1));
    o2n_pt_init(&t);
    for (uint32_t i = O2N_PT_FIRST; i < O2N_PT_SHAPES; i++) {
        O2nPassShape shape = {.cs = i};
        assert(o2n_pt_find(&t, &shape, 1, 0) == i);
    }
    assert(o2n_pt_find(&t, &(O2nPassShape){.cs = O2N_PT_SHAPES}, 1, 0) == O2N_PT_OTHER);
    uint64_t ticks[] = {10, 12, 32, 62}, busy, end;
    uint32_t timed;
    uint8_t kind[] = {O2N_PT_SUBMIT_START, O2N_PT_BIND, O2N_PT_BIND, O2N_PT_SUBMIT_END};
    const uint16_t last = O2N_PT_SHAPES - 1;
    uint16_t ids[] = {0, last - 2, last - 1, last};
    assert(o2n_pt_charge(&t, ticks, kind, ids, 4, NULL, &busy, &end, &timed));
    assert(busy == 52 && end == 62 && timed == 1);
    assert(o2n_pt_order(&t, order, O2N_PT_SHAPES) == 3);
    assert(order[0] == last && order[1] == last - 1 && order[2] == last - 2);
    assert(t.e[last].ticks == 30 && !t.e[1].ticks);
    O2nPassReport m[] = {{0, 10}, {0, 12}, {0, 14}, {0, 0}};
    uint16_t pass[] = {last, last};
    bool copy[] = {true, false};
    assert(!o2n_pt_runs(&t, m, pass, copy, 2));
    m[3].ts = 19;
    m[2].ts = 11;
    assert(!o2n_pt_runs(&t, m, pass, copy, 2));
    assert(!t.e[last].copy_ticks && !t.e[last].draw_ticks);
    m[2].ts = 14;
    assert(o2n_pt_runs(&t, m, pass, copy, 2));
    assert(t.e[last].copy_ticks == 2 && t.e[last].draw_ticks == 5 && t.e[last].ticks == 30);
    o2n_pt_reset(&t);
    assert(!t.e[last].copy_ticks && !t.e[last].draw_ticks);
    o2n_pt_init(&t);
    O2nPassShape shape = {.w = 100, .h = 100, .ncolor = 1};
    uint32_t a = o2n_pt_find(&t, &shape, 1, 0);
    shape.w = shape.h = 120;
    uint32_t b = o2n_pt_find(&t, &shape, 1, 0);
    assert(a != b);
    assert(o2n_pt_find(&t, &shape, 2, 0) == b);
    assert(o2n_pt_bytes(960, 540, 1, 1, 1, 2) == 1036800);
    assert(o2n_pt_bytes(9, 7, 3, 4, 4, 16) == 288);
    assert(!o2n_pt_bytes(9, 7, 3, 0, 4, 16));
    t.e[a].copy_bytes = UINT64_C(1) << 33;
    t.e[b].copy_bytes = 8;
    t.e[a].copy_count[O2N_PT_CE] = 2;
    t.e[b].copy_count[O2N_PT_CE] = 1;
    t.e[a].copy_count[O2N_PT_JOINED] = 1;
    t.e[a].copy_ticks = 10;
    t.e[a].copy_pre = 3;
    t.e[a].copy_post = 2;
    t.e[b].copy_ticks = 20;
    t.e[b].copy_pre = 1;
    t.e[b].copy_post = 4;
    assert(o2n_pt_merge_sizes(&t, 2) == 1);
    assert(t.e[b].copy_bytes == (UINT64_C(1) << 33) + 8);
    assert(t.e[b].copy_count[O2N_PT_CE] == 3 && t.e[b].copy_count[O2N_PT_JOINED] == 1);
    assert(t.e[b].copy_ticks == 30 && t.e[b].copy_pre == 4 && t.e[b].copy_post == 6);
    o2n_pt_reset(&t);
    assert(!t.e[b].copy_bytes && !t.e[b].copy_count[O2N_PT_CE]);
    assert(!t.e[b].copy_ticks && !t.e[b].copy_pre && !t.e[b].copy_post);
    return 0;
}
