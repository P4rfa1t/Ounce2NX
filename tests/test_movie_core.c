#include <assert.h>

#include "movie_priv.h"

static void input_cap(uint32_t cap)
{
    O2nMvCore c;
    o2n_mv_init(&c, cap, O2N_MV_NOUT);
    o2n_mv_start(&c);
    assert(c.in_cap == cap && c.ninfree == O2N_MV_NIN);
    uint32_t what;
    assert(o2n_mv_send(&c, 0, 1, (int32_t)cap, 0, 0, &what) == O2N_MV_BAD_ARG);
    assert(o2n_mv_send(&c, 0, 0, (int32_t)cap + 1, 0, 0, &what) == O2N_MV_BAD_ARG);
    assert(c.npend == 0);
    assert(!o2n_mv_send(&c, 0, 1, (int32_t)cap - 1, 0, 0, &what));
    O2nMvPacket packet;
    int32_t slot;
    assert(o2n_mv_take(&c, &packet, &slot));
    assert(packet.off == 1 && packet.size == (int32_t)cap - 1);
    o2n_mv_reset(&c, 0, false);
    assert(c.in_cap == cap && c.ninfree == O2N_MV_NIN);
    assert(!o2n_mv_send(&c, 0, 0, (int32_t)cap, 0, 0, &what));
    assert(o2n_mv_take(&c, &packet, &slot) && packet.size == (int32_t)cap);
    o2n_mv_reset(&c, 0, false);
    assert(!o2n_mv_send(&c, 0, 0, (int32_t)cap, 0, O2N_MV_FLAG_EOS, &what));
    assert(o2n_mv_take(&c, &packet, &slot) && packet.size == 0);
}

int main(void)
{
    assert(O2N_MV_NIN == 4 && MV_INCAP_H264 == 1u << 20 && MV_INCAP == 4u << 20);
    input_cap(MV_INCAP_H264);
    input_cap(MV_INCAP);
    return 0;
}
