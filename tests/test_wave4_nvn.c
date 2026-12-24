/* Link with common/{config,util,patch,peek,pgate,bisect,upscale,codec,log}.c.
   Supply a temporary INI path. */
#define O2N_NVN_HOST_TEST
#include "../src/runtime/nvn_priv.h"
#include "o2n/config.h"
#include "o2n/passtime.h"
#include "o2n/replay_cache.h"
#include <assert.h>
#include <inttypes.h>
#include <stdio.h>

static O2nGameInfo game;

static void replay_wait_and_bind(void)
{
    /* A fence left in the slot by an older submit cannot prove completion. */
    assert(o2n_nvn_replay_wait_needed(false, true, false, false));
    assert(!o2n_nvn_replay_wait_needed(true, true, false, false));
    assert(o2n_nvn_replay_wait_needed(true, false, false, true));
    assert(o2n_nvn_replay_wait_needed(true, false, true, false));
    assert(!o2n_nvn_replay_wait_needed(false, false, true, true));

    assert(o2n_nvn_rt_can_wait(OP_RENDER_TARGETS, false, false));
    assert(o2n_nvn_rt_can_wait(OP_VIEWPORTS, false, false));
    assert(o2n_nvn_rt_can_wait(OP_SCISSORS, false, false));
    assert(o2n_nvn_rt_can_wait(OP_COPY_BUF, true, false));
    assert(!o2n_nvn_rt_can_wait(OP_COPY_BUF, false, false));
    assert(o2n_nvn_rt_can_wait(OP_DISPATCH, true, false));
    assert(!o2n_nvn_rt_can_wait(OP_DISPATCH, true, true));
    assert(!o2n_nvn_rt_can_wait(OP_DISPATCH_INDIRECT, false, false));
    assert(!o2n_nvn_rt_can_wait(OP_COPY_T2T, true, false));
    assert(!o2n_nvn_rt_can_wait(OP_DRAW, true, false));
    assert(!o2n_nvn_rt_can_wait(OP_MULTI_DRAW_COUNT, false, false));
    assert(!o2n_nvn_rt_can_wait(OP_CLEAR_COLOR, true, false));
    assert(!o2n_nvn_rt_can_wait(OP_CLEAR_DS, false, false));
    assert(!o2n_nvn_rt_can_wait(OP_FENCE, true, false));
    assert(!o2n_nvn_rt_can_wait(OP_WAIT, true, false));
    assert(o2n_nvn_rt_can_wait(OP_BARRIER, true, false));
    assert(!o2n_nvn_rt_can_wait(OP_BARRIER, false, false));
    assert(!o2n_nvn_rt_can_wait(UINT32_MAX, true, false));
}

static void ranges(void)
{
    assert(!o2n_rt_pending(NULL) && !o2n_rt_hazard(NULL, 100, 50));
    assert(!o2n_rt_switch(NULL, true, true) && !o2n_rt_retire(NULL, true));
    assert(!o2n_rt_consume(NULL, NULL));
    o2n_rt_write(NULL, 100, 50);
    O2nDirtyTargets d = {0};
    assert(!o2n_rt_hazard(&d, 0, 0));
    o2n_rt_write(&d, 100, 50);
    o2n_rt_write(&d, 110, 30);
    assert(d.count == 1);
    assert(!o2n_rt_hazard(&d, 50, 50));
    assert(!o2n_rt_hazard(&d, 150, 1));
    assert(o2n_rt_hazard(&d, 149, 1));
    assert(o2n_rt_hazard(&d, 99, 2));
    assert(o2n_rt_hazard(&d, 99, 100));
    assert(!o2n_rt_switch(&d, true, false));
    o2n_rt_write(&d, 200, 10);
    assert(!o2n_rt_switch(&d, true, false));
    assert(o2n_rt_switch(&d, false, o2n_rt_hazard(&d, 100, 1)));
    assert(o2n_rt_retire(&d, false) == 1);
    assert(!o2n_rt_pending(&d));
    o2n_rt_write(&d, 100, 1);
    assert(!o2n_rt_switch(&d, true, false));
    assert(o2n_rt_hazard(&d, 0, 0)); /* unknown/bindless */
    assert(o2n_rt_retire(&d, true) == 1);
    for (unsigned i = 1; i <= 32; i++) {
        o2n_rt_write(&d, i * 10, 5);
    }
    assert(!d.overflow && d.count == 32);
    o2n_rt_write(&d, 400, 1);
    assert(d.overflow && o2n_rt_hazard(&d, 500, 1));
    assert(o2n_rt_switch(&d, true, false));
    assert(!o2n_rt_retire(&d, false));
    assert(!o2n_rt_pending(&d));
    o2n_rt_write(&d, UINT64_MAX - 2, 3);
    assert(d.overflow);
}

