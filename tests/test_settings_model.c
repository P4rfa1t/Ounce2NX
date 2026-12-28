/* Exercise the full option table through the game parser, UI model and settings files. */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "o2n/settings_model.h"

static O2nGameInfo game;
static O2nOptionRow rows[O2N_OPTION_MAX];

int main(void)
{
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
