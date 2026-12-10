#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "o2n/config.h"
#include "o2n/settings_model.h"
#include "o2n/upscale.h"

static O2nGameInfo game;

static void load_game(const char *path, const char *lines)
{
    FILE *f = fopen(path, "wb");
    assert(f);
    assert(fputs("title_id = 1\n", f) >= 0);
    assert(fputs(lines, f) >= 0);
    assert(fclose(f) == 0);
    assert(o2n_game_info_load(&game, path));
}

static void check_modes(const char *game_path, const char *settings_path)
{
    static const char *const names[] = {"", "sharp", "fsr1", "sgsr", "nis", "bicubic"};
    static const char *const labels[] = {
        "Bilinear", "Bilinear + sharpening", "FSR 1", "SGSR 1", "NIS", "Bicubic",
    };
    O2nConfig cfg;
    o2n_config_defaults(&cfg);
    assert(o2n_upscale_choices(&game) == sizeof(names) / sizeof(names[0]));
    assert(O2N_UP_COUNT == sizeof(names) / sizeof(names[0]));
    for (uint32_t mode = 0; mode < O2N_UP_COUNT; mode++) {
        char label[64], passes[80];
        assert(strcmp(o2n_up_name(mode), names[mode]) == 0);
        assert(o2n_up_from_name(names[mode]) == mode);
        o2n_upscale_value(&game, mode, label, sizeof(label));
        assert(strcmp(label, labels[mode]) == 0);
        assert(strcmp(o2n_up_passes(mode, O2N_AA_NONE), label) == 0);
        snprintf(passes, sizeof(passes), "SMAA 1x + %s", label);
        assert(strcmp(o2n_up_passes(mode, O2N_AA_SMAA), passes) == 0);
        snprintf(passes, sizeof(passes), "FXAA + %s", label);
        assert(strcmp(o2n_up_passes(mode, O2N_AA_FXAA), passes) == 0);
        o2n_upscale_set(&game, &cfg, mode);
        assert(o2n_config_save(&cfg, settings_path));
        assert(o2n_config_load(&cfg, settings_path));
        assert(o2n_upscale_choice(&game, &cfg) == mode);
        assert(o2n_present_upscale(&game, &cfg) == mode);
    }
    assert(o2n_up_from_name("none") == O2N_UP_NONE);
    assert(o2n_up_from_name("bilinear") == O2N_UP_NONE);
    assert(o2n_up_from_name("unknown") == O2N_UP_NONE);

    load_game(game_path,
              "option = up:sgsr on Upscaling: SGSR 1\n"
              "option = up:nis off Upscaling: NIS\n"
              "option = up:bicubic off Upscaling: Bicubic\n"
              "option = up:bilinear off Upscaling: Bilinear\n"
              "upscale = up bilinear\n"
              "scene_upscale = on\n");
    o2n_config_defaults(&cfg);
    o2n_config_game_defaults(&cfg, &game);
    assert(!game.option_bad_line && o2n_upscale_choices(&game) == 5);
    assert(o2n_upscale_choice(&game, &cfg) == 1);
    for (uint32_t choice = 1; choice <= 4; choice++) {
        o2n_upscale_set(&game, &cfg, choice);
        uint32_t mode = choice == 4 ? O2N_UP_NONE : O2N_UP_SGSR + choice - 1;
        assert(o2n_upscale_choice(&game, &cfg) == choice);
        assert(o2n_scene_upscale(&game, &cfg) == mode);
        assert(o2n_present_upscale(&game, &cfg) == O2N_UP_NONE);
    }
}

static void check_scene_aa(const char *path)
{
    O2nConfig cfg;
    o2n_config_defaults(&cfg);
    load_game(path, "scene_fxaa = on\n");
    assert(!game.scene_aa_bad_line && o2n_scene_aa(&game, &cfg) == O2N_AA_FXAA);
    load_game(path, "scene_fxaa = on\nscene_smaa = on\n");
    assert(!game.scene_aa_bad_line && o2n_scene_aa(&game, &cfg) == O2N_AA_SMAA);

    load_game(path,
              "option = aa:smaa off Anti-aliasing: Forced SMAA 1x\n"
              "option = aa:fxaa on Anti-aliasing: Forced FXAA\n"
              "option = aa:off off Anti-aliasing: Off\n"
              "scene_smaa = @aa:smaa on\n"
              "scene_fxaa = @aa:fxaa on\n");
    assert(!game.scene_aa_bad_line && o2n_scene_aa(&game, &cfg) == O2N_AA_FXAA);
    O2nOptionRow row;
    assert(o2n_option_rows(&game, &row, 1) == 1);
    assert(row.none_member == 2 && o2n_option_row_choices(&row) == 3);
    assert(o2n_option_row_choice(&game, &cfg, &row) == 2);
    assert(o2n_option_row_set(&game, &cfg, &row, 1));
    assert(o2n_scene_aa(&game, &cfg) == O2N_AA_SMAA);
    assert(o2n_option_row_set(&game, &cfg, &row, 0));
    assert(o2n_scene_aa(&game, &cfg) == O2N_AA_NONE);

    load_game(path, "scene_smaa = @aa:missing on\n");
    assert(game.scene_aa_bad_line == 2);
    load_game(path, "scene_fxaa = on\nscene_fxaa = on\n");
    assert(game.scene_aa_bad_line == 3);
    load_game(path, "scene_smaa = on\nscene_smaa = on\n");
    assert(game.scene_aa_bad_line == 3);
    load_game(path, "scene_smaa = off\n");
    assert(game.scene_aa_bad_line == 2);
}