static void passes(void)
{
    O2nDirtyTargets pending = {0};
    uint64_t saved = 0;
    unsigned on = 0, smart = 0;
    for (unsigned pass = 1; pass <= 64; pass++) {
        uint64_t base = pass * 4096;
        /* Four G-buffer colors plus depth. Neither a clear nor a draw
           creates a switch, even with unresolved texture handles. */
        bool written = true; /* initial clear */
        for (unsigned draw = 0; draw < 512; draw++) {
            unsigned before = smart;
            assert(!o2n_rt_hazard(&pending, base + 256 * (draw % 5), 256));
            if (o2n_rt_hazard(&pending, 0, 0)) {
                smart += o2n_rt_consume(&pending, &saved);
            }
            written = true;
            assert(smart == before && smart <= on);
        }
        for (unsigned i = 0; i < 5; i++) {
            o2n_rt_write(&pending, base + 256 * i, 256);
        }
        on += written;
        bool rebind = pass % 4 == 0;
        bool overlap = o2n_rt_hazard(&pending, rebind ? base + 1024 : base + 4096, 256);
        assert(o2n_rt_switch(&pending, written, overlap) == rebind);
        if (rebind) {
            smart += o2n_rt_consume(&pending, &saved);
        } else if (pass % 4 == 1) {
            assert(o2n_rt_hazard(&pending, base + 300, 16)); /* texture bind */
            smart += o2n_rt_consume(&pending, &saved);
        } else if (pass % 4 == 2) {
            saved += o2n_rt_retire(&pending, true); /* game barrier */
        } else {
            smart += o2n_rt_consume(&pending, &saved); /* copy or submit */
        }
        assert(!o2n_rt_consume(&pending, &saved));
        assert(smart <= on && smart + saved == on);
    }
    assert(smart == 48 && on == 64);

    /* Consecutive disjoint passes coalesce. An empty bind may trigger
       an earlier wait, but can never create another one. */
    for (unsigned i = 1; i <= 32; i++) {
        o2n_rt_write(&pending, i * 64, 64);
        assert(!o2n_rt_switch(&pending, true, false));
        on++;
    }
    assert(o2n_rt_switch(&pending, false, o2n_rt_hazard(&pending, 65, 1)));
    smart += o2n_rt_consume(&pending, &saved);
    assert(smart == 49 && smart + saved == on);
    assert(!o2n_rt_switch(&pending, false, false));
    assert(!o2n_rt_consume(&pending, &saved));
}

static void load(const char *path, const char *body)
{
    FILE *f = fopen(path, "wb");
    assert(f);
    assert(fputs("title_id = 1\n", f) >= 0);
    assert(fputs(body, f) >= 0);
    assert(!fclose(f));
    assert(o2n_game_info_load(&game, path));
}

static void swap_limit(const char *path)
{
    const unsigned limit = O2N_SHADER_SWAP_MAX;
    for (unsigned count = limit; count <= limit + 1; count++) {
        FILE *f = fopen(path, "wb");
        assert(f);
        assert(fputs("title_id = 1\n", f) >= 0);
        for (unsigned i = 1; i <= count; i++) {
            assert(fprintf(f, "shader_swap = %016x %016x\n", i, i + limit) > 0);
        }
        assert(!fclose(f));
        assert(o2n_game_info_load(&game, path));
        assert(game.shader_swap_count == limit && game.shader_swap[limit - 1].to == limit * 2);
        assert(game.shader_swap_bad_line == (count > limit ? limit + 2 : 0u));
    }
}

static void retained_ranges(void)
{
    O2nNvnRangeRef ref = {0};
    O2nNvnRangeUsers a = {.textures = 2, .has_buf = true}, b = {.textures = 1};
    o2n_nvn_range_remember(&ref, &a, 1, 7);
    assert(o2n_nvn_range_release_cached(&ref, 7));
    assert(a.textures == 1 && a.has_buf);
    assert(!o2n_nvn_range_release_cached(&ref, 7));

    /* Insertion of another alias or removal of the original invalidates
       the shortcut. Multi-range images always use the full overlap walk. */
    o2n_nvn_range_remember(&ref, &a, 1, 7);
    assert(!o2n_nvn_range_release_cached(&ref, 8));
    o2n_nvn_range_remember(&ref, &b, 2, 8);
    assert(!o2n_nvn_range_release_cached(&ref, 8));
    o2n_nvn_range_remember(&ref, NULL, 0, 8);
    assert(!o2n_nvn_range_release_cached(&ref, 8));
    assert(a.textures == 1 && b.textures == 1);
}

