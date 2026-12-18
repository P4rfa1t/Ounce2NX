#include <assert.h>
#include <stddef.h>
#include "o2n/passtime.h"

int main(void)
{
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
    o2n_pt_init(&t);
    for (uint32_t i = O2N_PT_FIRST; i < O2N_PT_SHAPES; i++) {
        O2nPassShape shape = {.cs = i};
        assert(o2n_pt_find(&t, &shape, 1, 0) == i);
    }
    assert(o2n_pt_find(&t, &(O2nPassShape){.cs = 999}, 1, 0) == O2N_PT_OTHER);
    uint64_t ticks[] = {10, 12, 32, 62}, busy, end;
    uint32_t timed;
    uint8_t kind[] = {O2N_PT_SUBMIT_START, O2N_PT_BIND, O2N_PT_BIND, O2N_PT_SUBMIT_END};
    uint16_t ids[] = {0, 255, 256, 513};
    assert(o2n_pt_charge(&t, ticks, kind, ids, 4, NULL, &busy, &end, &timed));
    assert(busy == 52 && end == 62 && timed == 1);
    assert(o2n_pt_order(&t, order, O2N_PT_SHAPES) == 3);
    assert(order[0] == 513 && order[1] == 256 && order[2] == 255);
    assert(t.e[513].ticks == 30 && !t.e[1].ticks);
    O2nPassReport m[] = {{0, 10}, {0, 12}, {0, 14}, {0, 0}};
    uint16_t pass[] = {513, 513};
    bool copy[] = {true, false};
    assert(!o2n_pt_runs(&t, m, pass, copy, 2));
    m[3].ts = 19;
    m[2].ts = 11;
    assert(!o2n_pt_runs(&t, m, pass, copy, 2));
    assert(!t.e[513].copy_ticks && !t.e[513].draw_ticks);
    m[2].ts = 14;
    assert(o2n_pt_runs(&t, m, pass, copy, 2));
    assert(t.e[513].copy_ticks == 2 && t.e[513].draw_ticks == 5 && t.e[513].ticks == 30);
    o2n_pt_reset(&t);
    assert(!t.e[513].copy_ticks && !t.e[513].draw_ticks);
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
