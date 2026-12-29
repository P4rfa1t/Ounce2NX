/* Link with src/common/{config,remove,dlc,util,patch,peek,pgate,bisect,upscale,codec,log}.c.
   Run in a writable directory. The fixture must not exist before the test. */
#include "o2n/config.h"
#include "o2n/log.h"
#include "o2n/remove.h"
#include "o2n/settings_model.h"
#include "o2n/vibration.h"

#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#ifdef _WIN32
#include <direct.h>
#define make_dir(path) _mkdir(path)
#define drop_dir(path) _rmdir(path)
#else
#include <sys/stat.h>
#include <unistd.h>
#define make_dir(path) mkdir(path, 0700)
#define drop_dir(path) rmdir(path)
#endif

#define ROOT "test-config-ext"
#define GAMES ROOT "/games"
#define GAME GAMES "/sample"
#define MAIN GAME "/" O2N_SETTINGS_NAME
#define EXT GAME "/" O2N_SETTINGS_EXT_NAME
#define MARKER "# Ounce2NX fork settings (sidecar: settings.ext.ini)\n"

static void write_file(const char *path, const char *text)
{
    FILE *f = fopen(path, "wb");
    assert(f && fputs(text, f) >= 0 && !fclose(f));
}

static bool contains(const char *path, const char *text)
{
    char buf[4096];
    FILE *f = fopen(path, "rb");
    assert(f);
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    assert(feof(f) && !ferror(f) && !fclose(f));
    buf[n] = 0;
    return strstr(buf, text) != NULL;
}

static void gone(const char *path)
{
    assert(!fopen(path, "rb") && errno == ENOENT);
}

static int option(const O2nConfig *cfg, const char *name)
{
    for (uint32_t i = 0; i < cfg->option_count; i++) {
        if (!strcmp(name, cfg->option_name[i])) {
            return cfg->option_on[i];
        }
    }
    return -1;
}

static void check_paths(void)
{
    char path[O2N_PATH_MAX];
    assert(o2n_config_ext_path(MAIN, path, sizeof(path)) && !strcmp(path, EXT));
    assert(o2n_config_ext_path("dir.ini/foo.ini", path, sizeof(path)));
    assert(!strcmp(path, "dir.ini/foo.ext.ini"));
    assert(o2n_config_ext_path("foo", path, sizeof("foo.ext.ini")));
    assert(!strcmp(path, "foo.ext.ini"));
    assert(!o2n_config_ext_path("foo.ini", path, sizeof("foo.ext.ini") - 1));
}

static void check_fps_high(void)
{
    static O2nGameInfo gi;
    const char *game_ini = GAME "/" O2N_GAME_INFO_NAME;
    write_file(game_ini, "title_id = 1\n"
                         "option = ordinary on Ordinary patch\n"
                         "patch = main+0x0 0x1 0x2 Unconditional\n"
                         "patch = @ordinary main+0x4 0x1 0x2 Ordinary\n"
                         "patch = @fps_high main+0x8 0x1 0x2 High FPS\n");
    assert(o2n_game_info_load(&gi, game_ini));
    assert(gi.option_count == 1 && !gi.option_bad_line && !gi.patch_bad && gi.patch_count == 3);
    const struct {
        const char *settings;
        uint32_t fps;
        bool high;
    } cases[] = {
        {NULL, 30, false},
        {"fps_limit = 25\n", 25, false},
        {"fps_limit = 30\noption = fps_high on\n", 30, false},
        {"fps_limit = 40\n", 40, true},
        {"fps_limit = 60\noption = fps_high off\n", 60, true},
        {"fps_limit = off\n", 0, true},
        {"fps_limit = 0\n", 0, true},
    };
    O2nConfig cfg;
    O2nSceneChoice scene;
    O2nPatch plan[3];
    uint32_t scene_words;
    char err[128];
    assert(!o2n_option_on(NULL, NULL, O2N_OPTION_FPS_HIGH, NULL));
    assert(o2n_patch_plan(&gi, NULL, &scene, plan, 3, &scene_words, err, sizeof(err)) == 2);
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        if (cases[i].settings) {
            write_file(MAIN, cases[i].settings);
        }
        assert(o2n_config_load(&cfg, MAIN));
        o2n_config_game_defaults(&cfg, &gi);
        assert(cfg.fps_limit == cases[i].fps);
        int n = o2n_patch_plan(&gi, &cfg, &scene, plan, 3, &scene_words, err, sizeof(err));
        assert(n == 2 + cases[i].high && !scene_words);
        assert(plan[0].offset == 0 && plan[1].offset == 4);
        assert(!cases[i].high || plan[2].offset == 8);
    }
    assert(!remove(MAIN) && !remove(game_ini));
}