static void copy_runs(void)
{
    NvnCopyRegion full = {0, 0, 0, 960, 540, 1};
    for (unsigned f = 0; f < 256; f++) {
        assert(o2n_nvn_direct_conversion(f, 0x3f, 0, false, false) == (f == 0x29));
        assert(o2n_nvn_direct_conversion(0x29, f, 0, false, false) == (f == 0x3f));
        if (f != 0x29 && f != 0x3f) {
            continue;
        }
        assert(o2n_nvn_copy_2d_side(f, NVN_TARGET_2D, 1, 1, 1, 960, 540, &full));
        assert(!o2n_nvn_copy_2d_side(f, NVN_TARGET_3D, 1, 1, 1, 960, 540, &full));
        assert(!o2n_nvn_copy_2d_side(f, NVN_TARGET_2D, 2, 1, 1, 960, 540, &full));
        assert(!o2n_nvn_copy_2d_side(f, NVN_TARGET_2D, 1, 1, 2, 960, 540, &full));
        assert(!o2n_nvn_copy_2d_side(f, NVN_TARGET_2D, 1, 2, 1, 960, 540, &full));
        assert(!o2n_nvn_copy_2d_side(f, NVN_TARGET_2D, 1, 1, 1, 961, 540, &full));
    }
    for (unsigned flags = 0; flags < 32; flags++) {
        assert(o2n_nvn_direct_conversion(0x29, 0x3f, flags, false, false) == (flags < 4));
        assert(!o2n_nvn_direct_conversion(0x29, 0x3f, flags, true, false));
        assert(!o2n_nvn_direct_conversion(0x29, 0x3f, flags, false, true));
    }

    for (unsigned op = 0; op <= OP_COUNT; op++) {
        bool safe = op == OP_UBO || op == OP_SSBO || op == OP_SCISSORS || op == OP_DEPTH_RANGES;
        assert(o2n_copy_state(op) == safe);
        assert(!safe || !o2n_bind_boundary(op));
    }
    retained_ranges();
    assert(o2n_replay_sample(0));
    unsigned offsets = 0;
    for (unsigned group = 0; group < 256; group++) {
        unsigned samples = 0;
        for (unsigned i = 0; i < 16; i++) {
            if (o2n_replay_sample(group * 16 + i)) {
                offsets |= 1u << i;
                samples++;
            }
        }
        assert(samples == 1);
    }
    assert(offsets == 0xffffu);
    for (unsigned mask = 0; mask < 64; mask++) {
        O2nBarrierCoverage last = {.valid = mask & 2, .full = mask & 4};
        bool keep = o2n_copy_keep_order(mask & 1, &last, mask & 8, mask & 16, mask & 32);
        assert(keep == (mask == 15));
    }
    O2nBarrierCoverage last = {0};
    assert(!o2n_barrier_covered(&last, true, true, 3));
    bool ordered = o2n_copy_keep_order(true, &last, true, false, false);
    assert(ordered && o2n_copy_keep_order(ordered, &last, true, false, false));
    assert(!o2n_barrier_covered(&last, false, true, 3));
    assert(!o2n_copy_keep_order(ordered, &last, true, false, false));

    assert(o2n_copy_marks_valid(1, 2, 3, 4));
    assert(o2n_copy_marks_valid(UINT64_MAX, UINT64_MAX, UINT64_MAX, UINT64_MAX));
    assert(!o2n_copy_marks_valid(0, 1, 2, 3));
    assert(!o2n_copy_marks_valid(1, 0, 2, 3));
    assert(!o2n_copy_marks_valid(2, 1, 3, 4));
    assert(!o2n_copy_marks_valid(1, 3, 2, 4));
    assert(!o2n_copy_marks_valid(1, 2, 4, 3));
}

