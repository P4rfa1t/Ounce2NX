#include <assert.h>
#include <math.h>
#include <string.h>

#include "o2n/livesize.h"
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
    O2nLiveSize live;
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
    assert((uint32_t)o2n_live_size(&live) == 1184);
    for (unsigned i = 34; i <= 63; i++) {
        assert(o2n_live_note(&live, light, budget, i, i + 1) == (i == 63));
    }
    assert((uint32_t)o2n_live_size(&live) == 1216);
    return 0;
}