static void check_fg_target(void)
{
    static O2nGameInfo gi;
    const char *game_ini = GAME "/" O2N_GAME_INFO_NAME;
    O2nConfig cfg, defaults;
    assert(o2n_config_load(&defaults, MAIN));
    assert(defaults.frame_generation_target == 60u);
    write_file(game_ini, "title_id = 1\nframe_generation_target = 45\n");
    assert(o2n_game_info_load(&gi, game_ini));
    assert(gi.frame_generation_target == 45u && !gi.frame_generation_target_bad_line);
    cfg = defaults;
    o2n_config_game_defaults(&cfg, &gi);
    assert(cfg.frame_generation_target == 45u);
    assert(o2n_fg_target_choice(&cfg) == 1u);
    const uint32_t targets[] = {60u, 45u, 30u, O2N_FG_TARGET_AUTO};
    for (uint32_t i = 0; i < 4u; i++) {
        o2n_fg_target_set(&cfg, i);
        assert(cfg.frame_generation_target_set && cfg.frame_generation_target == targets[i]);
        assert(o2n_fg_target_choice(&cfg) == i);
    }
    write_file(MAIN, "frame_generation_target = 45\n");
    assert(o2n_config_load(&cfg, MAIN));
    assert(cfg.frame_generation_target == 45u && cfg.frame_generation_target_set);
    assert(o2n_config_save(&cfg, MAIN));
    assert(contains(MAIN, "frame_generation_target = 45"));
    assert(o2n_config_load(&cfg, MAIN) && cfg.frame_generation_target == 45u);
    write_file(MAIN, "# keep this comment\nframe_generation_target = 30\n");
    assert(o2n_config_save_changed(&cfg, &defaults, MAIN));
    assert(contains(MAIN, "frame_generation_target = 45"));
    assert(contains(MAIN, "# keep this comment"));
    assert(o2n_config_load(&cfg, MAIN) && cfg.frame_generation_target == 45u);
    write_file(MAIN, "frame_generation_target = 60\n");
    assert(o2n_config_load(&cfg, MAIN));
    o2n_config_game_defaults(&cfg, &gi);
    assert(cfg.frame_generation_target == 60u);
    assert(!remove(MAIN) && !remove(game_ini));
    if (remove(EXT)) {
        assert(errno == ENOENT);
    }
}

static void check_sidecar_overrides(void)
{
    O2nConfig cfg;
    write_file(MAIN, "diagnostics = on\ndraw_timing = on\nlog_level = trace\nvideo_capture = on\n");
    write_file(EXT, "diagnostics = off\ndraw_timing = off\n");
    assert(o2n_config_load(&cfg, MAIN));
    assert(!cfg.diagnostics && !cfg.draw_timing);
    assert(cfg.log_level_set && cfg.log_level == O2N_LOG_TRACE && cfg.video_capture);

    write_file(EXT, "diagnostics = invalid\nlog_level = info\nvideo_capture = off\n");
    assert(o2n_config_load(&cfg, MAIN));
    assert(cfg.diagnostics && cfg.draw_timing);
    assert(cfg.log_level_set && cfg.log_level == O2N_LOG_INFO && !cfg.video_capture);

    cfg.log_level = O2N_LOG_TRACE;
    cfg.video_capture = true;
    assert(o2n_config_save(&cfg, MAIN));
    write_file(EXT, "diagnostics = off\ndraw_timing = off\nlog_level = off\nvideo_capture = off\n");
    assert(o2n_config_load(&cfg, MAIN));
    assert(cfg.diagnostics && cfg.draw_timing && cfg.video_capture && cfg.log_level == O2N_LOG_TRACE);
}

