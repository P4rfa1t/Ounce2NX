#include <assert.h>
#include <math.h>
#include <string.h>

#include "o2n/livesize.h"
#include "o2n/passtime.h"
#include "o2n/scene_stretch.h"

static void check_rect(unsigned bw, unsigned bh, unsigned w, unsigned h)
{
    float vs[12] = {1920, 1080, 0, 0, w, h, 0, 0,
                    1.f / 1920, 1.f / 1080, 1.f / bw, 1.f / bh};
    float ps[6] = {1.f / bw, 1.f / bh, .5f / bw, .5f / bh,
                   (w - .5f) / bw, (h - .5f) / bh};
    assert(o2n_scene_rect(vs, ps, 1920, 1080, bw, bh, w, h));
    assert(!o2n_scene_rect(vs, ps, 1920, 1080, bw, bh, w, h - 1));
    assert(!o2n_scene_rect(vs, ps, 1920, 1080, 1, 1, w, h));
    vs[6] = 1;
    assert(!o2n_scene_rect(vs, ps, 1920, 1080, bw, bh, w, h));
    vs[6] = 0;
    ps[5] += 1.f / bh;
    assert(!o2n_scene_rect(vs, ps, 1920, 1080, bw, bh, w, h));
    ps[5] = NAN;
    assert(!o2n_scene_rect(vs, ps, 1920, 1080, bw, bh, w, h));
}

int main(void)
{
    uint32_t cb[16] = {[8] = 0x212, [12] = 0x10e00000}, id, sampler;
    assert(o2n_scene_handle(cb, &id, &sampler) && id == 530 && sampler == 270);
    cb[12]++;
    assert(!o2n_scene_handle(cb, &id, &sampler));
    cb[12]--;
    cb[8] = 0;
    assert(!o2n_scene_handle(cb, &id, &sampler));
    cb[8] = 1u << 20;
    assert(!o2n_scene_handle(cb, &id, &sampler));
    check_rect(960, 540, 960, 540);
    check_rect(960, 540, 864, 486);
    check_rect(1248, 704, 1248, 702);
    check_rect(1056, 600, 1056, 594);
    /* Captured viewport inside a larger texture. */
    uint32_t words[] = {0x3a888889, 0x3af2b9d6, 0x3a088889, 0x3a72b9d6,
                        0x3f6eccce, 0x3f6eb241};
    float ps[6], vs[12] = {1920, 1080, 0, 0, 896, 504, 0, 0};
    memcpy(ps, words, sizeof(ps));
    memcpy(vs + 8, ps + 2, 8);
    memcpy(vs + 10, ps, 8);
    assert(o2n_scene_rect(vs, ps, 1920, 1080, 960, 540, 896, 504));
    assert(!o2n_scene_rect(vs, ps, 1920, 1080, 960, 540, 960, 540));

    O2nLiveSize live;
    uint64_t ticks[] = {100, 120, 130, 150};
    uint8_t kinds[] = {O2N_PT_SUBMIT_END, O2N_PT_SUBMIT_START,
                       O2N_PT_SUBMIT_END, O2N_PT_SUBMIT_START};
    uint8_t from[] = {0, O2N_PT_FROM_SCENE, 0, O2N_PT_FROM_SPLIT};
    assert(o2n_pt_scene_ticks(ticks, kinds, from, 4) == 20);
    from[1] |= O2N_PT_FROM_UNSHOWN;
    assert(!o2n_pt_scene_ticks(ticks, kinds, from, 4));
    from[1] = O2N_PT_FROM_SCENE;
    ticks[0] = 0;
    assert(!o2n_pt_scene_ticks(ticks, kinds, from, 4));
    o2n_live_init(&live, 1280, 720, 864, 486, 32, 18);
    const uint64_t budget = 16666667;
    uint64_t light = o2n_live_normalize(16300, 30, 100);
    uint64_t heavy = o2n_live_normalize(32600, 30, 100);
    assert(heavy == 16300000 && heavy == o2n_live_normalize(16300, 60, 100));
    assert(light * 2 == heavy && o2n_live_normalize(16300, 30, 50) == heavy);
    for (unsigned i = 1; i <= 30; i++) {
        assert(!o2n_live_note(&live, light, budget, i, i + 1));
    }
    for (unsigned i = 31; i <= 33; i++) {
        assert(o2n_live_note(&live, heavy, budget, i, i + 1) == (i == 33));
    }
    assert((uint32_t)o2n_live_size(&live) == 1216);
    for (unsigned i = 34; i <= 41; i++) {
        assert(o2n_live_note(&live, light, budget, i, i + 1) == (i == 41));
    }
    assert((uint32_t)o2n_live_size(&live) == 1248);

    O2nLiveRest rest = {0};
    for (unsigned i = 0; i < 585; i++) {
        /* Isolated load spikes amid paced frames must not accumulate. */
        assert(!o2n_live_rest(&rest, 33333, 26100, i % 5 ? 27133 : 91000));
    }
    for (unsigned i = 0; i < 40; i++) {
        assert(o2n_live_rest(&rest, 33333, 26100, 60000) <= 33333 / 8);
    }
    assert(rest.us > 4000);
    for (unsigned i = 0; i < 8; i++) {
        o2n_live_rest(&rest, 33333, 26100, 27133);
    }
    assert(rest.us < 17);
    for (unsigned us = 27000; us <= 29500; us += 500) {
        o2n_live_init(&live, 1280, 720, 864, 486, 32, 18);
        live.at = live.steps;
        unsigned i = 1;
        for (; i <= O2N_LIVE_UNDER_N; i++) {
            assert(o2n_live_note(&live, o2n_live_normalize(us, 30, 100), budget, i, i + 1)
                   == (i == O2N_LIVE_UNDER_N));
        }
        assert((uint32_t)o2n_live_size(&live) == 896);
        for (; i < 100; i++) {
            uint64_t steady = o2n_live_normalize(i % 2 ? 30000 : 31000, 30, 100);
            assert(!o2n_live_note(&live, steady, budget, i, i + 1));
        }
        for (; i <= 102; i++) {
            assert(o2n_live_note(&live, heavy, budget, i, i + 1) == (i == 102));
        }
        assert(live.at == live.steps);
    }
    /* A brief lull, a fast reversal and sustained recovery at 30 Hz. */
    o2n_live_init(&live, 1280, 720, 960, 540, 32, 18);
    live.at = live.steps;
    for (unsigned i = 1; i <= 8; ++i) {
        assert(o2n_live_note(&live, light, budget, i, i + 3) == (i == 8));
    }
    assert((uint32_t)o2n_live_size(&live) == 992);
    for (unsigned i = 9; i <= 13; ++i) {
        assert(o2n_live_note(&live, heavy, budget, i, i + 1) == (i == 13));
    }
    assert(live.at == live.steps && live.retry_up);
    for (unsigned i = 14; i <= 37; ++i) {
        assert(o2n_live_note(&live, light, budget, i, i + 1) == (i == 29 || i == 37));
    }
    assert((uint32_t)o2n_live_size(&live) == 1024 && !live.retry_up);
    return 0;
}
