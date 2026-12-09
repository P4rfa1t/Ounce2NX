#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "o2n/config.h"
#include "o2n/settings_model.h"

int main(int argc, char **argv)
{
    assert(argc == 3); /* temporary game.ini and settings.ini paths */
    static O2nGameInfo game;
    O2nConfig cfg;
    FILE *f = fopen(argv[1], "wb");
    assert(f);
    assert(fputs("title_id = 1\ntexture_size = 256\n", f) >= 0);
    assert(fclose(f) == 0);
    assert(o2n_game_info_load(&game, argv[1]));
    assert(game.texture_size_bad_line == 0);
    assert(game.texture_size == 256);

    o2n_config_defaults(&cfg);
    o2n_config_game_defaults(&cfg, &game);
    assert(cfg.texture_size_set && cfg.texture_size == 256);
    assert(o2n_texture_choices() == 5);
    assert(o2n_texture_choice(&cfg) == 4);

    char value[16];
    o2n_texture_value(4, value, sizeof(value));
    assert(strcmp(value, "256") == 0);
    o2n_texture_set(&cfg, 3);
    assert(cfg.texture_size == 512 && o2n_texture_choice(&cfg) == 3);
    o2n_texture_set(&cfg, 4);
    assert(cfg.texture_size_set && cfg.texture_size == 256);
    assert(o2n_config_save(&cfg, argv[2]));

    bool written = false;
    f = fopen(argv[2], "rb");
    assert(f);
    char line[128];
    while (fgets(line, sizeof(line), f)) {
        if (strcmp(line, "texture_size = 256\n") == 0) {
            written = true;
        }
    }
    assert(fclose(f) == 0);
    assert(written);
    assert(o2n_config_load(&cfg, argv[2]));
    assert(cfg.texture_size_set && cfg.texture_size == 256);
    assert(o2n_texture_choice(&cfg) == 4);

    o2n_texture_set(&cfg, 0);
    o2n_config_game_defaults(&cfg, &game);
    assert(cfg.texture_size_set && cfg.texture_size == 0);
    assert(o2n_texture_choice(&cfg) == 0);
    puts("texture size: profile default, choices, and settings round trip passed");
    return 0;
}