static void barriers(void)
{
    assert(!o2n_barrier_covered(NULL, true, true, 11));
    assert(!o2n_copy_keep_order(true, NULL, true, false, false));
    O2nBarrierCoverage a = {0}, b = {0};
    /* A CE join with image, shader and Zcull covers the next primitive
       barrier with image and shader, but not another queue or a new flag. */
    assert(!o2n_barrier_covered(&a, true, true, 11));
    assert(o2n_barrier_covered(&a, true, false, 3));
    assert(o2n_barrier_covered(&a, true, true, 11));
    assert(!o2n_barrier_covered(&b, true, false, 3));
    assert(!o2n_barrier_covered(&a, true, false, 7));
    assert(!o2n_barrier_covered(&a, true, true, 7));
    a.valid = false; /* work or list boundary */
    assert(!o2n_barrier_covered(&a, true, false, 3));
    assert(o2n_barrier_covered(&a, true, false, 3));
    assert(!o2n_barrier_covered(&a, false, false, 3));
    assert(!o2n_barrier_covered(&a, true, false, 3));
}

static void copy_full_coverage(void)
{
    const uint32_t inv = O2N_BARRIER_INV_IMAGE | O2N_BARRIER_INV_ZCULL;
    O2nBarrierCoverage coverage = {0};
    O2nDirtyTargets targets = {0};
    uint8_t written = 1;
    o2n_rt_write(&targets, 0x1000, 0x1000);
    assert(!o2n_rt_switch(&targets, true, false));
    assert(!o2n_copy_full_complete(NULL, &targets, &written, inv, true));
    assert(!o2n_copy_full_complete(&coverage, NULL, &written, inv, true));
    assert(!o2n_copy_full_complete(&coverage, &targets, NULL, inv, true));
    assert(!coverage.valid && written && targets.deferred == 1);

    /* Tiled and special replay paths keep their own target ordering. */
    assert(!o2n_copy_full_complete(&coverage, &targets, &written, inv, false));
    assert(written && o2n_rt_pending(&targets));
    assert(!o2n_copy_keep_order(true, &coverage, true, false, false));

    assert(o2n_copy_full_complete(&coverage, &targets, &written, inv, true) == 1);
    assert(!written && !o2n_rt_pending(&targets) && !targets.deferred);
    assert(coverage.inv == inv);
    assert(o2n_copy_keep_order(true, &coverage, true, false, false));
    assert(o2n_barrier_covered(&coverage, true, false, O2N_BARRIER_INV_IMAGE));
    assert(!o2n_barrier_covered(&coverage, true, false, O2N_BARRIER_INV_DESCRIPTORS));

    /* A new producer needs a fresh wait. */
    assert(!o2n_copy_keep_order(true, &coverage, true, false, false));
    o2n_rt_write(&targets, 0x2000, 0x1000);
    assert(o2n_rt_hazard(&targets, 0x2000, 0x100));
}

static void vertex_warnings(void)
{
    O2nVertexWarnings w = {0};
    assert(!o2n_nvn_vertex_warning(&w, 1, 0));
    assert(o2n_nvn_vertex_warning(&w, 1, 0x80fe));
    for (unsigned i = 0; i < 1000; i++) {
        assert(!o2n_nvn_vertex_warning(&w, 1, 0x80fe));
    }
    assert(o2n_nvn_vertex_warning(&w, 1, 2));
    assert(o2n_nvn_vertex_warning(&w, 1ull << 32 | 1, 0x80fe));
    assert(!o2n_nvn_vertex_warning(&w, 1, 0x80fe));
    for (unsigned i = 3; i < 16; i++) {
        assert(o2n_nvn_vertex_warning(&w, i, 1));
    }
    assert(!o2n_nvn_vertex_warning(&w, 17, 1));
    assert(w.count == 16);
}

static void shader_giveback(const char *path)
{
    load(path, "");
    assert(game.shader_code_giveback);
    load(path, "shader_code_giveback = off\n");
    assert(!game.shader_code_giveback && !game.resilience_bad_line);
    load(path, "shader_code_giveback = on\n");
    assert(game.shader_code_giveback && !game.resilience_bad_line);
    load(path, "shader_code_giveback = invalid\n");
    assert(game.resilience_bad_line == 2);

    const uint32_t code = NVN_POOL_SHADER_CODE | NVN_POOL_CPU_CACHED | NVN_POOL_GPU_CACHED;
    const uint64_t limit = 64u << 20;
    assert(!o2n_nvn_shader_drop_allowed(false, code, 8u << 20));
    assert(o2n_nvn_shader_drop_allowed(true, code, 8u << 20));
    assert(o2n_nvn_shader_drop_allowed(true, code, limit));
    bool allowed = o2n_nvn_shader_drop_allowed(true, code, limit);
    assert(o2n_nvn_shader_note_data(&allowed, code) && !allowed);
    assert(!o2n_nvn_shader_note_data(&allowed, code) && !allowed);
    assert(!o2n_nvn_shader_drop_allowed(true, code, limit + 1));
    assert(!o2n_nvn_shader_drop_allowed(true, code, 1280ull << 20));
    assert(!o2n_nvn_shader_drop_allowed(true, code | NVN_POOL_COMPRESSIBLE, limit));
    assert(!o2n_nvn_shader_drop_allowed(true, code & ~NVN_POOL_SHADER_CODE, limit));
    assert(o2n_nvn_shader_drop_allowed(true, code & ~NVN_POOL_CPU_CACHED, limit + 1));
    assert(o2n_nvn_shader_drop_allowed(true, code & ~NVN_POOL_GPU_CACHED, limit + 1));
    allowed = true;
    assert(!o2n_nvn_shader_note_data(&allowed, code & ~NVN_POOL_CPU_CACHED) && allowed);
    assert(!o2n_nvn_shader_note_data(&allowed, code & ~NVN_POOL_GPU_CACHED) && allowed);
}

