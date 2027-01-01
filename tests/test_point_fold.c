#include "o2n/gsfold.h"

#include <assert.h>

int main(void)
{
    O2nGsFold e = {.key = 1, .flags = O2N_GSFOLD_MASK | O2N_GSFOLD_RELATIVE,
                   .nmask = 5, .code = {O2N_GSF_CONST, 63, 0, 0, 0}};
    uint8_t vp[16];
    uint16_t layer[16];
    uint32_t mask;
    assert(o2n_gsfold_valid(&e));
    assert(o2n_gsfold_copies(0, 0, true, 63, 6, vp, layer) == 0);
    assert(o2n_gsfold_run(e.code, e.nmask, 0, 0, &mask));
    assert(o2n_point_fold(&e, mask, 0, 63, 6, true, true, false, vp, layer));
    for (unsigned k = 0; k < 6; k++) {
        assert(vp[k] == k && layer[k] == k);
        assert(!o2n_point_fold(&e, mask ^ (1u << k), 0, 63, 6, true, true, false, vp, layer));
        assert(!o2n_point_fold(&e, mask, 0, 63 ^ (1u << k), 6, true, true, false, vp, layer));
    }
    assert(!o2n_point_fold(&e, 0, 0, 63, 6, true, true, false, vp, layer));
    assert(!o2n_point_fold(&e, mask, 1, 63, 6, true, true, false, vp, layer));
    assert(!o2n_point_fold(&e, mask, 0, 63, 7, true, true, false, vp, layer));
    assert(!o2n_point_fold(&e, mask, 0, 63, 6, false, true, false, vp, layer));
    assert(!o2n_point_fold(&e, mask, 0, 63, 6, true, false, false, vp, layer));
    assert(!o2n_point_fold(&e, mask, 0, 63, 6, true, true, true, vp, layer));
    assert(!o2n_point_fold(0, mask, 0, 63, 6, true, true, false, vp, layer));
    e.flags = O2N_GSFOLD_MASK;
    assert(!o2n_point_fold(&e, mask, 0, 63, 6, true, true, false, vp, layer));
}
