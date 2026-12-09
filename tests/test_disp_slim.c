#include <assert.h>
#include <stdint.h>
#include <stdio.h>

#include "nvn_disp.h"

static void eligibility(void)
{
    const O2nNvnDispSize hd = o2n_nvn_disp_cap(720);
    const O2nNvnDispSize fhd = o2n_nvn_disp_cap(1080);
    const O2nNvnDispSize uhd = {3840, 2160};
    assert(hd.w == 1280 && hd.h == 720);
    assert(fhd.w == 1920 && fhd.h == 1080);
    assert(o2n_nvn_disp_cap(0).w == hd.w && o2n_nvn_disp_cap(UINT32_MAX).h == hd.h);

    const uint32_t flags = NVN_TEX_DISPLAY | NVN_TEX_COMPRESSIBLE;
    const uint32_t pool = NVN_POOL_CPU_NO_ACCESS | NVN_POOL_GPU_CACHED;
    assert(o2n_nvn_disp_slim_ok(flags, NVN_TARGET_2D, 1, 0, true, pool, false, uhd, hd));
    assert(o2n_nvn_disp_slim_ok(flags, NVN_TARGET_2D, 1, 1, true, pool, false, uhd, fhd));
    assert(o2n_nvn_disp_slim_ok(flags, NVN_TARGET_2D, 1, 1, true, pool, false,
                               (O2nNvnDispSize){1281, 720}, hd));
    assert(o2n_nvn_disp_slim_ok(flags, NVN_TARGET_2D, 1, 1, true, pool, false,
                               (O2nNvnDispSize){1280, 721}, hd));
    assert(!o2n_nvn_disp_slim_ok(flags, NVN_TARGET_2D, 1, 1, true, pool, false, hd, hd));
    assert(!o2n_nvn_disp_slim_ok(0, NVN_TARGET_2D, 1, 1, true, pool, false, uhd, hd));
    assert(!o2n_nvn_disp_slim_ok(flags, NVN_TARGET_2D_ARRAY, 1, 1, true, pool, false, uhd, hd));
    assert(!o2n_nvn_disp_slim_ok(flags, NVN_TARGET_2D, 2, 1, true, pool, false, uhd, hd));
    assert(!o2n_nvn_disp_slim_ok(flags, NVN_TARGET_2D, 1, 2, true, pool, false, uhd, hd));
    assert(!o2n_nvn_disp_slim_ok(flags, NVN_TARGET_2D, 1, 1, false, pool, false, uhd, hd));
    assert(!o2n_nvn_disp_slim_ok(flags, NVN_TARGET_2D, 1, 1, true, pool, true, uhd, hd));
    assert(!o2n_nvn_disp_slim_ok(flags, NVN_TARGET_2D, 1, 1, true,
                                pool | NVN_POOL_VIRTUAL, false, uhd, hd));
    assert(!o2n_nvn_disp_slim_ok(flags, NVN_TARGET_2D, 1, 1, true,
                                pool | NVN_POOL_PHYSICAL, false, uhd, hd));
    const uint32_t excluded[] = {NVN_TEX_LINEAR, NVN_TEX_LINEAR_RENDER_TARGET, NVN_TEX_SPARSE,
                                 NVN_TEX_VIDEO_DECODE, NVN_TEX_IMAGE};
    for (size_t i = 0; i < sizeof(excluded) / sizeof(excluded[0]); i++) {
        assert(!o2n_nvn_disp_slim_ok(flags | excluded[i], NVN_TARGET_2D, 1, 1, true,
                                    pool, false, uhd, hd));
    }
}

static void access_bounds(void)
{
    const O2nNvnDispSize hd = {1280, 720}, uhd = {3840, 2160};
    assert(o2n_nvn_disp_rect_fits(hd, 0, 0, 1280, 720));
    assert(o2n_nvn_disp_rect_fits(hd, 1279, 719, 1, 1));
    assert(!o2n_nvn_disp_rect_fits(hd, 1280, 719, 1, 1));
    assert(!o2n_nvn_disp_rect_fits(hd, 0, -1, 1, 1));
    assert(!o2n_nvn_disp_rect_fits(hd, 0, 0, -1, 1));
    assert(!o2n_nvn_disp_rect_fits(hd, 1, 0, INT64_MAX, 1));

    assert(!o2n_nvn_disp_crop_promotes(hd, (int32_t[]){0, 0, 1280, 720}));
    assert(o2n_nvn_disp_crop_promotes(hd, (int32_t[]){1, 0, 1280, 720}));
    assert(o2n_nvn_disp_crop_promotes(hd, (int32_t[]){0, 0, 0, 720}));
    assert(o2n_nvn_disp_crop_promotes(hd, (int32_t[]){0, 0, 1280, -1}));
    assert(!o2n_nvn_disp_copy_promotes(hd, &(NvnCopyRegion){0, 0, 0, 1280, 720, 1}));
    assert(o2n_nvn_disp_copy_promotes(hd, &(NvnCopyRegion){0, 1, 0, 1280, 720, 1}));

    assert(!o2n_nvn_disp_draw_promotes(hd, uhd, 0, 0, 1280, 720, 0, 0, 3840, 2160));
    assert(!o2n_nvn_disp_draw_promotes(hd, uhd, 0, 0, 3840, 2160, 0, 0, 1280, 720));
    assert(o2n_nvn_disp_draw_promotes(hd, uhd, 0, 0, 3840, 2160, 0, 0, 1281, 720));
    assert(o2n_nvn_disp_draw_promotes(hd, uhd, 0.5, 0, 1280, 720, 0, 0, 3840, 2160));
    assert(!o2n_nvn_disp_draw_promotes(hd, uhd, 0, 0, 3840, 2160, 1300, 0, 0, 720));
    assert(!o2n_nvn_disp_draw_promotes(hd, uhd, -10, -10, 1290, 730, 0, 0, 3840, 2160));

    assert(o2n_nvn_disp_clear_defers(hd, 0, 0, 3840, 2160, 15));
    assert(!o2n_nvn_disp_clear_defers(hd, 0, 0, 3840, 2160, 0));
    assert(!o2n_nvn_disp_clear_defers(hd, 0, 0, 1280, 720, 15));
    uint32_t x = 0, y = 0, w = 3840, h = 2160;
    o2n_nvn_disp_clip(hd, &x, &y, &w, &h);
    assert(x == 0 && y == 0 && w == 1280 && h == 720);
    x = 3840;
    o2n_nvn_disp_clip(hd, &x, &y, &w, &h);
    assert(x == 1280 && w == 0);
}

int main(void)
{
    eligibility();
    access_bounds();
    puts("display slimming checks passed");
    return 0;
}
