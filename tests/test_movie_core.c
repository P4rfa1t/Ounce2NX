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

static void output_oom(void)
{
    O2nMvCore c;
    const uint32_t need = 3u << 20;
    uint32_t cap[O2N_MV_NOUT] = {0};
    uint32_t what, flags;
    int32_t slot, idx, left;
    int64_t pts;
    bool next;
    O2nMvPacket pk;

    o2n_mv_init(&c, 1024, 5);
    o2n_mv_start(&c);
    /* Two backed outputs, one client-held and one queued. Reserve an
       unbacked slot, simulating a third buffer allocation failure. */
    cap[1] = cap[2] = need;
    c.out[1].used = c.out[1].cli = 1;
    c.held = 1;
    c.out[2].used = c.out[2].pic = 1;
    c.outq[c.noutq++] = 2;
    assert(!o2n_mv_send(&c, 0, 0, 10, 123, 0, &what));
    assert(o2n_mv_take(&c, &pk, &slot) && slot == 0);
    assert(!o2n_mv_reuse_output(&c, cap, need, &slot));
    assert(c.decode_mask == ((1u << 1) | (1u << 2)));
    assert(slot == 0 && c.out[0].used && c.out[1].cli && c.out[2].pic);
    /* Queued pictures are never donors, even though the client has not
       acquired them. A release makes a donor available. */
    assert(o2n_mv_release(&c, 1));
    assert(o2n_mv_reuse_output(&c, cap, need, &slot) && slot == 1);
    assert(!c.out[0].used && c.out[1].used);
    assert(c.out[2].used && c.outq[0] == 2);
    assert(c.ninfree == 3);
    o2n_mv_done(&c, &pk, slot, true);
    assert(c.ninfree == 4 && c.noutq == 2);
    assert(!o2n_mv_send(&c, 0, 0, 10, 456, 0, &what));
    assert(!o2n_mv_take(&c, &pk, &slot)); /* no empty, unbacked slot chosen */
    assert(!o2n_mv_acquire_output(&c, &idx, &pts, &flags, &left, &next));
    assert(idx == 2 && o2n_mv_release(&c, idx));
    assert(o2n_mv_take(&c, &pk, &slot) && slot == 2 && pk.pts == 456);

    /* The client may acquire/release any original index, and a reset
       permits growth again for the next stream. */
    assert(c.nout == 5);
    o2n_mv_reset(&c, 0, true);
    assert(c.decode_mask == 31 && c.ninfree == 4 && !c.noutq);
    assert(!o2n_mv_send(&c, 0, 0, 10, 789, 0, &what));
    assert(o2n_mv_take(&c, &pk, &slot) && slot == 0);
    assert(!o2n_mv_reuse_output(&c, cap, need + 1, &slot));
    assert(c.decode_mask == 31);
    /* One backed slot may be held until the next picture is delivered. */
    cap[1] = need;
    cap[2] = 0;
    c.out[1].used = c.out[1].cli = c.out[1].rnd = 1;
    assert(!o2n_mv_reuse_output(&c, cap, need, &slot));
    assert(c.decode_mask == 31 && c.out[1].used && c.out[slot].used);
}

int main(void)
{
    output_oom();
    retry_input();
    assert(O2N_MV_NIN == 4 && MV_INCAP == 4u << 20);
    assert(MV_INCAP_H264 == 1u << 20);
    input_cap(MV_INCAP_H264);
    input_cap(1536u << 10);
    input_cap(MV_INCAP);
    return 0;
}
