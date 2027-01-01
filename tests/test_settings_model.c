/* Exercise the full option table through the game parser, UI model and settings files. */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "o2n/settings_model.h"

static O2nGameInfo game;
static O2nOptionRow rows[O2N_OPTION_MAX];

static void check_rate_file(const char *path, const char *rate, bool legacy_off)
{
    FILE *f = fopen(path, "rb");
    assert(f);
    char text[4096];
    size_t n = fread(text, 1, sizeof(text) - 1, f);
    assert(feof(f) && !ferror(f) && !fclose(f));
    text[n] = 0;
    const char *line = strstr(text, "raw_spill_rate");
    if (rate) {
        char expected[64];
        snprintf(expected, sizeof(expected), "raw_spill_rate = %s\n", rate);
        assert(line && !strncmp(line, expected, strlen(expected)));
        assert(!strstr(line + 1, "raw_spill_rate") && !strstr(text, "raw_spill_adaptive"));
    } else {
        assert(!line);
    }
    assert(!!strstr(text, "raw_spill_adaptive = off\n") == legacy_off);
}

static void raw_spill(void)
{
    const char *paths[] = {"global.ini", "game-settings.ini"};
    const char *ext[] = {"global.ext.ini", "game-settings.ext.ini"};
    const char *rates[] = {"auto", "1", "2", "4", "8"};
    const unsigned values[] = {0, 1, 2, 4, 8};
    O2nConfig def, global, local, launch;
    o2n_config_defaults(&def);
    game.raw_spill_adaptive = true;
    bool adaptive;
    for (unsigned i = 0; i < 2; ++i) {
        FILE *f = fopen(paths[i], "wb");
        assert(f && fputs("raw_spill_adaptive = off\n", f) >= 0 && !fclose(f));
        assert(o2n_config_load(&local, paths[i]));
        assert(!o2n_raw_spill_choice(&local));
        o2n_raw_spill_set(&local, 0);
        local.overlay = true;
        assert(o2n_config_save_changed(&local, &def, paths[i]));
        check_rate_file(paths[i], NULL, true);
        check_rate_file(ext[i], NULL, true);
        assert(o2n_config_load(&local, paths[i]) && !local.raw_spill_adaptive);
    }
    assert(o2n_config_load(&global, paths[0]));
    launch = def;
    o2n_config_inherit_raw_spill(&launch, &global);
    assert(!o2n_config_raw_rate(&launch, &game, &adaptive) && !adaptive);
    assert(!o2n_raw_spill_save(paths[0], 6));
    for (unsigned i = 0; i < 5; ++i) {
        assert(o2n_raw_spill_save(paths[0], i + 1));
        assert(o2n_config_load(&global, paths[0]) && o2n_raw_spill_choice(&global) == i + 1);
        check_rate_file(paths[0], rates[i], false);
        check_rate_file(ext[0], rates[i], false);
        assert(o2n_config_load(&local, paths[1]) && !o2n_raw_spill_choice(&local));
        launch = local;
        o2n_config_inherit_raw_spill(&launch, &global);
        assert(o2n_config_raw_rate(&launch, &game, &adaptive) == values[i] && adaptive == !i);
        local.start_screen = !local.start_screen;
        assert(o2n_config_save_changed(&local, &def, paths[1]));
        check_rate_file(paths[1], NULL, i == 0);
        unsigned j = (i + 1) % 5;
        o2n_raw_spill_set(&local, j + 1);
        assert(o2n_config_save_changed(&local, &def, paths[1]));
        check_rate_file(paths[1], rates[j], false);
        check_rate_file(ext[1], rates[j], false);
        assert(o2n_config_load(&local, paths[1]) && o2n_raw_spill_choice(&local) == j + 1);
        assert(local.overlay);
        launch = local;
        o2n_config_inherit_raw_spill(&launch, &global);
        assert(o2n_config_raw_rate(&launch, &game, &adaptive) == values[j] && adaptive == !j);
        assert(o2n_raw_spill_save(paths[1], 0));
        check_rate_file(paths[1], NULL, false);
        check_rate_file(ext[1], NULL, false);
    }
    assert(o2n_raw_spill_save(paths[0], 0));
    assert(o2n_config_load(&global, paths[0]) && !o2n_raw_spill_choice(&global));
    game.raw_spill_rate_set = true;
    game.raw_spill_rate = 4;
    launch = def;
    o2n_config_inherit_raw_spill(&launch, &global);
    assert(!launch.overlay && o2n_config_raw_rate(&launch, &game, &adaptive) == 4 && !adaptive);
    o2n_raw_spill_set(&global, 1);
    o2n_config_inherit_raw_spill(&launch, &global);
    assert(!o2n_config_raw_rate(&launch, &game, &adaptive) && adaptive);
    for (unsigned i = 0; i < 2; ++i) {
        assert(!remove(paths[i]) && !remove(ext[i]));
    }

    /* A new card needs no existing settings file. An unmarked primary can
       then inherit the rate from its sidecar until the next explicit edit. */
    assert(o2n_raw_spill_save(paths[0], 0));
    assert(o2n_raw_spill_save(paths[0], 2));
    check_rate_file(paths[0], "1", false);
    check_rate_file(ext[0], "1", false);
    FILE *f = fopen(paths[0], "wb");
    const char *custom = "# Keep this comment\nunknown_key = keep\n";
    assert(f && fputs(custom, f) >= 0 && !fclose(f));
    assert(o2n_config_load(&global, paths[0]) && o2n_raw_spill_choice(&global) == 2);
    assert(o2n_raw_spill_save(paths[0], 0));
    check_rate_file(paths[0], NULL, false);
    check_rate_file(ext[0], NULL, false);
    f = fopen(paths[0], "rb");
    char text[512] = {0};
    assert(f && fread(text, 1, sizeof(text) - 1, f) > 0 && !fclose(f));
    assert(strstr(text, custom));
    assert(!remove(paths[0]) && !remove(ext[0]));
}

