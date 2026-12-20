#include "o2n/yuv.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint8_t *plane(int w, int h, int stride, int seed)
{
    size_t n = (size_t)(h - 1) * stride + w;
    uint8_t *p = malloc(n);
    assert(p);
    memset(p, 0xdd, n);
    for (int r = 0; r < h; r++) {
        for (int x = 0; x < w; x++) {
            p[r * stride + x] = (uint8_t)(seed + 17 * r + 31 * x);
        }
    }
    return p;
}

static void check_scale(int pw, int ph, int w, int h)
{
    int ys = pw + 11, us = pw / 2 + 3, vs = pw / 2 + 7;
    uint8_t *y = plane(pw, ph, ys, 11);
    uint8_t *u = plane(pw / 2, ph / 2, us, 71);
    uint8_t *v = plane(pw / 2, ph / 2, vs, 193);
    size_t n = o2n_nv12_size(w, h);
    assert(n == (size_t)w * h + (size_t)w * (h / 2));
    enum { GUARD = 64 };
    uint8_t *buf = malloc(n + 2 * GUARD);
    assert(buf);
    memset(buf, 0xa5, n + 2 * GUARD);
    uint8_t *dst = buf + GUARD;
    assert(o2n_i420_to_nv12_scaled(y, ys, u, us, v, vs, pw, ph, dst, w, h));
    for (int r = 0; r < h; r++) {
        for (int x = 0; x < w; x++) {
            assert(dst[r * w + x] == y[(r * ph / h) * ys + x * pw / w]);
        }
    }
    const uint8_t *uv = dst + w * h;
    for (int r = 0; r < h / 2; r++) {
        for (int x = 0; x < w / 2; x++) {
            assert(uv[r * w + 2 * x] == u[(r * ph / h) * us + x * pw / w]);
            assert(uv[r * w + 2 * x + 1] == v[(r * ph / h) * vs + x * pw / w]);
        }
    }
    for (int i = 0; i < GUARD; i++) {
        assert(buf[i] == 0xa5 && dst[n + i] == 0xa5);
    }
    free(buf);
    free(v);
    free(u);
    free(y);
}

int main(void)
{
    check_scale(1280, 720, 1920, 1088);
    check_scale(1280, 640, 2048, 1024);
    check_scale(1280, 720, 1280, 720);
    check_scale(34, 16, 30, 22);
    check_scale(18, 18, 46, 14);
    check_scale(2, 2, 4096, 2304);
    uint8_t p[4] = {0}, dst[6] = {1, 2, 3, 4, 5, 6};
    assert(!o2n_i420_to_nv12_scaled(NULL, 2, p, 1, p, 1, 2, 2, dst, 2, 2));
    assert(!o2n_i420_to_nv12_scaled(p, 2, p, 1, p, 1, 2, 2, NULL, 2, 2));
    assert(!o2n_i420_to_nv12_scaled(p, 2, p, 1, p, 1, 2, 2, dst, 0, 2));
    assert(!o2n_i420_to_nv12_scaled(p, 2, p, 1, p, 1, 2, 2, dst, 3, 2));
    assert(!o2n_i420_to_nv12_scaled(p, 2, p, 1, p, 1, 2, 2, dst, 4098, 2));
    assert(!o2n_i420_to_nv12_scaled(p, 2, p, 1, p, 0, 2, 2, dst, 2, 2));
    for (int i = 0; i < 6; i++) {
        assert(dst[i] == i + 1);
    }
    puts("YUV scale tests passed");
    return 0;
}
