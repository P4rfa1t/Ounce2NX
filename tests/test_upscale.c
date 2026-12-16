#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "nvn_program.h"
#include "nvn_ui_diag.h"
#include "o2n/config.h"
#include "o2n/settings_model.h"
#include "o2n/upscale.h"

static O2nGameInfo game;

static unsigned unbinds;
static uint32_t disabled;

void dkCmdBufBindShaders(DkCmdBuf cb, uint32_t mask, const DkShader *const shaders[], uint32_t n)
{
    (void)cb;
    assert(!shaders && !n);
    disabled = mask;
    unbinds++;
}

static void check_program_slots(void)
{
    uint32_t slots[DkStage_MaxGraphics] = {0};
    uint8_t over[DkStage_MaxGraphics] = {0}, gs_off = 0;
    uint32_t vf = DkStageFlag_Vertex | DkStageFlag_Fragment;
    uint32_t tess = DkStageFlag_TessCtrl | DkStageFlag_TessEval;
    o2n_nvn_program_slots(NULL, DkStageFlag_Geometry, 1, slots, over, &gs_off);
    o2n_nvn_program_slots(NULL, vf, 2, slots, over, &gs_off);
    assert(!unbinds && slots[DkStage_Geometry] == 1);
    over[DkStage_Geometry] = 1;
    o2n_nvn_program_slots(NULL, DkStageFlag_Geometry, 0, slots, over, &gs_off);
    assert(unbinds == 1 && disabled == DkStageFlag_Geometry);
    assert(!slots[DkStage_Geometry] && !over[DkStage_Geometry]);
    assert(slots[DkStage_Vertex] == 2 && slots[DkStage_Fragment] == 2);
    o2n_nvn_program_slots(NULL, DkStageFlag_Geometry | tess, 0, slots, over, &gs_off);
    assert(unbinds == 1);
    o2n_nvn_program_slots(NULL, tess | DkStageFlag_Geometry, 3, slots, over, &gs_off);
    gs_off = 1;
    o2n_nvn_program_slots(NULL, DkStageFlag_GraphicsMask | DkStageFlag_Compute, 0,
                          slots, over, &gs_off);
    assert(!gs_off && unbinds == 2 && disabled == (tess | DkStageFlag_Fragment));
    for (unsigned i = 0; i < DkStage_MaxGraphics; i++) {
        assert(!slots[i]);
    }
}

/* Model the masked RGBA8 clear, including its destination and scissor. */
static DkImageView screen;
static uint32_t pixel;
static bool marker;

void dkCmdBufBindRenderTargets(DkCmdBuf cb, const DkImageView *const targets[],
                               uint32_t count, const DkImageView *depth)
{
    (void)cb;
    assert(count == 1 && targets[0] == &screen && !depth);
}

void dkCmdBufSetScissors(DkCmdBuf cb, uint32_t first, const DkScissor sc[], uint32_t count)
{
    (void)cb;
    assert(!first && count == 1 && !sc->x && !sc->y && sc->width == (marker ? 160u : 1280u) &&
           sc->height == (marker ? 160u : 720u));
}