static void check_merge(void)
{
    O2nConfig cfg;
    assert(o2n_config_load(&cfg, MAIN));
    cfg.vibration = O2N_VIB_SOFT;
    cfg.texture_size_set = cfg.upscaling_set = true;
    cfg.texture_size = 256;
    strcpy(cfg.upscaling, "catrom_sharp");
    cfg.docked_output = 1080;
    cfg.diagnostics = cfg.docked_as_handheld = cfg.diag_ui_dst_alpha_bypass = true;
    cfg.selftest_cache = false;
    cfg.diag_hold_frame = 47;
    assert(o2n_config_set_option(&cfg, "aa:fxaa_console", true));
    assert(o2n_config_set_option(&cfg, "aa:smaa", false));
    assert(o2n_config_set_option(&cfg, "ue_limit", true));
    assert(o2n_config_set_option(&cfg, "ordinary", true));
    assert(o2n_config_save(&cfg, MAIN));
    assert(contains(MAIN, MARKER) && contains(MAIN, "docked_output = 1080\n"));
    assert(contains(EXT, "version = ") && contains(EXT, "vibration = soft\n"));
    assert(contains(EXT, "texture_size = 256\n") && contains(EXT, "upscaling = catrom_sharp\n"));
    assert(contains(EXT, "option = aa:fxaa_console on\n") && contains(EXT, "option = aa:smaa off\n"));
    assert(!contains(EXT, "ordinary") && !contains(EXT, "docked_output") && !contains(EXT, "render ="));
    write_file(MAIN, "# Ounce2NX game settings. Written by the settings app.\n"
                     "render = 960x540\ndiagnostics = off\nvibration = on\ntexture_size = 512\n"
                     "upscaling = sharp\noption = aa:fxaa on\nfps_limit = 40\ndynamic = off\n");
    assert(o2n_config_load(&cfg, MAIN));
    assert(cfg.render_w == 960 && cfg.render_h == 540 && !cfg.diagnostics);
    assert(cfg.fps_limit == 40 && !cfg.dynamic && cfg.docked_output == 720);
    assert(cfg.vibration == O2N_VIB_SOFT && cfg.texture_size_set && cfg.texture_size == 256);
    assert(cfg.upscaling_set && !strcmp(cfg.upscaling, "catrom_sharp"));
    assert(!cfg.selftest_cache && cfg.docked_as_handheld && cfg.diag_hold_frame == 47);
    assert(cfg.diag_ui_dst_alpha_bypass && option(&cfg, "ue_limit") == 1);
    assert(option(&cfg, "aa:fxaa_console") == 1 && option(&cfg, "aa:fxaa") == 0);
    assert(option(&cfg, "aa:smaa") == 0 && option(&cfg, "ordinary") == -1);

    write_file(MAIN, "vibration = off\ntexture_size = full\nupscaling = easu\n"
                     "option = aa:fxaa_console off\noption = aa:fxaa on\nselftest_cache = on\n"
                     "docked_as_handheld = off\ndiag_hold_frame = 0\ndiag_ui_dst_alpha_bypass = off\n");
    assert(o2n_config_load(&cfg, MAIN));
    assert(cfg.vibration == O2N_VIB_OFF && cfg.texture_size_set && !cfg.texture_size);
    assert(!strcmp(cfg.upscaling, "easu") && option(&cfg, "aa:fxaa_console") == 0);
    assert(option(&cfg, "aa:fxaa") == 1 && cfg.selftest_cache && !cfg.docked_as_handheld);
    assert(!cfg.diag_hold_frame && !cfg.diag_ui_dst_alpha_bypass);
    write_file(MAIN, "texture_size = 1024\nvibration = half\nupscaling = fsr1\n");
    assert(o2n_config_load(&cfg, MAIN) && cfg.texture_size == 1024 && cfg.vibration == O2N_VIB_HALF);
    assert(!strcmp(cfg.upscaling, "catrom_sharp"));
    write_file(MAIN, MARKER "vibration = on\nupscaling = sharp\n");
    assert(o2n_config_load(&cfg, MAIN) && !cfg.vibration && !strcmp(cfg.upscaling, "sharp"));
    assert(!cfg.texture_size_set && cfg.selftest_cache && !cfg.option_count);
    assert(!remove(MAIN));
    assert(o2n_config_load(&cfg, MAIN) && cfg.vibration == O2N_VIB_SOFT && cfg.texture_size == 256);
    assert(!strcmp(cfg.upscaling, "catrom_sharp") && option(&cfg, "aa:fxaa_console") == 1);

    cfg.vibration = O2N_VIB_ON;
    strcpy(cfg.upscaling, "sharp");
    cfg.texture_size = 512;
    assert(o2n_config_set_option(&cfg, "aa:fxaa_console", false));
    assert(o2n_config_save(&cfg, MAIN));
    assert(!contains(EXT, "vibration") && !contains(EXT, "upscaling"));
    assert(!contains(EXT, "texture_size") && !contains(EXT, "aa:"));
    write_file(MAIN, "vibration = on\nupscaling = sharp\ntexture_size = 512\n");
    assert(o2n_config_load(&cfg, MAIN) && !cfg.vibration && cfg.texture_size == 512);
    assert(!strcmp(cfg.upscaling, "sharp") && option(&cfg, "aa:fxaa_console") == -1);
}