static void check_uniforms(void)
{
    const O2nUpRect crop = {3, 5, 8, 4};
    const O2nUpRect dst = {7, 6, 16, 16};
    O2nUpUniforms u;
    o2n_up_uniforms(&u, crop, 32, 16, dst, 32, false, O2N_UP_FSR1_STRENGTH);
    assert(u.frag[0] == -7.0f && u.frag[1] == 1.0f && u.frag[2] == -6.0f);
    assert(u.map[0] == 0.5f && u.map[1] == 0.25f && u.map[2] == 3.0f && u.map[3] == 5.0f);
    assert(u.lim[0] == 3.5f && u.lim[1] == 5.5f && u.lim[2] == 10.5f && u.lim[3] == 8.5f);
    assert(u.misc[0] == 1.0f / 32 && u.misc[1] == 1.0f / 16 && u.misc[2] == O2N_UP_FSR1_STRENGTH);
    assert(u.box[0] == 3 && u.box[1] == 5 && u.box[2] == 10 && u.box[3] == 8);

    o2n_up_uniforms(&u, crop, 32, 16, dst, 32, true, 0.0f);
    assert(u.frag[0] == -7.0f && u.frag[1] == -1.0f && u.frag[2] == 26.0f);
    O2nUpRect viewport = o2n_up_window_rect(dst, 32, true);
    assert(viewport.x == dst.x && viewport.y == 10 && viewport.w == dst.w && viewport.h == dst.h);
}

static void check_aa_readback(void)
{
    const uint32_t n = O2N_UP_FXAA_N;
    uint32_t rgba8[O2N_UP_FXAA_N * O2N_UP_FXAA_N];
    uint16_t rgba16[O2N_UP_FXAA_N * O2N_UP_FXAA_N * 4];
    uint32_t blended, first;
    o2n_up_fxaa_source(rgba8);
    o2n_up_fxaa_hdr_source(rgba16);
    assert(o2n_up_fxaa_check(rgba8, &blended, &first) == 0 && blended == 0);
    assert(o2n_up_fxaa_hdr_check(rgba16, &blended, &first) == 0 && blended == 0);
    /* Blend one side of the diagonal, leaving the flat areas untouched. */
    for (uint32_t x = 0; x < n; x++) {
        uint32_t dark = ((x + 14) / 3) * n + x, light = dark - n;
        uint32_t c = 0;
        for (uint32_t k = 0; k < 4; k++) {
            uint32_t shift = 8 * k;
            c |= ((((rgba8[dark] >> shift) & 255) + ((rgba8[light] >> shift) & 255)) / 2)
                 << shift;
            float a = o2n_up_float(rgba16[dark * 4 + k]);
            float b = o2n_up_float(rgba16[light * 4 + k]);
            rgba16[dark * 4 + k] = o2n_up_half((a + b) * 0.5f);
        }
        rgba8[dark] = c;
    }
    assert(o2n_up_fxaa_check(rgba8, &blended, &first) == 0 && blended == n);
    assert(o2n_up_fxaa_hdr_check(rgba16, &blended, &first) == 0 && blended == n);
    rgba8[0] = O2N_UP_TEST_MARKER;
    rgba16[0] = o2n_up_half(0.0f);
    assert(o2n_up_fxaa_check(rgba8, &blended, &first) == 1 && first == 0);
    assert(o2n_up_fxaa_hdr_check(rgba16, &blended, &first) == 1 && first == 0);
}

int main(int argc, char **argv)
{
    assert(argc == 3); /* Temporary game.ini and settings.ini paths. */
    check_modes(argv[1], argv[2]);
    check_scene_aa(argv[1]);
    check_uniforms();
    check_aa_readback();
    puts("upscale: mode names, settings round trips, scene AA, uniforms and readback checks passed");
    return 0;
}
