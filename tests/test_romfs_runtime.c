/* From the repo root, link with src/common/{romfs,util}.c and -llz4.
   Set O2N_ROMFS_TEST_TMP to a fresh, nonexistent temporary directory.
   The packer creates its fixtures there. Only Horizon IPC is simulated. */
#include <assert.h>
#include <lz4.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "o2n/cardq.h"
#include "o2n/ipc.h"
#include "o2n/log.h"
#include "o2n/romfs_io.h"
#include "o2n/util.h"

#ifdef _WIN32
#define PYTHON "py -3"
#else
#define PYTHON "python3"
#endif

static void fixtures(void)
{
    int rc = system(PYTHON " -I -B -c \""
        "import os,sys,random,pathlib;"
        "sys.path.insert(0,'tools/host');import o2n_romfs_pack as p;"
        "t=pathlib.Path(os.environ['O2N_ROMFS_TEST_TMP']);t.mkdir();"
        "a=t/'src'/'dir';b=t/'changes'/'dir';"
        "a.mkdir(parents=True);b.mkdir(parents=True);"
        "(a/'keep').write_bytes(b'k'*1100000+random.Random(7).randbytes(16384));"
        "(a/'replace').write_bytes(b'old');"
        "(b/'replace').write_bytes(b'x'*13001);"
        "(b/'new').mkdir();(b/'new'/'file').write_bytes(b'added');"
        "opts=['--compress','lz4','--block-size','4096'];"
        "p.main([str(a.parent),str(t/'plain'),'--chunk-size','32768']);"
        "v=t/'romfs.o2n-img';"
        "p.main([str(a.parent),str(v),'--chunk-size','997']+opts);"
        "defargs=['pack-overlay','--override',str(b.parent),'--base-manifest'];"
        "p.main(defargs+[str(v/'manifest.ini'),'--out',str(t),'--chunk-size','137']+opts);"
        "p.main(defargs+[str(v/'manifest.ini'),'--out',str(t/'raw')]);"
        "p.main(defargs+[str(t/'plain'/'manifest.ini'),'--out',str(t/'mixed')]+opts)\"");
    assert(rc == 0);
}

typedef struct {
    O2nRomfsReader reader;
    O2nRomfsHandle handle, parts[O2N_ROMFS_MAX_PARTS];
    FILE *files[O2N_ROMFS_MAX_PARTS];
} Fixture;

static Fixture plain, base, delta, raw, mixed;
static Fixture *images[] = {&plain, &base, &delta, &raw, &mixed};
static uint8_t tls[256];
static uint64_t reply, ticks;
static bool writable = true;
static unsigned sends;
static void *armGetTls(void) { return tls; }
static uint64_t armGetSystemTick(void) { return ++ticks; }

static uint32_t svcSendSyncRequest(uint32_t session)
{
    uint64_t flags = o2n_rd32(tls + 16);
    uint64_t addr = o2n_rd32(tls + 12) | ((flags >> 28) << 32) |
                    (((flags >> 2) & 0x3fffff) << 36);
    uint32_t part = o2n_rd32(tls + 36) - 1;
    assert(session && session <= O2N_ARRAY_SIZE(images) && part < O2N_ROMFS_MAX_PARTS);
    FILE *f = images[session - 1]->files[part];
    assert(f && !fseek(f, (long)o2n_rd64(tls + 72), SEEK_SET));
    reply = fread((void *)(uintptr_t)addr, 1, o2n_rd64(tls + 80), f);
    sends++;
    return 0;
}

int o2n_ipc_parse(const void *msg, size_t cap, int mode, O2nIpcMsg *out)
{
    assert(msg == tls && cap == sizeof(tls) && mode == O2N_IPC_RESPONSE_CMIF);
    *out = (O2nIpcMsg){.cmif = true, .payload = (uint8_t *)&reply, .payload_size = 8};
    return 0;
}

bool o2n_gate_writable(uint64_t addr, uint64_t size) { return addr && size && writable; }
void o2n_log(int level, const char *fmt, ...) { (void)level; (void)fmt; }
void o2n_log_long(int level, const char *fmt, ...) { (void)level; (void)fmt; }

O2nCardQ g_o2n_cardq;
#define O2N_ROMFS_HOST_TEST
#include "../src/runtime/romfs_io.c"

static bool physical(void *ctx, uint64_t off, void *dst, size_t size)
{
    Fixture *f = ctx;
    while (size) {
        uint32_t k;
        uint64_t in, left;
        if (!o2n_romfs_part_at(f->handle.part_sizes, f->handle.nparts, off, &k, &in, &left)) {
            return false;
        }
        size_t n = left < size ? (size_t)left : size;
        if (fseek(f->files[k], (long)in, SEEK_SET) ||
            fread(dst, 1, n, f->files[k]) != n) {
            return false;
        }
        off += n;
        dst = (uint8_t *)dst + n;
        size -= n;
    }
    return true;
}