static void check_modes(void)
{
    static const char *const filters[] = {
        "catrom_sharp", "easu", "sgsr", "nis", "bicubic", "cas", "catmull_rom",
    };
    static const char *const aa[] = {"aa:fxaa_console", "aa:smaa", "aa:smaa_fast"};
    for (size_t i = 0; i < O2N_ARRAY_SIZE(filters); i++) {
        O2nConfig cfg;
        o2n_config_defaults(&cfg);
        cfg.vibration = O2N_VIB_HALF + i % 3;
        cfg.texture_size_set = cfg.upscaling_set = true;
        cfg.texture_size = 128;
        strcpy(cfg.upscaling, filters[i]);
        const char *mode = aa[i % O2N_ARRAY_SIZE(aa)];
        assert(o2n_config_set_option(&cfg, mode, true));
        assert(o2n_config_save(&cfg, MAIN));
        write_file(MAIN, "upscaling = bilinear\noption = aa:game on\n");
        assert(o2n_config_load(&cfg, MAIN) && cfg.vibration == O2N_VIB_HALF + i % 3);
        assert(cfg.texture_size == 128 && !strcmp(cfg.upscaling, filters[i]));
        assert(option(&cfg, mode) == 1 && option(&cfg, "aa:game") == 0);
    }
}

