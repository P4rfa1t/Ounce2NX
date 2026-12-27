/* The NX-FPS block for frame rate overlays. See o2n/fpsblock.h. Portable;
   runs on the NVN service thread. */

#include "o2n/fpsblock.h"

#include <string.h>

long o2n_fps_find(const uint8_t *mem, size_t len)
{
    for (size_t off = 0; off + O2N_FPS_BLOCK_SIZE <= len; off += 4) {
        uint32_t w;
        memcpy(&w, mem + off, sizeof(w));
        if (w == O2N_FPS_MAGIC) {
            return (long)off;
        }
    }
    return -1;
}

void o2n_fps_shown(uint8_t *block, O2nFpsState *st, uint64_t tick, uint64_t hz)
{
    st->frame++;
    memcpy(block + O2N_FPS_OFF_FRAME, &st->frame, sizeof(st->frame));
    if (st->last && tick > st->last) {
        uint64_t delta = tick - st->last;
        uint32_t d32 = delta > UINT32_MAX ? UINT32_MAX : (uint32_t)delta;
        memcpy(block + O2N_FPS_OFF_TICKS + 4u * st->slot, &d32, sizeof(d32));
        st->slot = (st->slot + 1) % O2N_FPS_TICKS;
        st->avg = st->avg > 0 ? 0.9 * st->avg + 0.1 * (double)delta : (double)delta;
        float avg = (float)((double)hz / st->avg);
        memcpy(block + O2N_FPS_OFF_AVG, &avg, sizeof(avg));
    }
    st->last = tick;
    /* Pictures in each whole second: this one closes a window that is a
       second old and opens the next one. After a pause of two seconds or
       more the next window starts here. */
    if (!st->window) {
        st->window = tick;
    }
    st->count++;
    if (tick - st->window >= hz) {
        uint32_t done = st->count - 1;
        block[O2N_FPS_OFF_FPS] = (uint8_t)(done > 255 ? 255 : done);
        st->window = tick - st->window >= 2 * hz ? tick : st->window + hz;
        st->count = 1;
    }
    block[O2N_FPS_OFF_API] = O2N_FPS_API_NVN;
    block[O2N_FPS_OFF_ACTIVE] = 1;
}

void o2n_fps_res(uint8_t *block, O2nFpsState *st)
{
    /* The present that sees the request clears it and publishes empty
       tables: nothing was counted before. */
    st->last_vp_w = st->last_vp_h = 0;
    uint16_t ask;
    memcpy(&ask, block + O2N_FPS_OFF_DEPTHS + 4, sizeof(ask));
    if (!st->res_on && ask == O2N_FPS_RES_ASK) {
        st->res_on = 1;
        memset(st->depths, 0, sizeof(st->depths));
        memset(st->views, 0, sizeof(st->views));
    }
    if (st->res_on) {
        uint8_t *d = block + O2N_FPS_OFF_DEPTHS, *v = block + O2N_FPS_OFF_VIEWS;
        for (uint32_t i = 0; i < O2N_FPS_RES_SLOTS; i++) {
            uint16_t a[3] = {st->depths[i].w, st->depths[i].h, st->depths[i].calls};
            uint16_t b[3] = {st->views[i].w, st->views[i].h, st->views[i].calls};
            memcpy(d + 6 * i, a, sizeof(a));
            memcpy(v + 6 * i, b, sizeof(b));
        }
        memset(st->depths, 0, sizeof(st->depths));
        memset(st->views, 0, sizeof(st->views));
    }
}

void o2n_fps_frame(uint8_t *block, O2nFpsState *st, uint64_t tick, uint64_t hz)
{
    o2n_fps_shown(block, st, tick, hz);
    o2n_fps_res(block, st);
}

/* One more call of size w x h in table t, with NX-FPS's filter: a height
   of 161 to 1440 and a width 0.6 to 1.8 times the height. */
static void res_add(O2nFpsRes *t, uint32_t w, uint32_t h)
{
    if (h <= 160 || h > 1440 || (uint64_t)w * 10 < 6ull * h || (uint64_t)w * 10 > 18ull * h) {
        return;
    }
    for (uint32_t i = 0; i < O2N_FPS_RES_SLOTS; i++) {
        if (!t[i].calls) {
            t[i] = (O2nFpsRes){(uint16_t)w, (uint16_t)h, 1};
            return;
        }
        if (t[i].w == w && t[i].h == h) {
            if (t[i].calls < 0xFFFEu) { /* 0xFFFF is the request */
                t[i].calls++;
            }
            return;
        }
    }
}

void o2n_fps_bind(O2nFpsState *st, int has_color, uint32_t depth_w, uint32_t depth_h)
{
    if (st->res_on && has_color && depth_w > 1 && depth_h > 1) {
        res_add(st->depths, depth_w, depth_h);
    }
}

void o2n_fps_viewport(O2nFpsState *st, float x, float y, float w, float h)
{
    if (st->res_on && x == 0.0f && y == 0.0f && w > 1.0f && h > 1.0f) {
        st->last_vp_w = (uint32_t)w;
        st->last_vp_h = (uint32_t)h;
        res_add(st->views, st->last_vp_w, st->last_vp_h);
    }
}

void o2n_fps_scissor(O2nFpsState *st, int32_t x, int32_t y, int32_t w, int32_t h)
{
    if (st->res_on && !x && !y && w > 1 && h > 1 && (uint32_t)w != st->last_vp_w &&
        (uint32_t)h != st->last_vp_h) {
        res_add(st->views, (uint32_t)w, (uint32_t)h);
    }
}