void dkCmdBufClearColor(DkCmdBuf cb, uint32_t target, uint32_t mask, const void *data)
{
    (void)cb;
    if (marker) {
        const float *rgba = data;
        assert(!target && mask == DkColorMask_RGBA);
        assert(rgba[0] == 1 && rgba[1] == 0 && rgba[2] == 1 && rgba[3] == 1);
        pixel = 0xffff00ffu;
        return;
    }
    assert(!target && mask == DkColorMask_A && ((const float *)data)[3] == 1.0f);
    pixel |= 0xff000000u;
}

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
    static const char *const names[] = {"", "sharp", "fsr1", "sgsr", "nis", "bicubic", "easu", "catmull_rom",
                                        "catrom_sharp", "cas"};
    static const char *const labels[] = {
        "Bilinear", "Bilinear + sharpening", "FSR 1", "SGSR 1", "NIS", "Bicubic",
        "FSR 1 (EASU-only)", "5-Tap Catmull-Rom", "5-Tap Catmull-Rom + Sharp", "AMD CAS",
    };
    O2nConfig cfg;
    o2n_config_defaults(&cfg);
    assert(!cfg.diag_ui_dst_alpha_bypass);
    assert(cfg.diag_hold_frame == 0);
    cfg.diag_hold_frame = 900;
    cfg.diag_ui_dst_alpha_bypass = true;
    assert(o2n_config_save(&cfg, settings_path));
    cfg.diag_hold_frame = 0;
    assert(o2n_config_load(&cfg, settings_path) && cfg.diag_ui_dst_alpha_bypass);
    assert(cfg.diag_hold_frame == 900);
    load_game(game_path, "diag_hold_frame = 0\n");
    assert(game.has_hold_frame && !game.diag_hold_frame && !game.diag_ui_bisect);
    load_game(game_path, "diag_ui_bisect = on\n");
    assert(game.diag_ui_bisect);
    load_game(game_path, "diag_ui_bisect = off\n");
    assert(!game.diag_ui_bisect);
    unsigned counts[UI_COUNT][2][3] = {0};
    for (unsigned n = 1; n <= 1200; n++) {
        assert(o2n_ui_trial(false, n) == UI_OFF);
        O2nUiTrial mode = o2n_ui_trial(true, n);
        if (mode) {
            assert(!o2n_ui_capture(n));
            counts[mode][o2n_ui_measured(n)][n % 3]++;
        }
    }
    for (unsigned m = 1; m < UI_COUNT; m++) {
        for (unsigned i = 0; i < 3; i++) {
            assert(counts[m][0][i] == 2 && counts[m][1][i] == 2);
        }
    }
    load_game(game_path, "diag_hold_frame = 4294967295\n");
    assert(game.has_hold_frame && game.diag_hold_frame == UINT32_MAX);
    load_game(game_path, "diag_hold_frame = 4294967296\ndiag_hold_frame = -1\ndiag_hold_frame = 1x\n");
    assert(!game.has_hold_frame);
    load_game(game_path, "diag_hold_frame = 900\n");
    assert(game.has_hold_frame && game.diag_hold_frame == 900);
    load_game(game_path, "diag_ui_dst_alpha_bypass = off\n");
    assert(game.has_ui_bypass && !game.diag_ui_dst_alpha_bypass);
    load_game(game_path, "diag_ui_dst_alpha_bypass = on\n");
    assert(game.has_ui_bypass && game.diag_ui_dst_alpha_bypass);
    load_game(game_path, "");
    assert(!game.has_ui_bypass);
    marker = true;
    o2n_ui_marker(NULL, &screen);
    assert(pixel == 0xffff00ffu);
    marker = false;
    O2nUiGrid grid = {.amin = 255};
    for (unsigned i = 0; i < 16; i++) {
        o2n_ui_sample(&grid, 0xff000000u);
    }
    assert(!grid.rgb_nz && grid.a_nz == 16 && grid.amin == 255 && grid.amax == 255);
    o2n_ui_sample(&grid, 0x000000ff);
    assert(grid.rgb_nz == 1 && grid.a_nz == 16 && !grid.amin);
    assert(!o2n_ui_followup(200, 199) && !o2n_ui_followup(200, 200));
    assert(o2n_ui_followup(200, 230) && o2n_ui_followup(200, 290));
    assert(o2n_ui_followup(200, 380) && !o2n_ui_followup(200, 381));
    assert(o2n_ui_probe(true, 66) && o2n_ui_probe(true, 900) && !o2n_ui_probe(false, 900));
    DkImageRect area = {10, 20, 0, 640, 360, 1};
    DkImageRect center = o2n_ui_point(area, 0), corner = o2n_ui_point(area, 15);
    assert(center.x == 330 && center.y == 200 && corner.x == 570 && corner.y == 335);
    pixel = 0x00460700;
    o2n_ui_opaque(NULL, &screen, (DkScissor){0, 0, 1280, 720});
    assert(pixel == 0xff460700);
    assert(o2n_ui_capture(66) && o2n_ui_capture(900) && !o2n_ui_capture(899));
    DkBlendState b = {.srcColorBlendFactor = 7, .dstColorBlendFactor = 8, .colorBlendOp = 1,
                      .srcAlphaBlendFactor = 1, .dstAlphaBlendFactor = 1, .alphaBlendOp = 1};
    DkBlendState orig = b;
    assert(!o2n_ui_override(false, true, true, &b));
    assert(!o2n_ui_override(true, false, true, &b));
    assert(!o2n_ui_override(true, true, false, &b));
    assert(!memcmp(&b, &orig, sizeof(b)));
    assert(o2n_ui_override(true, true, true, &b));
    assert(b.srcColorBlendFactor == 2 && b.dstColorBlendFactor == 1 && b.colorBlendOp == 1);
    assert(b.srcAlphaBlendFactor == 1 && b.dstAlphaBlendFactor == 2 && b.alphaBlendOp == 1);
    assert(!o2n_ui_override(true, true, true, &b));
    assert(o2n_upscale_choices(&game) == sizeof(names) / sizeof(names[0]));
    for (uint32_t mode = 0; mode < O2N_UP_COUNT; mode++) {
        char label[64], passes[96];
        assert(strcmp(o2n_up_name(mode), names[mode]) == 0);
        assert(o2n_up_from_name(names[mode]) == mode);
        o2n_upscale_value(&game, mode, label, sizeof(label));
        assert(strcmp(label, labels[mode]) == 0);
        assert(strcmp(o2n_up_passes(mode, O2N_AA_NONE), label) == 0);
        snprintf(passes, sizeof(passes), "SMAA 1x + %s", label);
        assert(strcmp(o2n_up_passes(mode, O2N_AA_SMAA), passes) == 0);
        snprintf(passes, sizeof(passes), "SMAA 1x Fast + %s", label);
        assert(strcmp(o2n_up_passes(mode, O2N_AA_SMAA_FAST), passes) == 0);
        snprintf(passes, sizeof(passes), "FXAA + %s", label);
        assert(strcmp(o2n_up_passes(mode, O2N_AA_FXAA), passes) == 0);
        snprintf(passes, sizeof(passes), "FXAA 3.11 Console + %s", label);
        assert(strcmp(o2n_up_passes(mode, O2N_AA_FXAA_CONSOLE), passes) == 0);
        o2n_upscale_set(&game, &cfg, mode);
        assert(o2n_config_save(&cfg, settings_path));
        assert(o2n_config_load(&cfg, settings_path));
        assert(o2n_upscale_choice(&game, &cfg) == mode);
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

    load_game(path, "scene_fxaa_console = on\n");
    assert(!game.scene_aa_bad_line && o2n_scene_aa(&game, &cfg) == O2N_AA_FXAA_CONSOLE);
    load_game(path, "scene_fxaa_console = on\nscene_fxaa = on\n");
    assert(!game.scene_aa_bad_line && o2n_scene_aa(&game, &cfg) == O2N_AA_FXAA);
    load_game(path, "scene_smaa_fast = on\nscene_fxaa = on\n");
    assert(!game.scene_aa_bad_line && o2n_scene_aa(&game, &cfg) == O2N_AA_SMAA_FAST);
    load_game(path, "scene_smaa_fast = on\nscene_smaa = on\n");
    assert(!game.scene_aa_bad_line && o2n_scene_aa(&game, &cfg) == O2N_AA_SMAA);
    load_game(path, "scene_smaa_fast = on\nscene_smaa_fast = on\n");
    assert(game.scene_aa_bad_line == 3);
    load_game(path, "scene_smaa = @aa:missing on\n");
    assert(game.scene_aa_bad_line == 2);
    load_game(path, "scene_fxaa = on\nscene_fxaa = on\n");
    assert(game.scene_aa_bad_line == 3);
    load_game(path, "scene_smaa = off\n");
    assert(game.scene_aa_bad_line == 2);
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

/* Reference the five bilinear samples in upcatrom_fsh, including the
   nonlinear map after filtering. Coordinates here use integer texel centres. */
static void cat_axis(unsigned i, float pos[3], float weight[3])
{
    float p = (i + 0.5f) * O2N_UP_TEST_CROP / O2N_UP_TEST_RECT - 0.5f;
    float f = p - floorf(p), g = 1 - f;
    weight[0] = -0.5f * f * g * g;
    weight[2] = -0.5f * g * f * f;
    weight[1] = 1 - weight[0] - weight[2];
    pos[0] = floorf(p) - 1;
    pos[1] = floorf(p) + f * (0.5f + f * (2 - 1.5f * f)) / weight[1];
    pos[2] = floorf(p) + 2;
}

static float peak(const float c[4])
{
    return fmaxf(c[0], fmaxf(c[1], c[2]));
}

static void check_cat_hdr(void)
{
    const unsigned n = O2N_UP_TEST_DST, s = O2N_UP_TEST_SRC;
    uint16_t src[s * s * 4], dst[n * n * 4];
    o2n_up_hdr_source(src);
    for (unsigned i = 0; i < n * n * 4; i++) {
        dst[i] = O2N_UP_HDR_MARKER;
    }
    for (unsigned bounded = 0; bounded < 2; bounded++) {
        for (unsigned y = 0; y < O2N_UP_TEST_RECT; y++) {
            for (unsigned x = 0; x < O2N_UP_TEST_RECT; x++) {
                float px[3], py[3], wx[3], wy[3], sum[4] = {0}, norm = 0;
                float lo[4] = {1, 1, 1, 1}, hi[4] = {0};
                cat_axis(x, px, wx);
                cat_axis(y, py, wy);
                for (unsigned k = 0; k < 9; k++) {
                    unsigned i = k % 3, j = k / 3;
                    if (i != 1 && j != 1) {
                        continue;
                    }
                    float u = fminf(7, fmaxf(0, px[i])) + O2N_UP_TEST_CROP_X;
                    float v = fminf(7, fmaxf(0, py[j])) + O2N_UP_TEST_CROP_Y;
                    float a = u - floorf(u), b = v - floorf(v), t[4] = {0};
                    for (unsigned q = 0; q < 4; q++) {
                        unsigned at = ((unsigned)v + q / 2) * s + (unsigned)u + q % 2;
                        for (unsigned c = 0; c < 4; c++) {
                            t[c] += o2n_up_float(src[at * 4 + c]) * (q % 2 ? a : 1 - a) *
                                    (q / 2 ? b : 1 - b);
                        }
                    }
                    float scale = 1 + peak(t);
                    norm += wx[i] * wy[j];
                    for (unsigned c = 0; c < 4; c++) {
                        float z = c == 3 ? t[c] : t[c] / scale;
                        lo[c] = fminf(lo[c], z);
                        hi[c] = fmaxf(hi[c], z);
                        sum[c] += z * wx[i] * wy[j];
                    }
                }
                for (unsigned c = 0; c < 4; c++) {
                    sum[c] /= norm;
                    if (bounded) {
                        sum[c] = fminf(hi[c], fmaxf(lo[c], sum[c]));
                    }
                    sum[c] = fmaxf(0, sum[c]);
                }
                float inv = 1 - peak(sum);
                for (unsigned c = 0; c < 4; c++) {
                    dst[(y * n + x) * 4 + c] = o2n_up_half(c == 3 ? sum[c] : sum[c] / inv);
                }
            }
        }
        uint32_t first, bad = o2n_up_hdr_check(dst, &first);
        assert(bounded ? bad == 0 : bad && first == 4 * n + 4);
    }
}

static void check_draw_mode(const char *path)
{
    O2nUpRect dst = {0, 0, 1280, 720}, half = {13, 7, 640, 360}, dip = {0, 0, 416, 234};
    assert(o2n_up_draw_mode(O2N_UP_CAS, half, dst) == O2N_UP_CAS);
    assert(o2n_up_draw_mode(O2N_UP_CAS, dip, dst) == O2N_UP_CATROM_SHARP);
    assert(o2n_up_draw_mode(O2N_UP_CAS, (O2nUpRect){0, 0, 320, 720}, dst) == O2N_UP_CAS);
    dst.w++;
    assert(o2n_up_draw_mode(O2N_UP_CAS, half, dst) == O2N_UP_CATROM_SHARP);
    for (unsigned i = 0; i < O2N_UP_COUNT; ++i) {
        if (i != O2N_UP_CAS) {
            assert(o2n_up_draw_mode(i, dip, dst) == i);
        }
    }
    O2nUpRect large = {0, 0, UINT32_MAX, UINT32_MAX};
    assert(o2n_up_draw_mode(O2N_UP_CAS, large, large) == O2N_UP_CAS);
    assert(o2n_up_draw_mode(O2N_UP_CAS, half, large) == O2N_UP_CATROM_SHARP);

    load_game(path, "option = up:catrom_sharp off Upscaling: 5-Tap Catmull-Rom + Sharp\n"
                    "option = up:cas on Upscaling: AMD CAS\n"
                    "option = aa:smaa_fast on Anti-aliasing: Forced SMAA 1x Fast\n"
                    "scene_smaa_fast = @aa:smaa_fast on\nupscale = up\nscene_upscale = on\n");
    O2nConfig cfg;
    o2n_config_defaults(&cfg);
    o2n_config_game_defaults(&cfg, &game);
    assert(!game.option_bad_line && !game.scene_aa_bad_line);
    assert(o2n_scene_aa(&game, &cfg) == O2N_AA_SMAA_FAST);
    assert(o2n_scene_upscale(&game, &cfg) == O2N_UP_CAS);
    o2n_upscale_set(&game, &cfg, 1);
    assert(o2n_scene_upscale(&game, &cfg) == O2N_UP_CATROM_SHARP);
}

int main(int argc, char **argv)
{
    assert(argc == 3); /* Temporary game.ini and settings.ini paths. */
    check_program_slots();
    check_modes(argv[1], argv[2]);
    check_scene_aa(argv[1]);
    check_aa_readback();
    check_cat_hdr();
    check_draw_mode(argv[1]);
    puts("upscale: mode names, settings round trips, scene AA and diagonal readback checks passed");
    return 0;
}