static void check_cleanup(void)
{
    O2nConfig cfg;
    write_file(EXT, "render = 416x234\ndiagnostics = on\noption = ordinary on\n"
                    "option = aa:smaa_fast on\ntexture_size = 128\nvibration = low\nupscaling = cas\n");
    assert(o2n_config_load(&cfg, MAIN) && !cfg.render_set && cfg.diagnostics);
    assert(option(&cfg, "ordinary") == -1 && option(&cfg, "aa:smaa_fast") == 1);
    assert(cfg.texture_size == 128 && cfg.vibration == O2N_VIB_LOW && !strcmp(cfg.upscaling, "cas"));
    write_file(MAIN ".bak", "");
    write_file(EXT ".bak", "");
    assert(o2n_config_reset(&cfg, NULL, MAIN) && !cfg.vibration);
    gone(MAIN);
    gone(EXT);
    gone(MAIN ".bak");
    gone(EXT ".bak");

    assert(!make_dir(EXT));
    assert(!o2n_config_save(&cfg, MAIN));
    gone(MAIN);
    assert(!drop_dir(EXT));
    assert(o2n_config_save(&cfg, MAIN));
    write_file(MAIN ".bak", "");
    write_file(EXT ".bak", "");
    static O2nRemovePlan plan;
    char err[512];
    assert(!o2n_remove_plan(ROOT, "sample", O2N_RM_BIT(O2N_RM_SETTINGS), &plan, err, sizeof(err)));
    assert(plan.count == 4);
    assert(!make_dir(MAIN O2N_SETTINGS_PENDING_SUFFIX));
    assert(o2n_remove_run(ROOT, "sample", &plan, NULL, NULL, err, sizeof(err)) < 0);
    assert(contains(MAIN, MARKER) && contains(EXT, "version = "));
    assert(o2n_remove_plan(ROOT, "sample", O2N_RM_BIT(O2N_RM_SETTINGS), &plan, err, sizeof(err)) < 0);
    assert(!drop_dir(MAIN O2N_SETTINGS_PENDING_SUFFIX));
    assert(!o2n_remove_plan(ROOT, "sample", O2N_RM_BIT(O2N_RM_SETTINGS), &plan, err, sizeof(err)));
    assert(!o2n_remove_run(ROOT, "sample", &plan, NULL, NULL, err, sizeof(err)));
    gone(MAIN);
    gone(EXT);
    gone(MAIN ".bak");
    gone(EXT ".bak");
}

static void check_category_removal(void)
{
    static O2nRemovePlan plan;
    char err[512];
    for (int pass = 0; pass < 2; pass++) {
        assert(!make_dir(GAME "/base"));
        assert(!make_dir(GAME "/romfs.overlay.o2n-img"));
        assert(!make_dir(GAME "/base/romfs.overlay.o2n-img"));
        write_file(GAME "/overlay-manifest.ini", "overlay");
        write_file(GAME "/base/overlay-manifest.ini", "overlay");
        write_file(GAME "/shaders.id", "identity");
        write_file(GAME "/shaders.id.part", "partial");
        assert(!o2n_remove_plan(ROOT, "sample", O2N_RM_BIT(O2N_RM_ROMFS),
                                &plan, err, sizeof(err)) && plan.count == 4);
        assert(!o2n_remove_run(ROOT, "sample", &plan, NULL, NULL, err, sizeof(err)));
        gone(GAME "/overlay-manifest.ini");
        gone(GAME "/base/overlay-manifest.ini");
        assert(contains(GAME "/shaders.id", "identity"));
        assert(!o2n_remove_plan(ROOT, "sample", O2N_RM_BIT(O2N_RM_PACK),
                                &plan, err, sizeof(err)) && plan.count == 2);
        assert(!o2n_remove_run(ROOT, "sample", &plan, NULL, NULL, err, sizeof(err)));
        gone(GAME "/shaders.id");
        gone(GAME "/shaders.id.part");
    }
}

static void check_remove_all(void)
{
    static O2nRemovePlan plan;
    char err[512];
    const char *const installers[] = {
        ROOT "/install/Sample.nsp",
        ROOT "/install/Update.nsp",
        ROOT "/install/Sample.nsp.part",
        ROOT "/install/Update.nsp.part",
    };
    assert(!make_dir(ROOT "/install"));
    assert(!make_dir(GAME "/base"));
    write_file(GAME "/base/game.ini", "runtime");
    write_file(GAME "/settings.ini.part", "partial settings");
    for (size_t i = 0; i < sizeof(installers) / sizeof(installers[0]); i++) {
        write_file(installers[i], "installer");
        assert(!o2n_remove_allowed(ROOT, "sample", installers[i]));
        assert(o2n_remove_path(ROOT, "sample", installers[i], err, sizeof(err)) < 0);
    }
    assert(!o2n_remove_plan(ROOT, "sample", O2N_RM_BIT(O2N_RM_GAME),
                            &plan, err, sizeof(err)));
    assert(plan.count == 1 && plan.t[0].dir && !strcmp(plan.t[0].path, GAME));
    assert(!o2n_remove_run(ROOT, "sample", &plan, NULL, NULL, err, sizeof(err)));
    assert(!o2n_remove_plan(ROOT, "sample", O2N_RM_BIT(O2N_RM_GAME),
                            &plan, err, sizeof(err)) && plan.count == 0);
    gone(GAME "/base/game.ini");
    gone(GAME "/settings.ini.part");
    for (size_t i = 0; i < sizeof(installers) / sizeof(installers[0]); i++) {
        assert(contains(installers[i], "installer"));
        assert(!remove(installers[i]));
    }
    assert(!drop_dir(ROOT "/install"));
}

