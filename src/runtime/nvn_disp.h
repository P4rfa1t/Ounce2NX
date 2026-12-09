#pragma once

#include "o2n/config.h"
#include "o2n/nvn_abi.h"

typedef struct {
    uint32_t w, h;
} O2nNvnDispSize;

static inline O2nNvnDispSize o2n_nvn_disp_cap(uint32_t docked_output)
{
    return docked_output == 1080 ? (O2nNvnDispSize){O2N_OUTPUT_DOCKED_WIDTH, O2N_OUTPUT_DOCKED_HEIGHT}
                                 : (O2nNvnDispSize){O2N_OUTPUT_WIDTH, O2N_OUTPUT_HEIGHT};
}

static inline bool o2n_nvn_disp_slim_ok(uint32_t flags, uint32_t target, uint32_t levels,
                                       uint32_t samples, bool color, uint32_t pool_flags,
                                       bool whole_pool, O2nNvnDispSize size, O2nNvnDispSize cap)
{
    const uint32_t excluded = NVN_TEX_LINEAR | NVN_TEX_LINEAR_RENDER_TARGET | NVN_TEX_SPARSE |
                              NVN_TEX_VIDEO_DECODE | NVN_TEX_IMAGE;
    return (flags & NVN_TEX_DISPLAY) && !(flags & excluded) && target == NVN_TARGET_2D &&
           levels == 1 && samples <= 1 && color && !whole_pool &&
           !(pool_flags & (NVN_POOL_VIRTUAL | NVN_POOL_PHYSICAL)) &&
           (size.w > cap.w || size.h > cap.h);
}

static inline bool o2n_nvn_disp_rect_fits(O2nNvnDispSize size, int64_t x, int64_t y,
                                         int64_t w, int64_t h)
{
    return x >= 0 && y >= 0 && w >= 0 && h >= 0 && x <= size.w && y <= size.h &&
           w <= size.w - x && h <= size.h - y;
}

static inline bool o2n_nvn_disp_copy_promotes(O2nNvnDispSize size, const NvnCopyRegion *r)
{
    return !o2n_nvn_disp_rect_fits(size, r->x, r->y, r->width, r->height);
}

static inline bool o2n_nvn_disp_crop_promotes(O2nNvnDispSize size, const int32_t crop[4])
{
    return crop[2] <= 0 || crop[3] <= 0 ||
           !o2n_nvn_disp_rect_fits(size, crop[0], crop[1], crop[2], crop[3]);
}

/* Clip to both the game scissor and the logical image before comparing to
   the backing image. Keep fractional viewport edges for conservative coverage. */
static inline bool o2n_nvn_disp_draw_promotes(O2nNvnDispSize slim, O2nNvnDispSize logical,
                                              double x, double y, double w, double h,
                                              uint32_t sx, uint32_t sy, uint32_t sw, uint32_t sh)
{
    double x1 = x + w, y1 = y + h;
    if (!(x >= -65536 && x <= 65536 && x1 >= -65536 && x1 <= 65536 &&
          y >= -65536 && y <= 65536 && y1 >= -65536 && y1 <= 65536)) {
        return true;
    }
    double l = x < x1 ? x : x1, t = y < y1 ? y : y1;
    double r = x > x1 ? x : x1, b = y > y1 ? y : y1;
    if (l < sx) l = sx;
    if (t < sy) t = sy;
    if (r > (uint64_t)sx + sw) r = (uint64_t)sx + sw;
    if (b > (uint64_t)sy + sh) b = (uint64_t)sy + sh;
    if (r > logical.w) r = logical.w;
    if (b > logical.h) b = logical.h;
    return l < r && t < b && (r > slim.w || b > slim.h);
}

static inline bool o2n_nvn_disp_clear_defers(O2nNvnDispSize size, uint32_t x, uint32_t y,
                                              uint32_t w, uint32_t h, uint32_t mask)
{
    return (mask & 0xF) && w && h && !o2n_nvn_disp_rect_fits(size, x, y, w, h);
}

static inline void o2n_nvn_disp_clip(O2nNvnDispSize size, uint32_t *x, uint32_t *y,
                                    uint32_t *w, uint32_t *h)
{
    if (*x > size.w) *x = size.w;
    if (*y > size.h) *y = size.h;
    if (*w > size.w - *x) *w = size.w - *x;
    if (*h > size.h - *y) *h = size.h - *y;
}
