#define O2N_NVN_HOST_TEST
#include "../src/runtime/nvn_priv.h"
#include "o2n/gpu_fast.h"
#include "o2n/gfx.h"

#include <assert.h>
#include <stdio.h>

static void check_ownership(void)
{
    const uint32_t page = O2N_VMAP_PAGE, budget = 48u << 20;
    const uint32_t flags = NVN_POOL_CPU_NO_ACCESS | NVN_POOL_GPU_CACHED | NVN_POOL_COMPRESSIBLE;
    assert(o2n_gpu_own_size(1024, 64));
    assert(!o2n_gpu_own_size(255, 257));
    assert(!o2n_gpu_own_size(-1, -1));
    assert(o2n_gpu_own_charge(page + 1, page, budget, 0, 2) == 2 * page);
    assert(o2n_gpu_own_charge(budget, page, budget, 1, 2) == budget);
    assert(!o2n_gpu_own_charge(budget + 1, page, budget, 0, 2));
    assert(!o2n_gpu_own_charge(UINT64_MAX, page, budget, 0, 2));
    assert(!o2n_gpu_own_charge(page, page / 2, budget, 0, 2));
    assert(!o2n_gpu_own_charge(page, page, budget, 2, 2));
    assert(!o2n_gpu_own_charge(page, page, 129u << 20, 0, 2));
    assert(!o2n_gpu_own_early(0, budget, budget, true, false));
    assert(o2n_gpu_own_early(page, page, budget, true, true));
    assert(o2n_gpu_own_early(0, page, budget, false, false));
    assert(!o2n_gpu_own_early(0, page, budget, false, true));
    assert(o2n_nvn_own_candidate(HW_MAPPING, flags, page, page, budget));
    assert(!o2n_nvn_own_candidate(HW_CPU, flags, page, page, budget));
    assert(!o2n_nvn_own_candidate(HW_SIZE, flags | NVN_POOL_CPU_CACHED, page, page, budget));
    assert(!o2n_nvn_own_candidate(HW_MAPPING, NVN_POOL_GPU_CACHED | NVN_POOL_CPU_UNCACHED,
                                   page, page, budget));
    assert(!o2n_nvn_own_candidate(HW_STORE, flags, page, page, budget));
    assert(!o2n_nvn_own_candidate(HW_FORMAT, flags, page, page, budget));
    assert(!o2n_nvn_own_candidate(HW_MAPPING, flags, budget, page, budget));
    assert(o2n_nvn_own_conflict(0, page, page - 1, page));
    assert(o2n_nvn_own_conflict(0, page, -1, page));
    assert(!o2n_nvn_own_conflict(0, page, page, page));
    assert(!o2n_nvn_own_room(page, 0, budget, (128u << 20) + page - 1));
    assert(o2n_nvn_own_room(page, budget - page, budget, (128u << 20) + page));
}

static void check_clear(void)
{
    O2nShaderReplay r = {.gpu_quad_clear = true, .quad_clear_n = 1, .quad_clear_zero = {{1, 2}}};
    assert(o2n_gpu_quad_draw(true, 0, 0, 4, 1));
    assert(!o2n_gpu_quad_draw(true, 1, 0, 4, 1));
    assert(!o2n_gpu_quad_draw(true, 0, 0, 3, 1));
    assert(!o2n_gpu_quad_draw(false, 0, 0, 4, 1));
    assert(!o2n_gpu_triangle_cover(&r, 1, 2));
    r.unseen_cover_ps_n = 1;
    r.unseen_cover_ps[0].ps = 1;
    r.unseen_cover_ps[0].vs = 2;
    assert(o2n_gpu_triangle_cover(&r, 1, 2));
    assert(!o2n_gpu_triangle_cover(&r, 1, 3));
    assert(o2n_unseen_fullscreen_triangle(true, 0, 3, 1, 0));
    assert(!o2n_unseen_fullscreen_triangle(false, 0, 3, 1, 0));
    assert(!o2n_unseen_fullscreen_triangle(true, 0, 3, 2, 0));
    assert(!o2n_unseen_fullscreen_triangle(true, 0, 3, 1, 1));
    assert(o2n_gpu_full_scissor(0, 0, 65535, 65535, 1280, 720));
    assert(!o2n_gpu_full_scissor(1, 0, 1280, 720, 1280, 720));
    assert(!o2n_gpu_full_scissor(0, 0, 1280, 719, 1280, 720));
    for (unsigned m = 0; m < 32; m++) {
        assert(o2n_gpu_quad_clear(&r, 1, 2, m & 1, m & 2, m & 4, m & 8, m & 16) == (m == 31));
    }
    r.quad_clear_n = 0;
    assert(!o2n_gpu_quad_clear(&r, 1, 2, true, true, true, true, true));
}

static void check_shader_skip(void)
{
    uint64_t table[O2N_GPU_SHADER_SKIP_SLOTS] = {0};
    for (unsigned i = 1; i <= O2N_SHADER_SKIP_MAX; i++) {
        /* Collide at the final slot to exercise probing across the wrap. */
        uint64_t key = i * O2N_GPU_SHADER_SKIP_SLOTS - 1u;
        table[o2n_gpu_shader_skip_slot(table, key)] = key;
    }
    assert(o2n_gpu_shader_skip(table, O2N_GPU_SHADER_SKIP_SLOTS - 1u, 0));
    assert(o2n_gpu_shader_skip(table, 1, O2N_SHADER_SKIP_MAX * O2N_GPU_SHADER_SKIP_SLOTS - 1u));
    assert(!o2n_gpu_shader_skip(table, 0, 0));
    assert(!o2n_gpu_shader_skip(table, (O2N_SHADER_SKIP_MAX + 1) * O2N_GPU_SHADER_SKIP_SLOTS - 1u, 0));
    assert(o2n_gpu_shader_skip_slot(table, O2N_GPU_SHADER_SKIP_SLOTS - 1u) ==
           O2N_GPU_SHADER_SKIP_SLOTS - 1u);
}

static void check_present(void)
{
    assert(o2n_gpu_window_copy(NVN_FORMAT_RGBA8, NVN_TARGET_2D, 1, 1, 1, false));
    assert(o2n_gpu_window_copy(NVN_FORMAT_RGBA8_SRGB, NVN_TARGET_2D, 1, 1, 1, false));
    assert(!o2n_gpu_window_copy(NVN_FORMAT_RGBA16F, NVN_TARGET_2D, 1, 1, 1, false));
    assert(!o2n_gpu_window_copy(NVN_FORMAT_RGBA8, NVN_TARGET_2D, 1, 1, 1, true));
    assert(!o2n_gpu_window_copy(NVN_FORMAT_RGBA8, NVN_TARGET_2D, 1, 1, 2, false));
    assert(o2n_gpu_window_extent(1280, 720, 1920, 1080, false));
    assert(!o2n_gpu_window_extent(1280, 720, 1920, 1080, true));
    assert(o2n_gpu_window_extent(1280, 720, 1280, 720, true));
    assert(!o2n_gpu_window_extent(1920, 1080, 1280, 720, false));
    assert(o2n_gpu_present_direct(1280, 720, 1280, 720, true, true, false));
    assert(!o2n_gpu_present_direct(1280, 720, 1920, 1080, true, true, false));
    assert(!o2n_gpu_present_direct(1280, 720, 1280, 720, false, true, false));
    assert(!o2n_gpu_present_direct(1280, 720, 1280, 720, true, true, true));
}

int main(void)
{
    check_ownership();
    check_clear();
    check_shader_skip();
    check_present();
    puts("gpu_fast passed");
}