static void check_game_defaults(void)
{
    static O2nGameInfo gi;
    const char *game_ini = GAME "/" O2N_GAME_INFO_NAME;
    write_file(game_ini, "title_id = 1\n"
                         "vibration = soft\n"
                         "console_mode = docked\n"
                         "log_level = info\n");
    assert(o2n_game_info_load(&gi, game_ini));
    assert(!gi.vibration_bad_line && gi.vibration == O2N_VIB_SOFT);
    assert(!gi.console_mode_bad_line && gi.console_mode_set && gi.console_mode == O2N_CONSOLE_DOCKED);
    assert(!gi.log_level_bad_line && gi.log_level_set && gi.log_level == O2N_LOG_INFO);

    O2nConfig cfg;
    assert(o2n_config_load(&cfg, MAIN));
    o2n_config_game_defaults(&cfg, &gi);
    assert(cfg.vibration == O2N_VIB_SOFT && cfg.vibration_set);
    assert(cfg.console_mode == O2N_CONSOLE_DOCKED && cfg.console_mode_set);
    assert(cfg.log_level == O2N_LOG_INFO && cfg.log_level_set);

    write_file(MAIN, "vibration = off\nconsole_mode = handheld\nlog_level = off\n");
    assert(o2n_config_load(&cfg, MAIN));
    o2n_config_game_defaults(&cfg, &gi);
    assert(cfg.vibration == O2N_VIB_OFF && cfg.vibration_set);
    assert(cfg.console_mode == O2N_CONSOLE_HANDHELD && cfg.console_mode_set);
    assert(cfg.log_level == O2N_LOG_OFF && cfg.log_level_set);
    assert(!remove(MAIN));

    write_file(game_ini, "title_id = 1\n"
                         "log_level = invalid\n"
                         "console_mode = tabletop\n");
    assert(o2n_game_info_load(&gi, game_ini));
    assert(gi.log_level_bad_line == 2 && !gi.log_level_set);
    assert(gi.console_mode_bad_line == 3 && !gi.console_mode_set);
    assert(!remove(game_ini));
}

