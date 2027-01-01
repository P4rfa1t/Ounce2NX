/* Link with common/{config,util,patch,peek,pgate,bisect,upscale,codec,log}.c.
   Supply an unused temporary INI path. */
#include "o2n/config.h"
#include "o2n/vibration.h"
#include <assert.h>
#include <stdio.h>

static O2nGameInfo game;

int main(int argc, char **argv)
{
    assert(argc == 2);
    O2nConfig cfg;
    o2n_config_defaults(&cfg);
    assert(cfg.selftest_cache && !cfg.docked_as_handheld);
    assert(cfg.vibration == 0);
    const char *modes[] = {"on", "half", "low", "soft", "off"};
    assert(O2N_VIB_ON == 0 && O2N_VIB_HALF == 1 && O2N_VIB_LOW == 2);
    assert(O2N_VIB_SOFT == 3 && O2N_VIB_OFF == 4);
    for (unsigned i = 0; i < O2N_ARRAY_SIZE(modes); i++) {
        FILE *settings = fopen(argv[1], "wb");
        assert(settings);
        assert(fprintf(settings, "vibration = %s\n", modes[i]) > 0);
        assert(!fclose(settings));
        assert(o2n_config_load(&cfg, argv[1]) && cfg.vibration == i);
        assert(o2n_config_save(&cfg, argv[1]));
        cfg.vibration = 99;
        assert(o2n_config_load(&cfg, argv[1]) && cfg.vibration == i);
    }
    cfg.selftest_cache = false;
    cfg.docked_as_handheld = true;
    assert(o2n_config_save(&cfg, argv[1]));
    assert(o2n_config_load(&cfg, argv[1]));
    assert(!cfg.selftest_cache && cfg.docked_as_handheld);
    FILE *f = fopen(argv[1], "wb");
    assert(f);
    assert(fputs("title_id = 1\nselftest_cache = off\ndocked_as_handheld = on\n", f) >= 0);
    assert(!fclose(f));
    assert(o2n_config_load(&cfg, argv[1]) && cfg.vibration == 0);
    assert(o2n_game_info_load(&game, argv[1]));
    assert(game.disable_selftest_cache && game.docked_as_handheld);
    assert(!game.gpu_point_fold && !game.gpu_shader_warm);
    f = fopen(argv[1], "wb");
    assert(f && fputs("title_id = 1\ngpu_point_fold = on\ngpu_shader_warm = on\n", f) >= 0);
    assert(!fclose(f) && o2n_game_info_load(&game, argv[1]));
    assert(game.gpu_point_fold && game.gpu_shader_warm && !game.resilience_bad_line);
    f = fopen(argv[1], "wb");
    assert(f && fputs("title_id = 1\ngpu_point_fold = auto\ngpu_shader_warm = off\n", f) >= 0);
    assert(!fclose(f) && o2n_game_info_load(&game, argv[1]));
    assert(game.resilience_bad_line == 2 && !game.gpu_shader_warm);
    puts("Wave 3A config tests passed");
}
