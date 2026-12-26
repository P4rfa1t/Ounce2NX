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

static void retry_input(void)
{
    O2nMovieDec d = {0};
    d.epoch = 1;
    o2n_mv_init(&d.c, 1024, 2);
    o2n_mv_start(&d.c);
    uint32_t what;
    assert(!o2n_mv_send(&d.c, 0, 4, 100, 10, 0, &what));
    assert(!o2n_mv_send(&d.c, 1, 0, 20, 20, O2N_MV_FLAG_EOS, &what));
    O2nMvPacket first, p;
    int32_t slot;
    assert(o2n_mv_take(&d.c, &first, &slot));
    assert(o2n_movie_retry(&d, 1, &first));
    O2nMvPacket output = first;
    output.in = -2;
    output.pts = 5;
    o2n_mv_done(&d.c, &output, slot, true);
    assert(d.c.ninfree == 2 && d.c.npend == 2);
    assert(o2n_mv_take(&d.c, &p, &slot));
    assert(p.in == 0 && p.off == 4 && p.size == 100 && p.pts == 10);
    assert(!o2n_movie_retry(&d, 2, &p));
    o2n_mv_done(&d.c, &p, slot, false);
    assert(o2n_mv_take(&d.c, &p, &slot));
    assert(p.in == 1 && (p.flags & O2N_MV_FLAG_EOS));
    assert(o2n_movie_retry(&d, 1, &p));
    output = p;
    output.in = -2;
    output.flags = 0;
    o2n_mv_done(&d.c, &output, slot, true);
    assert(d.c.npend == 1 && d.c.pend[0].in == 1 &&
           (d.c.pend[0].flags & O2N_MV_FLAG_EOS));
}

int main(void)
{
    retry_input();
    assert(O2N_MV_NIN == 4 && MV_INCAP == 4u << 20);
    assert(MV_INCAP_H264 == 1u << 20);
    input_cap(MV_INCAP_H264);
    input_cap(1536u << 10);
    input_cap(MV_INCAP);
    return 0;
}
