/* Link with src/common/vdec_core.c. */
#include "o2n/vdec_core.h"
#include "vdec_priv.h"
#include <assert.h>

int main(void)
{
    O2nVdCore c;
    O2nVdFilled filled = {0};
    O2nVdDropped drop = {0};
    O2nVdPacket p;
    uint32_t slot, epoch;
    bool reopen, full;
    int ev;
    o2n_vd_init(&c);
    assert(!o2n_vd_submit(&c, 77, 1234, true, &slot, &ev));
    uint32_t original_slot = slot;
    assert(o2n_vd_take(&c, &slot, &p, &epoch, &reopen));
    assert(vd_input_in_use(&c, slot));
    assert(!vd_input_in_use(&c, (slot + 1) % O2N_VD_HOLD));
    assert(vd_retry(&c, epoch, &p));
    assert(vd_input_in_use(&c, slot));
    o2n_vd_done(&c, epoch, 9, 16, 16, 1000, false, &filled, &drop);
    assert(o2n_vd_take(&c, &slot, &p, &epoch, &reopen));
    assert(slot == original_slot && p.size == 77 && p.ts == 1234 && p.eos && !p.draining);
    o2n_vd_reset(&c, &drop);
    assert(vd_input_in_use(&c, slot)); /* flush cannot retire a decoding slot */
    assert(!vd_retry(&c, epoch, &p));
    o2n_vd_done(&c, epoch, O2N_VD_NO_PIC, 0, 0, 0, false, &filled, &drop);
    assert(!vd_input_in_use(&c, slot));
    o2n_vd_init(&c);
    filled.n = drop.n = 0;
    assert(O2N_VD_RC_BAD_ARG == 0xfa86f);
    assert(vd_packet_limit(VD_H264) == (4u << 20));
    assert(vd_packet_limit(VD_H264) == O2N_AVC_PACKET_MAX);
    assert(vd_packet_limit(VD_VP8) == (16u << 20));
    assert(vd_packet_limit(VD_VP9) == (16u << 20));
    assert(vd_packet_limit(VD_AV1) == (16u << 20));
    for (unsigned i = 0; i < 3; i++) {
        assert(!o2n_vd_register(&c, i, 1, i, &full, &filled, &drop, &ev));
    }
    assert(!o2n_vd_submit(&c, 100, 800, true, &slot, &ev));
    assert(o2n_vd_take(&c, &slot, &p, &epoch, &reopen) && p.eos && !p.draining);
    o2n_vd_drain(&c, epoch, false);
    o2n_vd_done(&c, epoch, 5, 16, 16, 700, false, &filled, &drop);
    assert(o2n_vd_take(&c, &slot, &p, &epoch, &reopen) && !p.size && !p.draining);
    o2n_vd_drain(&c, epoch, true);
    o2n_vd_done(&c, epoch, 6, 16, 16, 800, false, &filled, &drop);
    assert(o2n_vd_take(&c, &slot, &p, &epoch, &reopen) && p.draining);
    o2n_vd_done(&c, epoch, O2N_VD_NO_PIC, 0, 0, 0, true, &filled, &drop);
    assert(c.submits == 1 && c.pictures == 2 && !o2n_vd_pending(&c));
    assert(c.buf[0].ts == 700 && c.buf[1].ts == 800 && c.buf[2].eos);
    assert(!c.buf[1].eos && filled.n == 3 && !drop.n);

    /* A flush during decode cancels the old drain, including after wrap. */
    for (unsigned i = 0; i < 2 * O2N_VD_HOLD; i++) {
        assert(!o2n_vd_submit(&c, 0, 0, true, &slot, &ev));
        assert(o2n_vd_take(&c, &slot, &p, &epoch, &reopen) && !p.draining);
        o2n_vd_reset(&c, &drop);
        o2n_vd_drain(&c, epoch, true);
        drop.n = 0;
        o2n_vd_done(&c, epoch, 7, 16, 16, 0, false, &filled, &drop);
        assert(!o2n_vd_pending(&c) && drop.n == 1 && drop.pic[0] == 7);
    }
    return 0;
}