int main(void)
{
    check_paths();
    O2nConfig defaults;
    assert(o2n_config_load(&defaults, MAIN) && defaults.selftest_cache);
    assert(!make_dir(ROOT) && !make_dir(GAMES) && !make_dir(GAME));
    static O2nGameInfo gi;
    assert(!o2n_game_info_load(NULL, MAIN));
    assert(!o2n_game_info_load(&gi, NULL));
    write_file(MAIN, "name = Test: Hero's Path\nname.zh-Hans = 测试 英雄之路\ntitle_id = 1\n");
    assert(o2n_game_info_load(&gi, MAIN));
    assert(!gi.lazy_alias && gi.zram_pools && !gi.gpu_cold && !gi.gpu_cold_pools);
    assert(gi.log_write_ms == 1000 && gi.log_sync_ms == 2000 && !gi.log_bad_line);
    assert(gi.memory_pack_card_layout == 1 && gi.memory_pack_card_warm);
    assert(!gi.memory_pack_card_read && !gi.memory_pack_card_readahead &&
           !gi.memory_pack_burst && !gi.resilience_bad_line);
    assert(!strcmp(gi.name, "Test: Hero's Path") && !strcmp(gi.name_zh_hans, "测试 英雄之路"));
    write_file(MAIN, "name = Test\uA789 Hero's Path\ntitle_id = 1\n");
    assert(o2n_game_info_load(&gi, MAIN) && !gi.name_zh_hans[0]);
    write_file(MAIN, "hide_dlc_settings = on\nzram_parallel = off\nzalias_probe = on\ntitle_id = 1\n");
    assert(o2n_game_info_load(&gi, MAIN) && !gi.mem_bad_line);
    write_file(MAIN, "hide_dlc_settings = off\nzram_parallel = legacy\nzalias_probe = legacy\ntitle_id = 1\n");
    assert(o2n_game_info_load(&gi, MAIN) && !gi.mem_bad_line);
    write_file(MAIN, "shader_memory_compact = on\ntitle_id = 1\n");
    assert(o2n_game_info_load(&gi, MAIN) && gi.shader_memory_compact && !gi.mem_bad_line);
    write_file(MAIN, "shader_memory_compact = bad\ntitle_id = 1\n");
    assert(o2n_game_info_load(&gi, MAIN) && !gi.shader_memory_compact && gi.mem_bad_line == 1);
    write_file(MAIN, "zram_store_mib = 64\nzram_applet_mib = 96\ntitle_id = 1\n");
    assert(o2n_game_info_load(&gi, MAIN) && gi.zram_store_mib == 64 && !gi.mem_bad_line);
    assert(gi.zram_applet_mib == 96);
    write_file(MAIN, "zram_applet_mib = 193\ntitle_id = 1\n");
    assert(o2n_game_info_load(&gi, MAIN) && !gi.zram_applet_mib && gi.mem_bad_line == 1);
    write_file(MAIN, "zram_store_mib = 65\ntitle_id = 1\n");
    assert(o2n_game_info_load(&gi, MAIN) && gi.zram_store_mib == 32 && gi.mem_bad_line == 1);
    assert(!gi.zram_applet_mib);
    write_file(MAIN, "title_id = 1\nlazy_alias = on\nzram_pools = on\ngpu_cold = off\n"
                     "gpu_cold_pools = on\n");
    assert(o2n_game_info_load(&gi, MAIN) && gi.lazy_alias && gi.zram_pools &&
           !gi.gpu_cold && gi.gpu_cold_pools && !gi.mem_bad_line);
    write_file(MAIN, "title_id = 1\nlazy_alias = off\nzram_pools = off\ngpu_cold = on\n");
    assert(o2n_game_info_load(&gi, MAIN) && !gi.lazy_alias && !gi.zram_pools &&
           gi.gpu_cold && !gi.mem_bad_line);
    write_file(MAIN, "title_id = 1\nlazy_alias = off\nmenu_memory = 0x31000 8192\n"
                     "menu_memory = 4096 0x1000\ndyn_ctl = 0x123450\n");
    assert(o2n_game_info_load(&gi, MAIN) && gi.menu_memory_n == 2 && !gi.mem_bad_line);
    assert(gi.menu_memory[0].at == 0x31000 && gi.menu_memory[0].size == 8192 &&
           gi.menu_memory[1].at == 4096 && gi.dyn_ctl == 0x123450);
    write_file(MAIN, "title_id = 1\nmenu_memory = 0x5439000 0xb40000\n"
                     "menu_memory = 0x2bc9d000 0xa00000\nmenu_memory = 0x599a4000 0xa00000\n"
                     "menu_memory = 0x5b37a000 0x1400000\nmenu_memory = 0x733a0000 0x1555000\n"
                     "menu_memory = 0x74dfb000 0x8400000\ndyn_ctl = 0x4c47e60\n");
    assert(o2n_game_info_load(&gi, MAIN) && gi.menu_memory_n == 6 && !gi.mem_bad_line);
    assert(gi.menu_memory[3].at + gi.menu_memory[3].size == 0x5c77a000 &&
           gi.menu_memory[5].size == 0x8400000 && gi.dyn_ctl == 0x4c47e60);
    write_file(MAIN, "title_id = 1\nmenu_memory = 0 4096\nmenu_memory = 0 8192\n"
                     "menu_memory = 1 4096\nmenu_memory = 4096 0\ndyn_ctl = 7\n");
    assert(o2n_game_info_load(&gi, MAIN) && gi.menu_memory_n == 1 &&
           gi.mem_bad_line == 3 && !gi.dyn_ctl);
    write_file(MAIN, "title_id = 1\n");
    assert(o2n_game_info_load(&gi, MAIN) && !gi.menu_memory_n && !gi.dyn_ctl);
    char long_line[768];
    snprintf(long_line, sizeof(long_line), "title_id = 1\n%-639s%s\nlog_sync_ms = invalid\n",
             "log_write_ms = 0", "log_sync_ms = 1");
    write_file(MAIN, long_line);
    assert(o2n_game_info_load(&gi, MAIN) && gi.resilience_bad_line == 2 && gi.log_bad_line == 3);
    assert(gi.log_write_ms == 1000 && gi.log_sync_ms == 2000);
    snprintf(long_line, sizeof(long_line), "title_id = 1\n%-640s", "log_write_ms = 0");
    write_file(MAIN, long_line);
    assert(o2n_game_info_load(&gi, MAIN) && gi.resilience_bad_line == 2 && gi.log_write_ms == 1000);
    snprintf(long_line, sizeof(long_line), "title_id = 1\n%-639s\r\nlog_sync_ms = 1",
             "log_write_ms = 0");
    write_file(MAIN, long_line);
    assert(o2n_game_info_load(&gi, MAIN) && !gi.resilience_bad_line && !gi.log_bad_line);
    assert(gi.log_write_ms == 0 && gi.log_sync_ms == 1);
    assert(!remove(MAIN));
    write_file(MAIN, "title_id = 1\n");
    assert(o2n_game_info_load(&gi, MAIN) && gi.channel_entries == 32768 &&
           gi.queue_memory_times == 8 && gi.ring_spill &&
           gi.replay_keep == O2N_REPLAY_KEEP_ON);
    write_file(MAIN, "title_id = 1\ngpu_channel_entries = 4096\ngpu_queue_memory = x16\n"
                     "gpu_ring_spill = off\ngpu_replay_keep = alternate\n");
    assert(o2n_game_info_load(&gi, MAIN) && gi.channel_entries == 4096 &&
           gi.queue_memory_times == 16 && !gi.ring_spill &&
           gi.replay_keep == O2N_REPLAY_KEEP_ALTERNATE);
    write_file(MAIN, "title_id = 1\ngpu_channel_entries = 2048\ngpu_queue_memory = fixed\n"
                     "gpu_ring_spill = on\ngpu_replay_keep = off\n");
    assert(o2n_game_info_load(&gi, MAIN) && gi.channel_entries == 2048 &&
           !gi.queue_memory_times && gi.ring_spill && gi.replay_keep == O2N_REPLAY_KEEP_OFF);
    write_file(MAIN, "title_id = 1\ngpu_channel_entries = 1234\ngpu_queue_memory = x3\n"
                     "gpu_ring_spill = maybe\ngpu_replay_keep = broken\n");
    assert(o2n_game_info_load(&gi, MAIN) && gi.channel_entries_bad_line == 2 &&
           gi.queue_memory_bad_line == 3 && gi.ring_spill_bad_line == 4 &&
           gi.replay_keep_bad_line == 5);
    assert(!remove(MAIN));
    check_fps_high();
    check_fg_target();
    check_game_defaults();
    check_sidecar_overrides();
    check_merge();
    check_modes();
    check_cleanup();
    check_category_removal();
    check_remove_all();
    assert(!drop_dir(GAMES) && !drop_dir(ROOT));
    puts("config sidecar tests passed");
    return 0;
}