static size_t read_text(const char *dir, const char *name, char *text)
{
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s/%s", getenv("O2N_ROMFS_TEST_TMP"), dir, name);
    FILE *f = fopen(path, "rb");
    assert(f);
    size_t n = fread(text, 1, O2N_ROMFS_IMG_MANIFEST_MAX, f);
    assert(feof(f) && !fclose(f));
    text[n] = 0;
    return n;
}

static void load(unsigned index, const char *dir)
{
    Fixture *f = images[index];
    char text[O2N_ROMFS_IMG_MANIFEST_MAX + 1], path[1024];
    size_t n = read_text(dir, O2N_ROMFS_IMG_MANIFEST, text);
    O2nRomfsImgManifest *m = &f->reader.manifest;
    assert(o2n_romfs_img_manifest_parse(text, n, m));
    f->handle = (O2nRomfsHandle){.session = index + 1, .object = 1, .nparts = m->chunks,
                                  .parts = f->parts, .part_sizes = m->chunk_sizes};
    for (uint32_t i = 0; i < m->chunks; i++) {
        snprintf(path, sizeof(path), "%s/%s/%s.%03u", getenv("O2N_ROMFS_TEST_TMP"), dir, m->id, i);
        f->files[i] = fopen(path, "rb");
        assert(f->files[i]);
        f->parts[i] = (O2nRomfsHandle){.session = index + 1, .object = i + 1};
    }
    assert(o2n_romfs_reader_open(&f->reader, physical, f, LZ4_decompress_safe));
}

static bool corrupt(void *ctx, uint64_t off, void *dst, size_t size)
{
    if (!physical(ctx, off, dst, size)) {
        return false;
    }
    if (off == base.reader.manifest.table_offset + O2N_ROMFS_TABLE_PAGE) {
        ((uint8_t *)dst)[0] ^= 1;
    }
    return true;
}

static void test_blocks(void)
{
    O2nRomfsImgManifest *m = &base.reader.manifest;
    size_t total = m->total_size;
    assert(!plain.reader.scratch && total == plain.reader.manifest.total_size);
    assert(m->block_size == 4096 && total > 256 * 4096);
    bool raw = false, compressed = false, split = false;
    for (size_t i = 0; i * 4096 < total; ++i) {
        uint8_t rec[16];
        uint64_t off = m->table_offset + i * 16;
        assert(physical(&base, off, rec, sizeof(rec)));
        split |= off % m->chunk_size + 16 > m->chunk_size;
        raw |= o2n_rd32(rec + 8) == 4096;
        compressed |= o2n_rd32(rec + 8) < o2n_rd32(rec + 12);
    }
    assert(raw && compressed && split);
    O2nRomfsReader bad = {.manifest = *m};
    assert(!o2n_romfs_reader_open(&bad, corrupt, &base, LZ4_decompress_safe));
    assert(!bad.scratch);

    uint8_t *ref = malloc(total), *buf = malloc(total);
    assert(ref && buf);
    o2n_romfs_io_init_image(&plain.handle, total);
    assert(!o2n_romfs_io_read(o2n_romfs_io_base(), 0, (uintptr_t)ref, total));
    assert(o2n_romfs_reader_read(&base.reader, 0, buf, total) == total);
    assert(!memcmp(buf, ref, total));
    assert(o2n_romfs_reader_read(&base.reader, total - 17, buf, 64) == 17);
    assert(!memcmp(buf, ref + total - 17, 17));
    assert(!o2n_romfs_reader_read(&base.reader, total, buf, 1));
    O2nRomfsView view = {.base = &base.reader, .size = total};
    uint8_t extra[O2N_ROMFS_SCRATCH(4096)];
    o2n_romfs_io_init_view(&view, &base.handle, NULL, extra, NULL);
    assert(!o2n_romfs_io_read(o2n_romfs_io_base(), 4093, (uintptr_t)buf, 6149));
    assert(!memcmp(buf, ref + 4093, 6149));
    unsigned before = sends;
    assert(!o2n_romfs_io_read(o2n_romfs_io_base(), 9000, (uintptr_t)buf, 80) && sends == before);
    assert(o2n_spin_trylock(&g_slots[0][0].busy));
    assert(!o2n_romfs_io_read(o2n_romfs_io_base(), 0, (uintptr_t)buf, total));
    o2n_spin_unlock(&g_slots[0][0].busy);
    assert(!memcmp(buf, ref, total));
    assert(g_ahead.hits && !g_ahead.lowmem_bypasses);
    writable = false;
    assert(o2n_romfs_io_read(o2n_romfs_io_base(), 0, (uintptr_t)buf, 32));
    writable = true;
    assert(o2n_romfs_io_read(o2n_romfs_io_base(), total - 1, (uintptr_t)buf, 2) == O2N_FS_RC_OUT_OF_RANGE);
    free(ref);
    free(buf);
}

static bool game_read(void *ctx, uint64_t off, void *dst, size_t size)
{
    (void)ctx;
    return !o2n_romfs_io_read(o2n_romfs_io_base(), off, (uintptr_t)dst, size);
}

