/* Run in the staged romfs/ounce2nx folder before shipping a lab NSP.
 * Exercise the same parsers, layout, rewrite and hook logic as boot.c. */
#include "o2n/packed.h"
#include "o2n/npdm.h"
#include "o2n/hook.h"
#include "o2n/layout.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char error[256];
#define REQUIRE(x) do { if (!(x)) { fprintf(stderr, "%s failed: %s\n", #x, error); exit(1); } } while (0)

static bool input(void *ctx, uint64_t offset, void *dst, size_t n)
{
    return fseek(ctx, (long)offset, SEEK_SET) == 0 && fread(dst, 1, n, ctx) == n;
}

#include "../../src/runtime/nvn_shader_identity.h"
#include "o2n/romfs.h"

static void check_resources(const O2nDump *dump)
{
    REQUIRE(!strcmp(dump->romfs, "game/base/romfs"));
    FILE *f = fopen("game/base/romfs.o2n-pack/index", "rb");
    uint8_t data[4096];
    REQUIRE(f);
    size_t n = fread(data, 1, sizeof(data), f);
    REQUIRE(feof(f) && !ferror(f));
    fclose(f);
    O2nRomfsPackIndex ix;
    O2nRomfsPackItem item;
    REQUIRE(!o2n_romfs_pack_open(data, n, &ix, error, sizeof(error)));
    REQUIRE(ix.count == 1 && ix.parts == 1 && !ix.holes && ix.sizes[0] == (32u << 20));
    REQUIRE(o2n_romfs_pack_next(data, n, &ix, &item, error, sizeof(error)) == 1);
    REQUIRE(!item.dir && !item.offset && item.size == ix.sizes[0]);
    REQUIRE(item.path_len == 9 && !memcmp(item.path, "zones.bin", 9));
    O2nRomfsEntry entry = {"zones.bin", item.size, false};
    REQUIRE(!o2n_romfs_pack_next(data, n, &ix, &item, error, sizeof(error)));
    O2nRomfsImage image;
    REQUIRE(!o2n_romfs_build(&entry, 1, &image, error, sizeof(error)));
    REQUIRE(image.file_count == 1 && image.files[0].offset == 0x200);
    o2n_romfs_free(&image);
    f = fopen("game/base/romfs.o2n-pack/0", "rb");
    REQUIRE(f);
    for (uint32_t i = 0; i < 8192; i++) {
        uint32_t sector[] = {i, ~i, i * 7919, 0x3342414c};
        REQUIRE(fread(data, 1, sizeof(data), f) == sizeof(data));
        for (size_t j = 0; j < sizeof(data); j += sizeof(sector))
            REQUIRE(!memcmp(data + j, sector, sizeof(sector)));
    }
    REQUIRE(fgetc(f) == EOF && !ferror(f));
    fclose(f);
    puts("Title pack index, virtual offset 0x200 and 8192 pages OK");
}

static void check_city(void)
{
    FILE *f = fopen("game/shaders.pack", "rb");
    O2nPackHeader h;
    O2nPackIndex index[2048];
    REQUIRE(f && fread(&h, sizeof(h), 1, f) == 1 && h.count == 2048);
    REQUIRE(!memcmp(h.magic, "O2NSHPK1", 8) && fread(index, sizeof(index), 1, f) == 1);
    uint32_t ctl[18] = {0x98761234, 0xc9, [12] = 72, [16] = 256, [17] = 256};
    uint32_t code[64] = {0x3342414c};
    uint8_t head[72];
    o2n_shader_head(head, (const uint8_t *)ctl);
    for (unsigned i = 0; i < h.count; i++) {
        code[1] = i;
        uint64_t key = o2n_shader_registration_key(head, (const uint8_t *)code, 256, 256);
        unsigned j = 0;
        while (j < h.count && index[j].key < key) j++;
        REQUIRE(j < h.count && index[j].key == key && index[j].size >= 32);
        uint8_t data[32];
        REQUIRE(!fseek(f, index[j].off, SEEK_SET) && fread(data, sizeof(data), 1, f) == 1);
        REQUIRE(data[0] == (i & 1 ? 4 : 0) && !memcmp(data + 8, "DKSH", 4));
    }
    fclose(f);
    puts("2048 shader registrations and module stages OK");
}

