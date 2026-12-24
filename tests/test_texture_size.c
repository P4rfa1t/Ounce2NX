#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "o2n/blocklinear.h"
#include "o2n/config.h"
#include "o2n/settings_model.h"
#include "o2n/texture_size.h"

/* deko3d's non-layered 2D BC layout: floor the mip dimensions in pixels,
   then round to 4x4 blocks before calculating the GOB pitch and height. */
static uint32_t bc_blocks(uint32_t pixels, uint32_t level)
{
    pixels >>= level;
    return pixels ? (pixels + 3) / 4 : 1;
}

static void check_npot_tail(uint32_t w, uint32_t h, uint32_t bytes_per_block, uint32_t cut,
                            uint32_t levels,
                            uint64_t expected_lead, uint64_t expected_tail)
{
    uint64_t lead = 0, full = 0, tail = 0;
    uint32_t cut_tile_h = o2n_bl_level_tile_h(4, bc_blocks(h, cut));
    for (uint32_t level = 0; level < levels; level++) {
        uint32_t width_bytes = bc_blocks(w, level) * bytes_per_block;
        uint32_t rows = bc_blocks(h, level);
        uint32_t tile_h = o2n_bl_level_tile_h(4, rows);
        if (level < cut) {
            lead += o2n_bl_size(width_bytes, rows, tile_h);
        } else {
            uint32_t tail_level = level - cut;
            uint32_t tail_width = bc_blocks(w >> cut, tail_level) * bytes_per_block;
            uint32_t tail_rows = bc_blocks(h >> cut, tail_level);
            uint32_t tail_tile_h = o2n_bl_level_tile_h(cut_tile_h, tail_rows);
            assert(full - lead == tail);
            assert(width_bytes == tail_width && rows == tail_rows && tile_h == tail_tile_h);
            tail += o2n_bl_size(tail_width, tail_rows, tail_tile_h);
        }
        full += o2n_bl_size(width_bytes, rows, tile_h);
    }
    assert(lead == expected_lead && tail == expected_tail);
    assert(lead + tail == full);
}

int main(int argc, char **argv)
{
    /* These chain totals also match the storage reported by the runtime.
       That does not independently verify the source assets' layout. */
    check_npot_tail(6544, 8048, 16, 5, 13, 71483392, 74752);
    check_npot_tail(2904, 4088, 16, 4, 12, 15851520, 67584);
    assert(o2n_texture_mip_cut(6544, 8048, 13, 256) == 0);
    assert(o2n_texture_mip_cut(2904, 4088, 12, 256) == 0);
    check_npot_tail(5150, 4840, 16, 1, 13, 26378240, 9486336);
    check_npot_tail(5150, 4840, 16, 2, 13, 32972800, 2891776);
    check_npot_tail(5150, 4840, 16, 5, 13, 35807232, 57344);
    check_npot_tail(5196, 2776, 16, 1, 13, 15974400, 5804544);
    check_npot_tail(5196, 2776, 16, 2, 13, 19980288, 1798656);
    check_npot_tail(5196, 2776, 16, 5, 13, 21745664, 33280);
    check_npot_tail(5150, 4840, 8, 1, 13, 13189120, 4790784);
    check_npot_tail(5196, 2776, 8, 1, 13, 8011776, 2923008);
    /* 160x151 BC7 rounds to 40x38 blocks. A separately chosen 4-GOB
       height and the inherited 8-GOB height use equal total bytes. */
    assert(o2n_bl_size(640, 38, 2) == 40960 && o2n_bl_size(640, 38, 3) == 40960);
    assert(o2n_bl_offset(64, 0, 640, 2) == 2048);
    assert(o2n_bl_offset(64, 0, 640, 3) == 4096);
    assert(o2n_texture_mip_cut(5150, 4840, 13, 256) == 0);
    assert(o2n_texture_mip_cut(5196, 2776, 13, 256) == 0);
    assert(o2n_texture_mip_cut(1920, 1080, 11, 256) == 0);
    assert(o2n_texture_mip_cut(2048, 1080, 12, 256) == 0);
    assert(o2n_texture_mip_cut(1920, 2048, 12, 256) == 0);
    assert(o2n_texture_mip_cut(4096, 4096, 13, 256) == 4);
    assert(o2n_texture_mip_cut(2048, 4096, 13, 256) == 4);
    assert(o2n_texture_mip_cut(1024, 512, 11, 256) == 2);
    assert(o2n_texture_mip_cut(1024, 512, 2, 256) == 1);
    assert(o2n_texture_mip_cut(1024, 512, 1, 256) == 0);
    assert(o2n_texture_mip_cut(1024, 512, 11, 0) == 0);
    assert(o2n_texture_mip_cut(256, 128, 9, 256) == 0);
    assert(o2n_texture_mip_cut(2048, 2048, 12, 128) == 4);
    assert(o2n_texture_mip_cut(1024, 128, 11, 128) == 1);
    assert(o2n_texture_mip_cut(1024, 256, 11, 256) == 1);
    assert(o2n_texture_mip_cut(1024, 130, 11, 128) == 0);
    NvnTex cubes = {.target = NVN_TARGET_CUBEMAP_ARRAY, .width = 256, .height = 256,
                    .depth = 78, .levels = 6, .format = 0x3f};
    uint32_t cut = 1;
    assert(o2n_cut_candidate(&cubes, 128, false, &cut) == O2N_CUT_SHAPE && !cut);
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
    assert(o2n_texture_choices() == 6);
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

    o2n_texture_value(5, value, sizeof(value));
    assert(strcmp(value, "128") == 0);
    o2n_texture_set(&cfg, 5);
    assert(cfg.texture_size_set && cfg.texture_size == 128);
    assert(o2n_config_save(&cfg, argv[2]));
    assert(o2n_config_load(&cfg, argv[2]));
    assert(cfg.texture_size_set && cfg.texture_size == 128);
    assert(o2n_texture_choice(&cfg) == 5);

    f = fopen(argv[1], "wb");
    assert(f);
    assert(fputs("title_id = 1\ntexture_size = 128\n", f) >= 0);
    assert(fclose(f) == 0);
    assert(o2n_game_info_load(&game, argv[1]));
    assert(!game.texture_size_bad_line && game.texture_size == 128);

    o2n_texture_set(&cfg, 0);
    o2n_config_game_defaults(&cfg, &game);
    assert(cfg.texture_size_set && cfg.texture_size == 0);
    assert(o2n_texture_choice(&cfg) == 0);
    puts("texture size: mip cuts, profile default, choices, and settings round trip passed");
    return 0;
}
