/* Host test driven by test_romfs_pack.py. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "o2n/dump.h"
#include "o2n/romfs.h"
#include "o2n/util.h"

#define MOVIE u8"nested/\u96ea/\u6620\u753b.bin"
#define MOVIE_SIZE 6300u
#define RANGE_OFF 270u
#define RANGE_SIZE 4700u

typedef struct {
    O2nRomfsImgManifest manifest;
    FILE *files[O2N_ROMFS_MAX_PARTS];
    unsigned splits;
} Split;

static bool read_split(void *ctx, uint64_t off, void *dst, size_t size)
{
    Split *s = ctx;
    uint8_t *out = dst;
    unsigned pieces = 0;
    while (size) {
        uint32_t k;
        uint64_t in, left;
        if (!o2n_romfs_part_at(s->manifest.chunk_sizes, s->manifest.chunks,
                               off, &k, &in, &left)) {
            return false;
        }
        size_t n = left < size ? (size_t)left : size;
        assert(in < 32768);
        if (fseek(s->files[k], (long)in, SEEK_SET) || fread(out, 1, n, s->files[k]) != n) {
            return false;
        }
        off += n;
        out += n;
        size -= n;
        pieces++;
    }
    s->splits += pieces > 1;
    return true;
}

static uint8_t movie_byte(uint64_t off)
{
    return (uint8_t)(off * 37 + 11);
}

static uint8_t original(const O2nRomfsImage *img, uint64_t off)
{
    O2nRomfsSpan s;
    assert(o2n_romfs_span(img, off, 1, &s));
    if (s.kind == O2N_ROMFS_SPAN_MEM) {
        return *s.mem;
    }
    if (s.kind == O2N_ROMFS_SPAN_ZERO) {
        return 0;
    }
    if (img->files[s.file].entry == 0) {
        return movie_byte(s.file_off);
    }
    assert(img->files[s.file].entry == 1);
    return ((const uint8_t *)"root")[s.file_off];
}

static void compare_image(Split *s)
{
    O2nRomfsEntry entries[] = {{MOVIE, MOVIE_SIZE, false}, {"z.txt", 4, false},
                              {"nested/empty", 0, false}, {"nested/empty_dir", 0, true}};
    O2nRomfsImage img;
    char err[128];
    assert(o2n_romfs_build(entries, O2N_ARRAY_SIZE(entries), &img, err, sizeof(err)) == 0);
    assert(s->manifest.total_size == img.size);
    uint8_t *all = malloc((size_t)img.size);
    assert(all && read_split(s, 0, all, (size_t)img.size));
    for (uint64_t off = 0; off < img.size; off++) {
        assert(all[off] == original(&img, off));
    }
    free(all);
    o2n_romfs_free(&img);
}

static void test_overlay(Split *s, const O2nRomfsImgHeader *header, uint64_t data_off)
{
    uint8_t pack[O2N_ROVL_HEADER + O2N_ROVL_ENTRY + RANGE_SIZE] = O2N_ROVL_MAGIC;
    uint8_t original_bytes[O2N_ROVL_CHECK];
    const uint64_t image_off = header->data_off + data_off + RANGE_OFF;
    const unsigned pack_data = O2N_ROVL_HEADER + O2N_ROVL_ENTRY;
    assert(read_split(s, image_off, original_bytes, sizeof(original_bytes)));
    uint64_t hash = o2n_fnv64(O2N_FNV64_INIT, original_bytes, sizeof(original_bytes));
    o2n_wr32(pack + 8, 1);
    o2n_wr32(pack + 12, O2N_ROVL_ENTRY);
    uint8_t *entry = pack + O2N_ROVL_HEADER;
    memcpy(entry, MOVIE, sizeof(MOVIE));
    o2n_wr64(entry + 0x100, MOVIE_SIZE);
    o2n_wr64(entry + 0x108, RANGE_OFF);
    o2n_wr64(entry + 0x110, RANGE_SIZE);
    o2n_wr64(entry + 0x118, pack_data);
    o2n_wr64(entry + 0x120, hash);
    memset(pack + pack_data, 0xA7, RANGE_SIZE);

    O2nRovlEntry rovl;
    char err[128];
    assert(o2n_rovl_parse(pack, pack_data, sizeof(pack), &rovl, 1, err, sizeof(err)) == 1);
    uint64_t file_off, file_size;
    assert(o2n_romfs_img_find(header, read_split, s, rovl.path, &file_off, &file_size));
    assert(file_off == data_off && file_size == rovl.file_size);
    assert(rovl.check == o2n_fnv64(O2N_FNV64_INIT, original_bytes, O2N_ROVL_CHECK));
    assert(rovl.check != o2n_fnv64(O2N_FNV64_INIT, original_bytes + 1, O2N_ROVL_CHECK - 1));

    O2nRovl range = {0, header->data_off + file_off + rovl.offset, rovl.length, rovl.data};
    uint8_t served[MOVIE_SIZE];
    uint64_t base = header->data_off + file_off;
    for (uint64_t done = 0; done < sizeof(served);) {
        uint64_t src;
        uint32_t index;
        uint64_t n = o2n_rovl_piece(&range, 1, 0, base + done, sizeof(served) - done,
                                    &src, &index);
        assert(n > 0);
        if (src == UINT64_MAX) {
            assert(read_split(s, base + done, served + done, (size_t)n));
        } else {
            assert(index == 0 && src + n <= sizeof(pack));
            memcpy(served + done, pack + src, (size_t)n);
        }
        done += n;
    }
    for (size_t k = 0; k < sizeof(served); k++) {
        assert(served[k] == (k >= RANGE_OFF && k < RANGE_OFF + RANGE_SIZE ? 0xA7 : movie_byte(k)));
    }
}

static void test_image(const char *dir, bool split)
{
    Split s = {0};
    char path[1024], text[O2N_ROMFS_IMG_MANIFEST_MAX];
    snprintf(path, sizeof(path), "%s/" O2N_ROMFS_IMG_MANIFEST, dir);
    FILE *f = fopen(path, "rb");
    assert(f);
    size_t n = fread(text, 1, sizeof(text), f);
    assert(feof(f));
    fclose(f);
    assert(o2n_romfs_img_manifest_parse(text, n, &s.manifest));
    assert((s.manifest.chunks > 1) == split);
    for (uint32_t i = 0; i < s.manifest.chunks; i++) {
        snprintf(path, sizeof(path), "%s/%s.%03u", dir, s.manifest.id, i);
        s.files[i] = fopen(path, "rb");
        assert(s.files[i]);
    }
    O2nRomfsImgHeader header;
    uint8_t hdr[O2N_ROMFS_HEADER_SIZE];
    assert(read_split(&s, 0, hdr, sizeof(hdr)));
    assert(o2n_romfs_img_header_parse(hdr, s.manifest.total_size, &header));
    assert(!o2n_romfs_img_header_parse(hdr, s.manifest.total_size - 1, &header));
    uint64_t offset, size;
    assert(o2n_romfs_img_find(&header, read_split, &s, MOVIE, &offset, &size));
    assert(size == MOVIE_SIZE);
    if (split) {
        uint32_t first, last;
        uint64_t in, left;
        assert(o2n_romfs_part_at(s.manifest.chunk_sizes, s.manifest.chunks,
                                 header.data_off + offset + RANGE_OFF, &first, &in, &left));
        assert(o2n_romfs_part_at(s.manifest.chunk_sizes, s.manifest.chunks,
                                 header.data_off + offset + RANGE_OFF + O2N_ROVL_CHECK - 1,
                                 &last, &in, &left));
        assert(first < last);
    }
    test_overlay(&s, &header, offset);
    assert(o2n_romfs_img_find(&header, read_split, &s, "nested/empty", &offset, &size));
    assert(size == 0);
    const char *missing[] = {"hidden/data", "nested/only_hidden/file", "nested/empty_dir",
                             "nested//empty", "/z.txt", "z.txt/", "Z.txt", ""};
    for (size_t i = 0; i < O2N_ARRAY_SIZE(missing); i++) {
        assert(!o2n_romfs_img_find(&header, read_split, &s, missing[i], &offset, &size));
    }
    o2n_wr64(hdr + 0x38, UINT64_MAX - 3);
    assert(!o2n_romfs_img_header_parse(hdr, s.manifest.total_size, &header));
    assert(read_split(&s, 0, hdr, sizeof(hdr)));
    o2n_wr64(hdr + 0x18, o2n_rd64(hdr + 0x08));
    assert(!o2n_romfs_img_header_parse(hdr, s.manifest.total_size, &header));
    compare_image(&s);
    assert((s.splits != 0) == split);
    for (uint32_t i = 0; i < s.manifest.chunks; i++) {
        fclose(s.files[i]);
    }
}

static void test_manifest(void)
{
    static const char common[] = "format = " O2N_ROMFS_IMG_FORMAT "\nid = 0123456789abcdef\n";
    static const char *const cases[] = {
        "total_size = 11\nchunk_size = 6\nchunks = 2\nchunk_0 = 6\nchunk_1 = 5",
        "total_size = 10\nchunk_size = 6\nchunks = 2\nchunk_0 = 6\nchunk_1 = 5",
        "total_size = 11\nchunk_size = 6\nchunks = 2\nchunk_0 = 6\nchunk_0 = 5",
        "total_size = 11\nchunk_size = 6\nchunks = 2\nchunk_0 = 6\nchunk_2 = 5",
        "total_size = 6\nchunk_size = 6\nchunks = 1\nchunk_0 = 6\nchunk_1 = 1",
        "total_size = 6\nchunk_size = 5\nchunks = 1\nchunk_0 = 6",
        "total_size = 6\nchunk_size = 6\nchunks = 0\nchunk_0 = 6",
        "total_size = 6\nchunk_size = 6\nchunks = 65\nchunk_0 = 6",
        "total_size = 18446744073709551616\nchunk_size = 6\nchunks = 1\nchunk_0 = 6",
        "total_size = 0\nchunk_size = 6\nchunks = 1\nchunk_0 = 0",
        "total_size = 6\nchunk_size = 6\nchunks = 1\nchunk_00 = 6",
    };
    O2nRomfsImgManifest m;
    char text[256];
    for (size_t i = 0; i < O2N_ARRAY_SIZE(cases); i++) {
        int n = snprintf(text, sizeof(text), "%s%s", common, cases[i]);
        assert(o2n_romfs_img_manifest_parse(text, (size_t)n, &m) == (i == 0));
        if (i == 0) {
            assert(m.chunks == 2 && m.chunk_sizes[1] == 5 && m.total_size == 11);
            text[0] = 'F';
            assert(!o2n_romfs_img_manifest_parse(text, (size_t)n, &m));
            text[0] = 'f';
            *strstr(text, "abcdef") = 'A';
            assert(!o2n_romfs_img_manifest_parse(text, (size_t)n, &m));
        }
    }
}

static void test_discovery(const char *root)
{
    O2nDump dump;
    char path[1024], err[128];
    assert(o2n_dump_discover(root, &dump, err, sizeof(err)) == 0);
    assert(dump.romfs_version == 9 && strstr(dump.romfs, "/9/romfs"));
    snprintf(path, sizeof(path), "%s/updates/9/" O2N_ROMFS_IMG_DIR "/" O2N_ROMFS_IMG_MANIFEST, root);
    FILE *f = fopen(path, "wb");
    assert(f && fclose(f) == 0);
    assert(o2n_dump_discover(root, &dump, err, sizeof(err)) == 0);
    assert(dump.romfs_version == 9 && strstr(dump.romfs, "/9/" O2N_ROMFS_IMG_DIR));
    assert(dump.exefs_version == 0);
}

int main(int argc, char **argv)
{
    assert(argc == 4);
    test_manifest();
    test_image(argv[1], false);
    test_image(argv[2], true);
    test_discovery(argv[3]);
    puts("RomFS image C checks passed");
    return 0;
}