int main(void)
{
    raw_spill();
    const char *profile = "capacity-game.ini";
    const char *settings = "capacity.ini";
    FILE *f = fopen(profile, "wb");
    assert(f);
    fprintf(f, "title_id = 1\n");
    for (unsigned i = 0; i < O2N_OPTION_MAX; i++) {
        fprintf(f, "option = test:%010u off Test: %u\n", i, i);
        fprintf(f, "patch = @test:%010u main+0x0 0x1 0x2\n", i);
    }
    assert(!fclose(f));
    assert(o2n_game_info_load(&game, profile));
    assert(!game.option_bad_line && !game.patch_bad && game.option_count == 96);
    assert(game.patch_count == O2N_OPTION_MAX);
    assert(game.patch[O2N_OPTION_MAX - 1].option == O2N_OPTION_MAX);
    assert(o2n_option_rows(&game, rows, O2N_OPTION_MAX) == 1);
    assert(o2n_option_row_choices(rows) == O2N_OPTION_MAX + 1);

    O2nConfig cfg, defaults;
    o2n_config_defaults(&cfg);
    assert(o2n_option_row_set(&game, &cfg, rows, O2N_OPTION_MAX));
    assert(!o2n_config_set_option(&cfg, "overflow", true));
    o2n_config_defaults(&defaults);
    assert(o2n_config_save_changed(&cfg, &defaults, settings));
    assert(o2n_config_load(&cfg, settings));
    o2n_config_prune_options(&cfg, &game);
    assert(cfg.option_count == O2N_OPTION_MAX);
    assert(o2n_option_row_choice(&game, &cfg, rows) == O2N_OPTION_MAX);
    for (unsigned i = 0; i < O2N_OPTION_MAX; i++) {
        assert(!strcmp(cfg.option_name[i], game.option[i].name));
        assert(cfg.option_on[i] == (i == O2N_OPTION_MAX - 1));
    }

    f = fopen(profile, "ab");
    assert(f && fputs("option = extra off Extra\n", f) >= 0 && !fclose(f));
    assert(o2n_game_info_load(&game, profile));
    assert(game.option_bad_line == 2 + 2 * O2N_OPTION_MAX && game.option_count == O2N_OPTION_MAX);
    assert(!remove(profile) && !remove(settings) && !remove("capacity.ext.ini"));
    puts("settings model capacity passed");
    return 0;
}