static void check_file(O2nRomfsImgHeader *h, const char *path, size_t len, const char *prefix)
{
    uint64_t off, size;
    assert(o2n_romfs_img_find(h, game_read, NULL, path, &off, &size) && size == len);
    uint8_t buf[13001];
    size_t n = size > sizeof(buf) ? sizeof(buf) : size;
    assert(game_read(NULL, h->data_off + off, buf, n));
    assert(!memcmp(buf, prefix, strlen(prefix)));
    if (strlen(prefix) == 1) {
        for (size_t i = 0; i < n; ++i) {
            assert(buf[i] == (uint8_t)*prefix);
        }
    }
}

static void test_delta(Fixture *a, Fixture *b, const char *dir_name, bool stale)
{
    char text[O2N_ROMFS_IMG_MANIFEST_MAX + 1];
    size_t n = read_text(dir_name, O2N_ROMFS_DELTA_MANIFEST, text);
    if (stale) {
        char *id = strstr(text, "base_id = ") + strlen("base_id = ");
        *id = *id == 'a' ? 'b' : 'a';
    }
    /* Simulate a fresh boot after game reads have reused the backing. */
    a->reader.page = a->reader.cached = UINT64_MAX;
    b->reader.page = b->reader.cached = UINT64_MAX;
    O2nRomfsView view = {.base = &a->reader, .size = a->reader.manifest.total_size};
    assert(!o2n_romfs_delta_matches(text, n, a->reader.manifest.id, a->reader.manifest.id));
    if (o2n_romfs_delta_matches(text, n, a->reader.manifest.id, b->reader.manifest.id)) {
        assert(o2n_romfs_merge(&view, &a->reader, &b->reader));
    }
    assert((view.delta == NULL) == stale);
    o2n_romfs_io_init_view(&view, &a->handle, &b->handle, NULL, NULL);
    uint8_t header[O2N_ROMFS_HEADER_SIZE];
    O2nRomfsImgHeader h;
    assert(game_read(NULL, 0, header, sizeof(header)));
    assert(o2n_romfs_img_header_parse(header, view.size, &h));
    check_file(&h, "dir/replace", stale ? 3 : 13001, stale ? "old" : "x");
    check_file(&h, "dir/keep", 1100000 + 16384, "k");
    if (stale) {
        uint64_t off, size;
        assert(!o2n_romfs_img_find(&h, game_read, NULL, "dir/new/file", &off, &size));
        return;
    }
    check_file(&h, "dir/new/file", 5, "added");
    /* Walk Horizon child/sibling links independently of the hash lookup. */
    uint8_t dir[32], file[40];
    assert(game_read(NULL, h.dir_meta.offset, dir, 24));
    assert(game_read(NULL, h.dir_meta.offset + o2n_rd32(dir + 8), dir, 28));
    assert(o2n_rd32(dir + 4) == UINT32_MAX && !memcmp(dir + 24, "dir", 3));
    uint32_t entry = o2n_rd32(dir + 12);
    assert(game_read(NULL, h.dir_meta.offset + o2n_rd32(dir + 8), dir, 28));
    assert(o2n_rd32(dir + 4) == UINT32_MAX && !memcmp(dir + 24, "new", 3));
    unsigned keep = 0, replace = 0;
    while (entry != UINT32_MAX) {
        assert(game_read(NULL, h.file_meta.offset + entry, file, 32));
        uint32_t len = o2n_rd32(file + 28);
        assert(len <= 8 && game_read(NULL, h.file_meta.offset + entry + 32, file + 32, len));
        if (len == 4 && !memcmp(file + 32, "keep", 4)) {
            assert(++keep == 1);
        } else {
            assert(len == 7 && !memcmp(file + 32, "replace", 7) && ++replace == 1);
        }
        entry = o2n_rd32(file + 4);
    }
    assert(keep && replace);
    free(view.meta);
}

int main(void)
{
    assert(getenv("O2N_ROMFS_TEST_TMP"));
    fixtures();
    load(0, "plain");
    load(1, O2N_ROMFS_IMG_DIR);
    load(2, O2N_ROMFS_DELTA_DIR);
    load(3, "raw/" O2N_ROMFS_DELTA_DIR);
    load(4, "mixed/" O2N_ROMFS_DELTA_DIR);
    test_blocks();
    test_delta(&base, &delta, ".", true);
    test_delta(&base, &delta, ".", false);
    test_delta(&base, &raw, "raw", false);
    test_delta(&plain, &mixed, "mixed", false);
    for (unsigned i = 0; i < O2N_ARRAY_SIZE(images); i++) {
        Fixture *f = images[i];
        o2n_romfs_reader_close(&f->reader);
        for (uint32_t k = 0; k < f->handle.nparts; ++k) {
            fclose(f->files[k]);
        }
    }
    puts("RomFS runtime checks passed");
    return 0;
}
