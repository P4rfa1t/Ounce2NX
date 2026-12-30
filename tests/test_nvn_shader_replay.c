#define O2N_NVN_HOST_TEST
#include "nvn_priv.h"

#include <assert.h>
#include <stdio.h>

static void check_blur(void)
{
    const O2nBlurChecks all = {
        .single_color = true, .full_viewport = true, .full_scissor = true,
        .opaque = true, .depth_free = true, .side_effect_free = true,
        .bindings_ok = true, .shaders_ready = true, .scratch_ready = true,
    };
    assert(o2n_shader_2pass_ready(all));
    O2nBlurChecks c = all;
    c.single_color = false;
    assert(!o2n_shader_2pass_ready(c));
    c = all;
    c.full_viewport = false;
    assert(!o2n_shader_2pass_ready(c));
    c = all;
    c.full_scissor = false;
    assert(!o2n_shader_2pass_ready(c));
    c = all;
    c.opaque = false;
    assert(!o2n_shader_2pass_ready(c));
    c = all;
    c.depth_free = false;
    assert(!o2n_shader_2pass_ready(c));
    c = all;
    c.side_effect_free = false;
    assert(!o2n_shader_2pass_ready(c));
    c = all;
    c.bindings_ok = false;
    assert(!o2n_shader_2pass_ready(c));
    c = all;
    c.shaders_ready = false;
    assert(!o2n_shader_2pass_ready(c));
    c = all;
    c.scratch_ready = false;
    assert(!o2n_shader_2pass_ready(c));
}

static void check_split(void)
{
    assert(!o2n_shader_split_count(0, 0));
    assert(!o2n_shader_split_count(1, 1));
    assert(!o2n_shader_split_count(O2N_SHADER_SPLIT_PASSES + 1, ~0u));
    for (unsigned n = 2; n <= O2N_SHADER_SPLIT_PASSES; n++) {
        unsigned all = (1u << n) - 1;
        assert(o2n_shader_split_count(n, all) == n);
        for (unsigned i = 0; i < n; i++) {
            assert(!o2n_shader_split_count(n, all & ~(1u << i)));
        }
    }
}

static void check_unseen(void)
{
    assert(o2n_unseen_fullscreen_triangle(true, 0, 3, 1, 0));
    assert(!o2n_unseen_fullscreen_triangle(false, 0, 3, 1, 0));
    assert(!o2n_unseen_fullscreen_triangle(true, 1, 3, 1, 0));
    assert(!o2n_unseen_fullscreen_triangle(true, 0, 6, 1, 0));
    assert(!o2n_unseen_fullscreen_triangle(true, 0, 3, 2, 0));
    assert(!o2n_unseen_fullscreen_triangle(true, 0, 3, 1, 1));

    const O2nUnseenDraw earlier = {
        .single_color = true, .full_viewport = true, .full_scissor = true,
        .opaque = true, .depth_free = true, .side_effect_free = true,
        .query_free = true, .unconditional = true,
    };
    O2nUnseenDraw cover = earlier;
    cover.coverage = true;
    assert(o2n_unseen_skip(earlier, cover, true, true, true));
    assert(!o2n_unseen_skip(earlier, earlier, true, true, true));
    assert(!o2n_unseen_skip(earlier, cover, false, true, true));
    assert(!o2n_unseen_skip(earlier, cover, true, false, true));
    assert(!o2n_unseen_skip(earlier, cover, true, true, false));

    O2nUnseenDraw bad = cover;
    bad.side_effect_free = false; /* image or storage writes */
    assert(!o2n_unseen_skip(bad, cover, true, true, true));
    assert(!o2n_unseen_skip(earlier, bad, true, true, true));
    bad = cover;
    bad.opaque = false;
    assert(!o2n_unseen_skip(bad, cover, true, true, true));
    assert(!o2n_unseen_skip(earlier, bad, true, true, true));
    bad = cover;
    bad.full_scissor = false;
    assert(!o2n_unseen_skip(bad, cover, true, true, true));
    assert(!o2n_unseen_skip(earlier, bad, true, true, true));
    bad = cover;
    bad.full_viewport = false;
    assert(!o2n_unseen_skip(bad, cover, true, true, true));
    assert(!o2n_unseen_skip(earlier, bad, true, true, true));
    bad = cover;
    bad.depth_free = false;
    assert(!o2n_unseen_skip(bad, cover, true, true, true));
    assert(!o2n_unseen_skip(earlier, bad, true, true, true));
    bad = cover;
    bad.query_free = false;
    assert(!o2n_unseen_skip(bad, cover, true, true, true));
    assert(!o2n_unseen_skip(earlier, bad, true, true, true));
    bad = cover;
    bad.unconditional = false;
    assert(!o2n_unseen_skip(bad, cover, true, true, true));
    assert(!o2n_unseen_skip(earlier, bad, true, true, true));
    bad = cover;
    bad.single_color = false;
    assert(!o2n_unseen_skip(bad, cover, true, true, true));
    assert(!o2n_unseen_skip(earlier, bad, true, true, true));
}

int main(void)
{
    check_blur();
    check_split();
    check_unseen();
    puts("NVN shader replay decision tests passed");
    return 0;
}