int main(int argc, char **argv)
{
    vertex_warnings();
    assert(argc == 2 || argc == 3);
    barriers();
    copy_full_coverage();
    copy_runs();
    if (argc == 3) {
        assert(o2n_game_info_load(&game, argv[2]));
        assert(game.swapchain_images == 3 && !game.swapchain_images_bad_line);
    }
    replay_wait_and_bind();
    ranges();
    passes();
    const char *path = argv[1];
    swap_limit(path);
    shader_giveback(path);
    const char *modes[] = {"on", "off", "alternate", "smart"};
    load(path, "");
    assert(game.target_barrier == O2N_TARGET_BARRIER_ON && !game.half_rate_n);
    assert(!game.mapped_buffers_set && !game.mapped_buffers_bad_line);
    load(path, "gpu_mapped_buffers = off\n");
    assert(game.mapped_buffers_set && !game.mapped_buffers_on);
    load(path, "gpu_mapped_buffers = on\n");
    assert(game.mapped_buffers_on && !game.mapped_buffers_bad_line);
    load(path, "gpu_mapped_buffers = invalid\n");
    assert(game.mapped_buffers_bad_line == 2);
    char body[512];
    for (unsigned i = 0; i < 4; i++) {
        snprintf(body, sizeof(body), "gpu_target_barrier = %s\n", modes[i]);
        load(path, body);
        assert(!game.target_barrier_bad_line && game.target_barrier == i);
    }
    load(path, "gpu_target_barrier = smart\ngpu_half_rate_shader = FEdcba9876543210\n"
               "gpu_half_rate_shader = 0000000000000002\n");
    assert(game.target_barrier == O2N_TARGET_BARRIER_SMART && !game.half_rate_bad_line);
    assert(game.half_rate_n == 2 && game.half_rate_shader[0] == UINT64_C(0xfedcba9876543210));
    snprintf(body, sizeof(body), "gpu_target_barrier = %s\ngpu_half_rate_shader = %016" PRIx64
             "\ngpu_half_rate_shader = %016" PRIx64 "\n", modes[game.target_barrier],
             game.half_rate_shader[0], game.half_rate_shader[1]);
    load(path, body);
    assert(game.target_barrier == O2N_TARGET_BARRIER_SMART && game.half_rate_n == 2);
    const uint64_t *keys = game.half_rate_shader;
    assert(!o2n_half_rate_skip(keys, 0, 2, 1, false));
    assert(!o2n_half_rate_skip(keys, 2, 2, 0, false));
    assert(o2n_half_rate_skip(keys, 2, 2, 1, false));
    assert(!o2n_half_rate_skip(keys, 2, 2, 2, false));
    assert(!o2n_half_rate_skip(keys, 2, 2, 3, true));
    assert(!o2n_half_rate_skip(keys, 2, 3, 3, false));
    load(path, "gpu_target_barrier = invalid\ngpu_half_rate_shader = ff\n");
    assert(game.target_barrier_bad_line == 2 && game.half_rate_bad_line == 3);
    load(path, "gpu_half_rate_shader = 0000000000000000\n");
    assert(game.half_rate_bad_line == 2);
    size_t n = 0;
    for (unsigned i = 1; i <= 9; i++) {
        n += snprintf(body + n, sizeof(body) - n, "gpu_half_rate_shader = %016x\n", i);
    }
    load(path, body);
    assert(game.half_rate_n == 8 && game.half_rate_bad_line == 10);
    puts("Wave 4 NVN tests passed");
}