int main(void)
{
    check_city();
    static O2nGameInfo gi;
    static O2nArenaLayout layout;
    static O2nDump dump;
    static O2nPacked pk;
    O2nNpdm np;
    REQUIRE(o2n_packed_fits(".", &pk));
    REQUIRE(o2n_game_info_load(&gi, "game/game.ini"));
    REQUIRE(gi.title_id == pk.title_id && !gi.mem_bad_line && !gi.resilience_bad_line);
    REQUIRE(gi.memory == O2N_MEMORY_LAZY && gi.ram_compression && gi.lazy_chunk_kib == 64);
    REQUIRE(gi.memory_pack_card_mib && gi.memory_pack_card_heap && gi.memory_oom_wait_s == 5);
    REQUIRE(o2n_dump_discover("game", &dump, error, sizeof(error)) == 0);
    check_resources(&dump);
    REQUIRE(dump.module_count == 2 && !strcmp(dump.modules[0], "rtld") && !strcmp(dump.modules[1], "main"));
    FILE *f = fopen("game/base/exefs/main.npdm", "rb");
    uint8_t scratch[65536];
    REQUIRE(f);
    size_t n = fread(scratch, 1, sizeof(scratch), f);
    fclose(f);
    REQUIRE(o2n_npdm_parse(scratch, n, &np, error, sizeof(error)) == 0);
    REQUIRE(np.program_id == pk.title_id && np.is_64bit && !np.switch2);
    uint8_t *image[2];
    O2nRewriteOptions opt = {.gate_entry = 0x200000, .pacga_entry = 0x210000};
    for (unsigned i = 0; i < 2; i++) {
        f = fopen(i ? "game/base/exefs/main" : "game/base/exefs/rtld", "rb");
        REQUIRE(f && !fseek(f, 0, SEEK_END));
        long len = ftell(f);
        REQUIRE(len > 0 && input(f, 0, scratch, 256));
        O2nNsoHeader h;
        REQUIRE(!o2n_nso_parse(scratch, 256, len, &h, error, sizeof(error)));
        o2n_layout_add(&layout, dump.modules[i], &h);
        O2nModuleLayout *m = &layout.mod[i];
        image[i] = calloc(1, m->size);
        REQUIRE(image[i] && !o2n_nso_load(&h, input, f, len, image[i], m->size, scratch,
                                           sizeof(scratch), error, sizeof(error)));
        fclose(f);
        O2nRewriteStats stats;
        o2n_rewrite_scan((uint32_t *)image[i], h.seg[0].size / 4, &opt, &stats);
        REQUIRE(!stats.unsupported);
        m->patch_words = stats.patch_words;
        if (i) {
            unsigned needed[] = {1, 6, 8, 9, 0x21, 0x27, 0x29, 0x2c, 0x2d, 0x30, 0x31};
            for (unsigned j = 0; j < sizeof(needed) / sizeof(*needed); j++) {
                unsigned svc = needed[j];
                REQUIRE(o2n_npdm_has_svc(&np, svc));
                REQUIRE(stats.svc_seen[svc / 8] & (1u << (svc % 8)));
            }
        }
    }
    REQUIRE(o2n_layout_finish(&layout, o2n_hook_reserve_words(1), 0));
    O2nModuleLayout *m = &layout.mod[1];
    REQUIRE(*(uint32_t *)image[0] == (0x14000000u | (m->offset - layout.mod[0].offset) / 4));
    const O2nHookDef def = {"nvnBootstrapLoader", 0x220000};
    o2n_hook_catalog_reset();
    o2n_hook_request(def.name, false);
    for (unsigned i = 0; i < 2; i++) o2n_hook_index(image[i], layout.mod[i].size, &layout.mod[i].hdr);
    uint64_t hook = o2n_hook_find(image[1], m->size, &m->hdr, def.name);
    REQUIRE(hook && hook < m->hdr.seg[0].size);
    O2nRewriteStats stats;
    O2nRewriteTarget target = {.text = (uint32_t *)image[1], .text_words = m->hdr.seg[0].size / 4,
        .text_addr = 0x80000000 + m->offset, .patch_addr = 0x80000000 + layout.patch[0].offset,
        .patch_cap = layout.patch[0].size / 4, .patch = calloc(1, layout.patch[0].size)};
    REQUIRE(target.patch && !o2n_rewrite_apply(&target, &opt, &stats, error, sizeof(error)));
    bool installed = false;
    REQUIRE(o2n_hook_install(image[1], m->size, &m->hdr, target.text_addr, &target,
                             &def, 1, &installed, error, sizeof(error)) == 1 && installed);
    REQUIRE((target.text[hook / 4] >> 26) == 5);
    printf("%s: rtld -> main +%#llx, %u SVC sites, NVN hook at %#llx, swap %u MiB\n",
           pk.folder, (unsigned long long)m->offset, stats.sites[O2N_SITE_SVC],
           (unsigned long long)hook, gi.memory_pack_card_mib);
    free(target.patch);
    free(image[0]);
    free(image[1]);
    return 0;
}
