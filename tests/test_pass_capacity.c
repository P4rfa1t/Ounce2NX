#include <assert.h>
#include <stddef.h>
#include "o2n/passtime.h"

int main(void)
{
    static O2nPassTable t;
    uint16_t order[O2N_PT_SHAPES];
    o2n_pt_init(&t);
    for (uint32_t i = 2; i < O2N_PT_SHAPES; i++) {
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
    return 0;
}
