/* RomFS set-up on the launcher thread, before game entry. See o2n/romfs_io.h. */

#include <switch.h>

#include <dirent.h>
#include <lz4.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "o2n/boot.h"
#include "o2n/config.h"
#include "o2n/dlc.h"
#include "o2n/gfx.h"
#include "o2n/ipc.h"
#include "o2n/packed.h"
#include "o2n/log.h"
#include "o2n/reclaim.h"
#include "o2n/romfs_find.h"
#include "o2n/romfs_io.h"
#include "o2n/util.h"

/* Files and folders; files past O2N_ROMFS_OPEN_AT_BOOT are opened when first
   read, so this bounds only the walk's and the image's memory (some MiB). */
#define ROMFS_MAX_ENTRIES 32768
#define CHECK_BYTES 64

/* A packed title's own RomFS (o2n/packed.h) as libnx's romfs device mounts
   it: the game's files are read from there (o2n_boot_set_files). */
#define TITLE_DEV "romfs:"

/* That RomFS's data storage, opened when first needed and kept for the
   game's reads, and the lookup in its tables (o2n/romfs_find.h). */
static FsStorage g_title;
static bool g_title_tried, g_title_open;
static O2nRomfsFind g_title_find;

/* The path in the title's RomFS of p, a path on its device; NULL when p is
   not on it. */
static const char *title_path(const char *p)
{
    size_t n = strlen(TITLE_DEV);
    return strncmp(p, TITLE_DEV, n) == 0 ? p + n : NULL;
}

static int title_read(void *ctx, uint64_t off, void *buf, size_t n)
{
    (void)ctx;
    return R_SUCCEEDED(fsStorageRead(&g_title, (s64)off, buf, n)) ? 0 : -1;
}

/* Opens the title's data storage (fsp-srv 200 on the runtime's own session;
   libnx's romfs device holds another object of the same storage) and reads
   its header. Once; logs why it cannot. */
static bool title_open(void)
{
    if (g_title_tried) {
        return g_title_open;
    }
    g_title_tried = true;
    s64 size = 0;
    Result rc = fsOpenDataStorageByCurrentProcess(&g_title);
    if (R_SUCCEEDED(rc)) {
        rc = fsStorageGetSize(&g_title, &size);
        if (R_FAILED(rc)) {
            fsStorageClose(&g_title);
        }
    }
    if (R_FAILED(rc)) {
        O2N_ERR("romfs: the title's own RomFS cannot be opened as a storage: 0x%x", rc);
        return false;
    }
    char err[200] = "";
    if (o2n_romfs_find_open(&g_title_find, title_read, NULL, (uint64_t)size, err, sizeof(err)) !=
        0) {
        O2N_ERR("romfs: the title's own RomFS: %s", err);
        fsStorageClose(&g_title);
        return false;
    }
    g_title_open = true;
    O2N_INFO("romfs: the title's own RomFS: 0x%lx bytes, file data at 0x%lx; storage object %u on "
             "session 0x%x",
             (unsigned long)size, (unsigned long)g_title_find.data, g_title.s.object_id,
             g_title.s.session);
    return true;
}

/* Closes the title's data storage after a failed start; nothing opens it
   again. */
static void title_close(void)
{
    if (g_title_open) {
        fsStorageClose(&g_title);
        g_title_open = false;
    }
    g_title_tried = true;
}

/* File p ("romfs:/...") of the title's RomFS: an IStorage handle that reads
   its data, and its size. Logs why not. */
static bool title_file(const char *p, O2nRomfsHandle *h, uint64_t *size)
{
    const char *rel = title_path(p);
    if (!rel || !title_open()) {
        return false;
    }
    uint64_t off = 0;
    char err[200] = "";
    int r = o2n_romfs_find(&g_title_find, rel, &off, size, err, sizeof(err));
    if (r != 1) {
        O2N_ERR("romfs: %s: %s", p, r == 0 ? "not in the title's RomFS tables" : err);
        return false;
    }
    *h = (O2nRomfsHandle){.session = g_title.s.session,
                          .object = g_title.s.object_id,
                          .storage = 1,
                          .base = off};
    return true;
}

/* Every data part of a packed RomFS in the title (folder pack,
   "romfs:/...") through its IStorage handle against stdio on the title's
   device, which finds the file with libnx's own lookup: its first and its
   last bytes. A part placed at a wrong offset reads another file's bytes. */
static bool title_parts_check(const char *pack, const O2nRomfsHandle *parts,
                              const uint64_t *sizes, uint32_t n)
{
    uint8_t *raw = (uint8_t *)malloc(CHECK_BYTES), want[CHECK_BYTES];
    bool same = raw != NULL;
    if (!raw) {
        O2N_ERR("romfs: out of memory for the read check of %s", pack);
    }
    for (uint32_t k = 0; same && k < n; k++) {
        uint64_t len = sizes[k] < CHECK_BYTES ? sizes[k] : CHECK_BYTES;
        char full[O2N_PATH_MAX + 16];
        snprintf(full, sizeof(full), "%s/%u", pack, k);
        for (int end = 0; same && len && end < 2; end++) {
            uint64_t at = end ? sizes[k] - len : 0, got = 0;
            FILE *f = fopen(full, "rb");
            bool have = f && fseek(f, (long)at, SEEK_SET) == 0 && fread(want, 1, len, f) == len;
            if (f) {
                fclose(f);
            }
            uint32_t rc = o2n_romfs_file_read(&parts[k], at, (uint64_t)(uintptr_t)raw, len, &got);
            same = have && rc == 0 && got == len && memcmp(raw, want, len) == 0;
            if (!same) {
                O2N_ERR("romfs: data part %s at 0x%lx of the title's RomFS: 0x%lx bytes at +0x%lx "
                        "read 0x%x through its storage, %s",
                        full, (unsigned long)parts[k].base, (unsigned long)len,
                        (unsigned long)at, rc,
                        have ? "DIFFERENT from stdio" : "and stdio cannot read them");
            }
        }
    }
    free(raw);
    if (same) {
        O2N_INFO("romfs: %u data part(s) of %s read through the title's storage: first and last "
                 "bytes the same as stdio",
                 n, pack);
    }
    return same;
}

static O2nRomfsImage g_img;
static O2nRomfsHandle *g_handles;
static FsFile *g_files;
static O2nIpcRomStorage g_storage;
static const char **g_names;
static O2nRomfsFileStat *g_fstat;
/* The overlay pack (o2n/romfs.h): its file object and the ranges served. */
static FsFile g_ovl_file;
static O2nRovl *g_ovl;
/* Files in parts (o2n/romfs.h): their file objects, handles and sizes. */
static FsFile *g_part_files;
static O2nRomfsHandle *g_part_handles;
static uint64_t *g_part_sizes;
typedef struct {
    O2nRomfsReader reader;
    O2nRomfsHandle handle, handles[O2N_ROMFS_MAX_PARTS];
    FsFile chunks[O2N_ROMFS_MAX_PARTS];
} PackedImage;

static PackedImage g_base, g_delta;
static O2nRomfsView g_view;
static O2nRomfsImgHeader g_img_header;
/* Files opened when first read (o2n/romfs_io.h): their state, and the card
   path of the romfs folder. */
static O2nRomfsLazy *g_lazy;
static char *g_root;

typedef struct {
    O2nRomfsEntry *e;
    uint8_t *nparts; /* per entry: its parts, 0 for one file */
    uint32_t parts;  /* all entries' parts */
    uint32_t n;
    bool full;
    const char *const *hide; /* paths left out (game.ini romfs_hide) */
    uint32_t nhide;
    bool hit[O2N_ROMFS_HIDE_MAX];
    O2nRomfsHole *holes; /* a packed RomFS's (o2n/romfs.h) */
    uint32_t nholes;
} Walk;

/* The sizes of n parts, all 0, and in the same block w's holes (*holes). */
static uint64_t *part_sizes_new(uint32_t n, const Walk *w, O2nRomfsHole **holes)
{
    uint64_t *sizes = (uint64_t *)calloc(1, n * sizeof(uint64_t) + w->nholes * sizeof(O2nRomfsHole));
    *holes = sizes ? (O2nRomfsHole *)(sizes + n) : NULL;
    if (sizes && w->nholes) {
        memcpy(*holes, w->holes, w->nholes * sizeof(O2nRomfsHole));
    }
    return sizes;
}

/* Where the first CHECK_BYTES of data offset off are in a packed RomFS: the
   part, and the offset in it. False when they are not one stored piece. */
static bool stored_at(const Walk *w, const O2nRomfsPackIndex *ix, uint64_t off, uint32_t *part,
                      uint64_t *in)
{
    uint64_t stored, room, left;
    return !o2n_romfs_hole_at(w->holes, w->nholes, off, &stored, &room) && room >= CHECK_BYTES &&
           o2n_romfs_part_at(ix->sizes, ix->parts, stored, part, in, &left) && left >= CHECK_BYTES;
}

/* Index of the romfs_hide path equal to rel, or -1. Called for every file and
   directory, so a directory path leaves out its whole subtree. */
static int hide_index(const Walk *w, const char *rel)
{
    for (uint32_t i = 0; i < w->nhide; i++) {
        if (strcmp(w->hide[i], rel) == 0) {
            return (int)i;
        }
    }
    return -1;
}

/* A folder of parts (o2n/romfs.h): their count and summed size. Every name
   in it must be a part, from 0 without a gap, none empty. */
static bool parts_scan(const char *path, uint32_t *count, uint64_t *total)
{
    DIR *d = opendir(path);
    if (!d) {
        O2N_ERR("romfs: cannot list %s", path);
        return false;
    }
    uint64_t seen = 0;
    int top = -1;
    bool ok = true;
    *total = 0;
    struct dirent *de;
    while (ok && (de = readdir(d)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) {
            continue;
        }
        char full[O2N_PATH_MAX + O2N_ROMFS_PATH_MAX + 8];
        struct stat st;
        int k = o2n_romfs_part_index(de->d_name);
        int fl = snprintf(full, sizeof(full), "%s/%s", path, de->d_name);
        if (k < 0 || fl < 0 || (size_t)fl >= sizeof(full) || stat(full, &st) != 0 ||
            !S_ISREG(st.st_mode) || st.st_size <= 0) {
            O2N_ERR("romfs: %s does not belong in a folder of parts (only the files 0 to %u, "
                    "none empty)",
                    full, O2N_ROMFS_PART_MAX - 1);
            ok = false;
            break;
        }
        seen |= 1ull << k;
        top = k > top ? k : top;
        *total += (uint64_t)st.st_size;
    }
    closedir(d);
    if (ok && (top < 0 || seen != (top == 63 ? ~0ull : (1ull << (top + 1)) - 1))) {
        O2N_ERR("romfs: %s: the parts must be 0 to n without a gap", path);
        ok = false;
    }
    *count = ok ? (uint32_t)(top + 1) : 0;
    return ok;
}

/* Adds everything under root/rel (rel "" for the root itself).
   A folder is read with fsDirRead: its entries carry their type and size, so
   no file is looked up again by its path, which takes the SD card's file
   system longer the more files the folder has. */
#define ROMFS_DIR_BATCH 32

static bool walk(Walk *w, const char *root, const char *rel)
{
    FsFileSystem *sd = fsdevGetDeviceFileSystem("sdmc");
    if (!sd) {
        O2N_ERR("romfs: no sdmc filesystem");
        return false;
    }
    const char *sd_root = strncmp(root, "sdmc:", 5) == 0 ? root + 5 : root;
    char sd_path[FS_MAX_PATH];
    int pn = snprintf(sd_path, sizeof(sd_path), "%s%s%s", sd_root, rel[0] ? "/" : "", rel);
    if (pn < 0 || (size_t)pn >= sizeof(sd_path)) {
        O2N_ERR("romfs: path too long %s/%s", root, rel);
        return false;
    }
    FsDir d;
    Result rc = fsFsOpenDirectory(sd, sd_path, FsDirOpenMode_ReadDirs | FsDirOpenMode_ReadFiles,
                                  &d);
    if (R_FAILED(rc)) {
        O2N_ERR("romfs: cannot list %s (0x%x)", sd_path, rc);
        return false;
    }
    FsDirectoryEntry *ents = (FsDirectoryEntry *)malloc(ROMFS_DIR_BATCH * sizeof(FsDirectoryEntry));
    if (!ents) {
        fsDirClose(&d);
        O2N_ERR("romfs: out of memory listing %s", sd_path);
        return false;
    }
    bool ok = true, empty = true;
    while (ok) {
        s64 cnt = 0;
        rc = fsDirRead(&d, &cnt, ROMFS_DIR_BATCH, ents);
        if (R_FAILED(rc)) {
            O2N_ERR("romfs: cannot read directory %s (0x%x)", sd_path, rc);
            ok = false;
            break;
        }
        if (cnt <= 0) {
            break;
        }
        for (s64 i = 0; ok && i < cnt; i++) {
            const char *name = ents[i].name;
            if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) {
                continue;
            }
            empty = false;
            bool is_dir = (ents[i].type == FsDirEntryType_Dir);
            uint64_t fsize = (uint64_t)ents[i].file_size;
            char child[O2N_ROMFS_PATH_MAX + 1], full[O2N_PATH_MAX + O2N_ROMFS_PATH_MAX + 2];
            int n = snprintf(child, sizeof(child), "%s%s%s", rel, rel[0] ? "/" : "", name);
            int fn = snprintf(full, sizeof(full), "%s/%s", root, child);
            if (n < 0 || (size_t)n >= sizeof(child) || fn < 0 || (size_t)fn >= sizeof(full)) {
                O2N_ERR("romfs: path too long %s/%s", root, name);
                ok = false;
                break;
            }
            /* A folder of parts is the file it stands for. */
            size_t base = is_dir ? o2n_romfs_parts_base(name) : 0;
            if (base) {
                child[n - (strlen(name) - base)] = 0;
            }
            int hi = hide_index(w, child);
            if (hi >= 0) {
                w->hit[hi] = true;
                O2N_INFO("romfs: left out %s%s (game.ini romfs_hide); the game finds it missing",
                         child, is_dir && !base ? "/ and everything under it" : "");
                continue;
            }
            if (base) {
                uint32_t np;
                uint64_t total;
                if (w->n >= ROMFS_MAX_ENTRIES) {
                    w->full = true;
                    ok = false;
                } else if ((ok = parts_scan(full, &np, &total))) {
                    w->e[w->n].path = strdup(child);
                    w->e[w->n].size = total;
                    w->e[w->n].dir = false;
                    w->nparts[w->n] = (uint8_t)np;
                    w->parts += np;
                    ok = w->e[w->n++].path != NULL;
                    O2N_INFO("romfs: %s is stored in %u parts, 0x%lx bytes in all", child, np,
                             (unsigned long)total);
                }
            } else if (is_dir) {
                ok = walk(w, root, child);
            } else if (w->n >= ROMFS_MAX_ENTRIES) {
                w->full = true;
                ok = false;
            } else {
                w->e[w->n].path = strdup(child);
                w->e[w->n].size = fsize;
                w->e[w->n].dir = false;
                ok = w->e[w->n++].path != NULL;
                if (ok && (w->n & 2047u) == 0) {
                    O2N_INFO("romfs: scanned %u entries...", w->n);
                    o2n_logfile_pump();
                }
            }
        }
    }
    free(ents);
    fsDirClose(&d);
    if (ok && empty && rel[0]) {
        if (w->n >= ROMFS_MAX_ENTRIES) {
            w->full = true;
            return false;
        }
        w->e[w->n].path = strdup(rel);
        w->e[w->n].size = 0;
        w->e[w->n].dir = true;
        ok = w->e[w->n++].path != NULL;
    }
    return ok;
}

/* The raw read path against stdio, on the first file with enough bytes. */
static bool self_check(const char *root, const Walk *w)
{
    for (uint32_t i = 0; i < w->n; i++) {
        if (w->e[i].dir || w->nparts[i] || w->e[i].size < CHECK_BYTES ||
            (g_lazy && g_lazy[i].lazy)) {
            continue;
        }
        uint8_t *raw = (uint8_t *)malloc(CHECK_BYTES), want[CHECK_BYTES];
        char full[O2N_PATH_MAX];
        snprintf(full, sizeof(full), "%s/%s", root, w->e[i].path);
        FILE *f = fopen(full, "rb");
        bool have = f && fread(want, 1, CHECK_BYTES, f) == CHECK_BYTES;
        if (f) {
            fclose(f);
        }
        uint64_t got = 0;
        uint32_t rc = raw ? o2n_romfs_file_read(&g_handles[i], 0, (uint64_t)(uintptr_t)raw,
                                                CHECK_BYTES, &got)
                          : 1;
        bool same = have && rc == 0 && got == CHECK_BYTES && memcmp(raw, want, CHECK_BYTES) == 0;
        O2N_INFO("romfs: raw read check on %s: result 0x%x, %lu bytes, %s", w->e[i].path, rc,
                 (unsigned long)got, same ? "same as stdio" : "DIFFERENT from stdio");
        free(raw);
        return same;
    }
    O2N_INFO("romfs: no file of %u bytes to check the raw read path with", CHECK_BYTES);
    return true;
}

/* Closing for others: reads O2N_ROMFS_LAZY_OPEN + 2 files opened at their
   first read, entry first first, so the last ones close the least recently
   read; then entry first again, against stdio's bytes (want). All of them
   are closed after. */
static bool sweep_check(const Walk *w, uint32_t first, uint8_t *raw, const uint8_t *want)
{
    uint32_t opens0, closes0, opens1, closes1, n = 0, failed = 0;
    o2n_romfs_io_lazy_counts(&opens0, &closes0);
    for (uint32_t i = first; i < w->n && n < O2N_ROMFS_LAZY_OPEN + 2; i++) {
        if (!g_lazy[i].lazy || w->e[i].size == 0) {
            continue;
        }
        uint64_t len = w->e[i].size < CHECK_BYTES ? w->e[i].size : CHECK_BYTES;
        failed += o2n_romfs_io_read_file(i, 0, (uint64_t)(uintptr_t)raw, len) != 0;
        n++;
    }
    uint32_t rc = o2n_romfs_io_read_file(first, 0, (uint64_t)(uintptr_t)raw, CHECK_BYTES);
    o2n_romfs_io_lazy_counts(&opens1, &closes1);
    bool same = rc == 0 && memcmp(raw, want, CHECK_BYTES) == 0;
    for (uint32_t i = 0; i < w->n; i++) {
        if (g_lazy[i].lazy) {
            o2n_romfs_io_lazy_close(i);
        }
    }
    /* With more files than slots, at least the first one went. */
    bool full = n == O2N_ROMFS_LAZY_OPEN + 2;
    O2N_INFO("romfs: closing for others, checked: %u files read (%u failed), %u opened, %u closed "
             "for others; the first read again: 0x%x, %s",
             n, failed, opens1 - opens0, closes1 - closes0, rc,
             same ? "same as stdio" : "DIFFERENT from stdio");
    return failed == 0 && same && (!full || closes1 - closes0 >= 2);
}

/* Opening at the first read against stdio, on the first file opened so with
   enough bytes: read (opens it), closed, read again (opens it again); then
   sweep_check. */
static bool lazy_check(const char *root, const Walk *w)
{
    for (uint32_t i = 0; i < w->n; i++) {
        if (!g_lazy[i].lazy || w->e[i].size < CHECK_BYTES) {
            continue;
        }
        uint8_t *raw = (uint8_t *)malloc(2 * CHECK_BYTES), want[CHECK_BYTES];
        char full[O2N_PATH_MAX];
        snprintf(full, sizeof(full), "%s/%s", root, w->e[i].path);
        FILE *f = fopen(full, "rb");
        bool have = f && fread(want, 1, CHECK_BYTES, f) == CHECK_BYTES;
        if (f) {
            fclose(f);
        }
        uint32_t rc1 = 1, rc2 = 1, obj = 0, left = 1;
        if (raw) {
            rc1 = o2n_romfs_io_read_file(i, 0, (uint64_t)(uintptr_t)raw, CHECK_BYTES);
            obj = g_lazy[i].object;
            o2n_romfs_io_lazy_close(i);
            left = g_lazy[i].object;
            rc2 = o2n_romfs_io_read_file(i, 0, (uint64_t)(uintptr_t)raw + CHECK_BYTES,
                                         CHECK_BYTES);
            o2n_romfs_io_lazy_close(i);
        }
        bool same = have && rc1 == 0 && rc2 == 0 && obj != 0 && left == 0 &&
                    memcmp(raw, want, CHECK_BYTES) == 0 &&
                    memcmp(raw + CHECK_BYTES, want, CHECK_BYTES) == 0;
        O2N_INFO("romfs: opening at the first read, checked on %s: object %u, read 0x%x, closed, "
                 "read again 0x%x; %s",
                 w->e[i].path, obj, rc1, rc2, same ? "same as stdio" : "DIFFERENT from stdio");
        if (same) {
            same = sweep_check(w, i, raw, want);
        }
        free(raw);
        return same;
    }
    O2N_INFO("romfs: no file of %u bytes to check opening at the first read with", CHECK_BYTES);
    return true;
}

static void free_walk(Walk *w)
{
    for (uint32_t i = 0; i < w->n; i++) {
        free((void *)w->e[i].path);
    }
    free(w->e);
    free(w->nparts);
    free(w->holes);
}

/* Opens the parts of entry i (path is the card path of the file they stand
   for) from g_part_*[*next] on, and checks their sizes add up. */
static bool open_parts(FsFileSystem *sd, const char *path, const Walk *w, uint32_t i,
                       uint32_t *next)
{
    uint32_t first = *next;
    uint64_t sum = 0;
    for (uint32_t k = 0; k < w->nparts[i]; k++) {
        char pp[FS_MAX_PATH];
        int pl = snprintf(pp, sizeof(pp), "%s%s/%u", path, O2N_ROMFS_PARTS_SUFFIX, k);
        FsFile *f = &g_part_files[first + k];
        s64 size = 0;
        Result rc = pl > 0 && (size_t)pl < sizeof(pp) ? fsFsOpenFile(sd, pp, FsOpenMode_Read, f)
                                                      : MAKERESULT(Module_Libnx, LibnxError_BadInput);
        if (R_SUCCEEDED(rc)) {
            ++*next;
            rc = fsFileGetSize(f, &size);
        }
        if (R_FAILED(rc)) {
            O2N_ERR("romfs: open %s: 0x%x; not served", pp, rc);
            return false;
        }
        g_part_handles[first + k].session = f->s.session;
        g_part_handles[first + k].object = f->s.object_id;
        g_part_sizes[first + k] = (uint64_t)size;
        sum += (uint64_t)size;
    }
    if (sum != w->e[i].size) {
        O2N_ERR("romfs: the parts of %s add up to 0x%lx bytes now, 0x%lx when listed; not served",
                path, (unsigned long)sum, (unsigned long)w->e[i].size);
        return false;
    }
    g_handles[i].session = g_part_handles[first].session;
    g_handles[i].object = g_part_handles[first].object;
    g_handles[i].nparts = w->nparts[i];
    g_handles[i].parts = &g_part_handles[first];
    g_handles[i].part_sizes = &g_part_sizes[first];
    return true;
}

/* Launcher only. The game reads these same objects through raw IPC. */
/* The SVC trampoline keeps the guest SIMD registers live. liblz4 and its
   copy helpers may use any of them, including the upper halves of v8-v15.
   Keep the entire call inside the wrapper, outside compiler register use. */
#ifdef __aarch64__
extern int o2n_romfs_decode(const char *, char *, int, int);
__asm__(
    ".pushsection .text.o2n_romfs_decode, \"ax\", %progbits\n"
    ".balign 4\n"
    ".type o2n_romfs_decode, %function\n"
    "o2n_romfs_decode:\n"
    "sub sp, sp, #544\n"
    "mrs x9, fpsr\n"
    "mrs x10, fpcr\n"
    "stp x9, x10, [sp, #0]\n"
    "stp x18, x30, [sp, #16]\n"
    ".irp n, 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31\n"
    "str q\\n, [sp, #(32 + 16 * \\n)]\n"
    ".endr\n"
    "bl LZ4_decompress_safe\n"
    ".irp n, 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31\n"
    "ldr q\\n, [sp, #(32 + 16 * \\n)]\n"
    ".endr\n"
    "ldp x18, x30, [sp, #16]\n"
    "ldp x9, x10, [sp, #0]\n"
    "msr fpsr, x9\n"
    "msr fpcr, x10\n"
    "add sp, sp, #544\n"
    "ret\n"
    ".popsection\n");
#else
#define o2n_romfs_decode LZ4_decompress_safe
#endif

static bool chunk_read(void *ctx, uint64_t off, void *dst, size_t size)
{
    PackedImage *img = ctx;
    const O2nRomfsImgManifest *m = &img->reader.manifest;
    uint8_t *buf = (uint8_t *)dst;
    while (size) {
        uint32_t k;
        uint64_t in, left;
        if (!o2n_romfs_part_at(m->chunk_sizes, m->chunks, off,
                               &k, &in, &left)) {
            return false;
        }
        size_t n = left < size ? (size_t)left : size;
        u64 got = 0;
        Result rc = fsFileRead(&img->chunks[k], (s64)in, buf, n, FsReadOption_None, &got);
        if (R_FAILED(rc) || got != n) {
            return false;
        }
        off += n;
        buf += n;
        size -= n;
    }
    return true;
}

static size_t read_manifest(const char *path, char *text, size_t cap)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        return 0;
    }
    size_t n = fread(text, 1, cap, f);
    bool ok = !ferror(f) && feof(f);
    fclose(f);
    return ok ? n : 0;
}

static bool load_manifest(PackedImage *img, const char *dir)
{
    char path[O2N_PATH_MAX], text[O2N_ROMFS_IMG_MANIFEST_MAX + 1];
    if (!o2n_path_join(path, sizeof(path), dir, O2N_ROMFS_IMG_MANIFEST)) {
        return false;
    }
    size_t n = read_manifest(path, text, sizeof(text));
    return n && o2n_romfs_img_manifest_parse(text, n, &img->reader.manifest);
}

static void close_chunks(PackedImage *img, uint32_t opened)
{
    while (opened) {
        fsFileClose(&img->chunks[--opened]);
    }
    o2n_romfs_reader_close(&img->reader);
}

static bool open_image(PackedImage *img, const char *card_dir)
{
    O2nRomfsImgManifest *m = &img->reader.manifest;
    FsFileSystem *sd = fsdevGetDeviceFileSystem("sdmc");
    if (!sd) {
        O2N_ERR("romfs: no SD card file system; packed image not served");
        return false;
    }
    uint32_t opened = 0, k;
    for (k = 0; k < m->chunks; k++) {
        char name[32], chunk[FS_MAX_PATH];
        snprintf(name, sizeof(name), "%s.%03u", m->id, k);
        if (!o2n_path_join(chunk, sizeof(chunk), card_dir, name)) {
            O2N_ERR("romfs: packed image path too long for chunk %s", name);
            break;
        }
        FsFile *file = &img->chunks[k];
        Result rc = fsFsOpenFile(sd, chunk, FsOpenMode_Read, file);
        if (R_FAILED(rc)) {
            O2N_ERR("romfs: open packed image chunk %s: 0x%x", chunk, rc);
            break;
        }
        opened++;
        s64 size = 0;
        rc = fsFileGetSize(file, &size);
        if (R_FAILED(rc) || size < 0 || (uint64_t)size != m->chunk_sizes[k]) {
            O2N_ERR("romfs: packed image chunk %s: expected %lu bytes, got %ld (result 0x%x)",
                    chunk, (unsigned long)m->chunk_sizes[k], (long)size, rc);
            break;
        }
        img->handles[k].session = file->s.session;
        img->handles[k].object = file->s.object_id;
    }
    if (k == m->chunks &&
        o2n_romfs_reader_open(&img->reader, chunk_read, img, o2n_romfs_decode)) {
        img->handle = (O2nRomfsHandle){
            .session = img->handles[0].session, .object = img->handles[0].object,
            .nparts = m->chunks, .parts = img->handles, .part_sizes = m->chunk_sizes,
        };
        return true;
    }
    O2N_ERR("romfs: cannot load chunks, block table or header for %s", m->id);
    close_chunks(img, opened);
    return false;
}

static void try_delta(const char *dir)
{
    char path[O2N_PATH_MAX], descriptor[256];
    size_t parent = strlen(dir) - strlen(O2N_ROMFS_IMG_DIR);
    if (parent + sizeof(O2N_ROMFS_DELTA_MANIFEST) > sizeof(path) ||
        parent + sizeof(O2N_ROMFS_DELTA_DIR) > sizeof(path)) {
        return;
    }
    memcpy(path, dir, parent);
    memcpy(path + parent, O2N_ROMFS_DELTA_MANIFEST, sizeof(O2N_ROMFS_DELTA_MANIFEST));
    size_t n = read_manifest(path, descriptor, sizeof(descriptor));
    if (!n) {
        return;
    }
    memcpy(path + parent, O2N_ROMFS_DELTA_DIR, sizeof(O2N_ROMFS_DELTA_DIR));
    const char *base = g_base.reader.manifest.id;
    const O2nRomfsImgManifest *m = &g_delta.reader.manifest;
    if (!load_manifest(&g_delta, path) || !o2n_romfs_delta_matches(descriptor, n, base, m->id)) {
        O2N_ERR("romfs: warning: invalid overlay or base_id/id mismatch (active base %s), "
                "ignoring overlay", base);
        return;
    }
    if (!open_image(&g_delta, path + strlen("sdmc:"))) {
        return;
    }
    O2nRomfsView merged;
    if (!o2n_romfs_merge(&merged, &g_base.reader, &g_delta.reader)) {
        O2N_ERR("romfs: cannot merge overlay %s, ignoring it", m->id);
        close_chunks(&g_delta, m->chunks);
        return;
    }
    if (!o2n_romfs_img_header_parse(merged.header, merged.size, &g_img_header)) {
        O2N_ERR("romfs: invalid merged header, ignoring overlay %s", m->id);
        free(merged.meta);
        close_chunks(&g_delta, m->chunks);
        return;
    }
    g_view = merged;
    O2N_INFO("romfs: mounted overlay %s over %s", m->id, base);
}

static uint8_t *extra_scratch(const O2nRomfsReader *reader)
{
    uint32_t block = reader ? reader->manifest.block_size : 0;
    return block && block <= (256u << 10) ? malloc(O2N_ROMFS_SCRATCH(block)) : NULL;
}

static bool start_image(const char *dir, const char *card_dir)
{
    if (!load_manifest(&g_base, dir)) {
        O2N_ERR("romfs: %s/%s missing or invalid", dir, O2N_ROMFS_IMG_MANIFEST);
        return false;
    }
    if (!open_image(&g_base, card_dir)) {
        return false;
    }
    const O2nRomfsImgManifest *m = &g_base.reader.manifest;
    g_img_header = g_base.reader.header;
    g_view = (O2nRomfsView){.base = &g_base.reader, .size = m->total_size};
    try_delta(dir);
    if (m->block_size || g_view.delta) {
        o2n_romfs_io_init_view(&g_view, &g_base.handle, &g_delta.handle,
                               extra_scratch(g_view.base), extra_scratch(g_view.delta));
    } else {
        o2n_romfs_io_init_image(&g_base.handle, m->total_size);
    }
    g_storage.size = g_view.size;
    g_storage.read = o2n_romfs_io_read;
    g_storage.ctx = o2n_romfs_io_base();
    o2n_ipc_set_rom_storage(&g_storage);
    O2N_INFO("romfs: packed image %s, %u chunks, %lu logical bytes", m->id,
             m->chunks, (unsigned long)g_view.size);
    return true;
}

/* Whether rel, or a folder above it, is left out by romfs_hide (a packed
   RomFS's index lists only files and empty folders); logs a hide path the
   first time it matches. */
static bool pack_hidden(Walk *w, const char *rel)
{
    for (uint32_t i = 0; i < w->nhide; i++) {
        size_t n = strlen(w->hide[i]);
        if (strncmp(rel, w->hide[i], n) == 0 && (rel[n] == 0 || rel[n] == '/')) {
            if (!w->hit[i]) {
                w->hit[i] = true;
                O2N_INFO("romfs: left out %s%s (game.ini romfs_hide); the game finds it missing",
                         w->hide[i], rel[n] ? "/ and everything under it" : "");
            }
            return true;
        }
    }
    return false;
}

/* A packed RomFS's index (o2n/romfs.h) into w: its files and empty folders,
   each file's offset in the data into *bases, the data parts into ix. */
static bool pack_read(const char *index, Walk *w, uint64_t **bases, O2nRomfsPackIndex *ix)
{
    FILE *f = fopen(index, "rb");
    if (f) {
        setvbuf(f, NULL, _IONBF, 0); /* one read, not one per KiB (newlib's 1 KiB buffer) */
    }
    struct stat st;
    size_t len = f && fstat(fileno(f), &st) == 0 && st.st_size > 0 ? (size_t)st.st_size : 0;
    uint8_t *d = len ? (uint8_t *)malloc(len) : NULL;
    bool ok = d && fread(d, 1, len, f) == len;
    if (f) {
        fclose(f);
    }
    char err[160] = "";
    if (!ok) {
        O2N_ERR("romfs: cannot read %s; not served", index);
        free(d);
        return false;
    }
    if (o2n_romfs_pack_open(d, len, ix, err, sizeof(err)) != 0) {
        O2N_ERR("romfs: %s: %s; not served", index, err);
        free(d);
        return false;
    }
    uint32_t cap = ix->count ? ix->count : 1;
    w->e = (O2nRomfsEntry *)calloc(cap, sizeof(O2nRomfsEntry));
    w->nparts = (uint8_t *)calloc(cap, 1);
    *bases = (uint64_t *)calloc(cap, sizeof(uint64_t));
    w->holes = ix->holes ? (O2nRomfsHole *)calloc(ix->holes, sizeof(O2nRomfsHole)) : NULL;
    if (!w->e || !w->nparts || !*bases || (ix->holes && !w->holes)) {
        O2N_ERR("romfs: out of memory for %u entries; not served", ix->count);
        free(d);
        return false;
    }
    w->nholes = ix->holes;
    o2n_romfs_pack_holes(d, ix, w->holes);
    O2nRomfsPackItem it;
    int r;
    while ((r = o2n_romfs_pack_next(d, len, ix, &it, err, sizeof(err))) == 1) {
        char *path = (char *)malloc(it.path_len + 1);
        if (!path) {
            snprintf(err, sizeof(err), "out of memory");
            r = -1;
            break;
        }
        memcpy(path, it.path, it.path_len);
        path[it.path_len] = 0;
        if (pack_hidden(w, path)) {
            free(path);
            continue;
        }
        w->e[w->n].path = path;
        w->e[w->n].size = it.size;
        w->e[w->n].dir = it.dir;
        (*bases)[w->n++] = it.offset;
    }
    free(d);
    if (r != 0) {
        O2N_ERR("romfs: %s: %s; not served", index, err);
        return false;
    }
    return true;
}

/* Opens the data parts of the packed RomFS in folder pack (card path) and
   points every file's handle at them, at its offset in the data. */
static bool pack_open(FsFileSystem *sd, const char *pack, const O2nRomfsPackIndex *ix,
                      const Walk *w, const uint64_t *bases, uint32_t *opened)
{
    for (uint32_t k = 0; k < ix->parts; k++) {
        char pp[FS_MAX_PATH];
        int pl = snprintf(pp, sizeof(pp), "%s/%u", pack, k);
        FsFile *f = &g_part_files[k];
        s64 size = 0;
        Result rc = pl > 0 && (size_t)pl < sizeof(pp) ? fsFsOpenFile(sd, pp, FsOpenMode_Read, f)
                                                      : MAKERESULT(Module_Libnx, LibnxError_BadInput);
        if (R_SUCCEEDED(rc)) {
            ++*opened;
            rc = fsFileGetSize(f, &size);
        }
        if (R_FAILED(rc) || (uint64_t)size != ix->sizes[k]) {
            O2N_ERR("romfs: data part %s: 0x%x, 0x%lx bytes, the index says 0x%lx; not served", pp,
                    rc, (unsigned long)size, (unsigned long)ix->sizes[k]);
            return false;
        }
        g_part_handles[k].session = f->s.session;
        g_part_handles[k].object = f->s.object_id;
        g_part_sizes[k] = ix->sizes[k];
    }
    for (uint32_t i = 0; i < w->n; i++) {
        if (w->e[i].dir) {
            continue;
        }
        g_handles[i].session = g_part_handles[0].session;
        g_handles[i].object = g_part_handles[0].object;
        g_handles[i].nparts = ix->parts;
        g_handles[i].parts = g_part_handles;
        g_handles[i].part_sizes = g_part_sizes;
        g_handles[i].base = bases[i];
    }
    return true;
}

/* pack_open for a packed RomFS in the title's own RomFS (folder pack,
   "romfs:/..."): each data part is an IStorage handle at the part's offset
   there, whose size must be the index's; every one is checked against
   stdio. */
static bool pack_open_title(const char *pack, const O2nRomfsPackIndex *ix, const Walk *w,
                            const uint64_t *bases)
{
    for (uint32_t k = 0; k < ix->parts; k++) {
        char pp[O2N_PATH_MAX + 16];
        uint64_t size = 0;
        snprintf(pp, sizeof(pp), "%s/%u", pack, k);
        if (!title_file(pp, &g_part_handles[k], &size) || size != ix->sizes[k]) {
            O2N_ERR("romfs: data part %s: 0x%lx bytes in the title, the index says 0x%lx; not "
                    "served",
                    pp, (unsigned long)size, (unsigned long)ix->sizes[k]);
            return false;
        }
        g_part_sizes[k] = size;
    }
    for (uint32_t i = 0; i < w->n; i++) {
        if (w->e[i].dir) {
            continue;
        }
        g_handles[i].session = g_part_handles[0].session;
        g_handles[i].object = g_part_handles[0].object;
        g_handles[i].nparts = ix->parts;
        g_handles[i].parts = g_part_handles;
        g_handles[i].part_sizes = g_part_sizes;
        g_handles[i].base = bases[i];
    }
    return title_parts_check(pack, g_part_handles, g_part_sizes, ix->parts);
}

/* The packed read path against stdio, on the first file whose first
   CHECK_BYTES lie in one data part (pack: the folder, "sdmc:/..." or a
   packed title's "romfs:/..."). */
static bool pack_check(const char *pack, const Walk *w, const uint64_t *bases,
                       const O2nRomfsPackIndex *ix)
{
    for (uint32_t i = 0; i < w->n; i++) {
        uint32_t k;
        uint64_t in;
        if (w->e[i].dir || w->e[i].size < CHECK_BYTES || !stored_at(w, ix, bases[i], &k, &in)) {
            continue;
        }
        uint8_t *raw = (uint8_t *)malloc(CHECK_BYTES), want[CHECK_BYTES];
        char full[O2N_PATH_MAX + 16];
        snprintf(full, sizeof(full), "%s/%u", pack, k);
        FILE *f = fopen(full, "rb");
        bool have = f && fseek(f, (long)in, SEEK_SET) == 0 && fread(want, 1, CHECK_BYTES, f) == CHECK_BYTES;
        if (f) {
            fclose(f);
        }
        o2n_romfs_io_set(&g_img, g_handles, g_names, NULL);
        uint32_t rc = raw ? o2n_romfs_io_read_file(i, 0, (uint64_t)(uintptr_t)raw, CHECK_BYTES) : 1;
        bool same = have && rc == 0 && memcmp(raw, want, CHECK_BYTES) == 0;
        O2N_INFO("romfs: packed read check on %s (part %u at 0x%lx): result 0x%x, %s",
                 w->e[i].path, k, (unsigned long)in, rc,
                 same ? "same as stdio" : "DIFFERENT from stdio");
        free(raw);
        return same;
    }
    O2N_INFO("romfs: no file of %u bytes to check the packed read path with", CHECK_BYTES);
    return true;
}

/* Whole files from a pack (o2n/romfs.h, O2N_RFIL_NAME). */
typedef struct {
    O2nRfilEntry *e;
    uint32_t *at; /* per entry: its O2nRomfsEntry */
    uint32_t n;
    O2nRomfsHandle title; /* a packed title's: the pack in its storage */
} Swap;

/* The pack's file on the card, as the one part of its files' handles. */
static FsFile g_swap_file;
static O2nRomfsHandle g_swap_part;
static uint64_t g_swap_size;

static void swap_close(Swap *s)
{
    free(s->e);
    free(s->at);
    if (serviceIsActive(&g_swap_file.s)) {
        fsFileClose(&g_swap_file);
        memset(&g_swap_file, 0, sizeof(g_swap_file));
    }
    memset(s, 0, sizeof(*s));
}

/* The pack at path: its table into s, checked. Called before the file list
   is read: what the list's memory leaves free is where the graphics start's
   largest block goes, and a block that stays in the middle of it, even for a
   moment, moves that to the end of the runtime heap. */
static bool swap_open(const char *path, Swap *s)
{
    const char *dev = "sdmc:";
    const bool title = title_path(path) != NULL;
    FsFileSystem *sd = fsdevGetDeviceFileSystem("sdmc");
    struct stat st;
    if (stat(path, &st) != 0 || (!title && (!sd || strncmp(path, dev, strlen(dev)) != 0))) {
        O2N_INFO("romfs: no %s; the game's own files are served", path);
        return false;
    }
    s64 size = 0;
    bool ok;
    if (title) {
        uint64_t n = 0;
        ok = title_file(path, &s->title, &n);
        size = (s64)n;
    } else {
        ok = R_SUCCEEDED(fsFsOpenFile(sd, path + strlen(dev), FsOpenMode_Read, &g_swap_file)) &&
             R_SUCCEEDED(fsFileGetSize(&g_swap_file, &size));
        g_swap_part = (O2nRomfsHandle){.session = g_swap_file.s.session,
                                       .object = g_swap_file.s.object_id};
    }
    g_swap_size = (uint64_t)size;
    const O2nRomfsHandle *h = title ? &s->title : &g_swap_part;
    char err[128] = "cannot read its file table";
    int n = -1;
    uint64_t got = 0;
    size_t tab = O2N_RFIL_HEADER;
    uint8_t *buf = ok && (uint64_t)size >= tab ? (uint8_t *)malloc(tab) : NULL;
    if (buf && o2n_romfs_file_read(h, 0, (uint64_t)(uintptr_t)buf, tab, &got) == 0 && got == tab) {
        uint32_t count = o2n_rd32(buf + 8);
        count = count < O2N_RFIL_MAX ? count : O2N_RFIL_MAX;
        tab += (size_t)count * O2N_RFIL_ENTRY;
        tab = (uint64_t)size < tab ? (size_t)size : tab;
        free(buf);
        buf = (uint8_t *)malloc(tab);
        s->e = (O2nRfilEntry *)calloc(count ? count : 1, sizeof(O2nRfilEntry));
        s->at = (uint32_t *)calloc(count ? count : 1, sizeof(uint32_t));
        if (buf && s->e && s->at &&
            o2n_romfs_file_read(h, 0, (uint64_t)(uintptr_t)buf, tab, &got) == 0 && got == tab) {
            n = o2n_rfil_parse(buf, tab, (uint64_t)size, s->e, count, err, sizeof(err));
        }
    }
    free(buf);
    if (n <= 0) {
        O2N_ERR("romfs: %s: %s; the game's own files are served", path, n ? err : "it is empty");
        swap_close(s);
        return false;
    }
    s->n = (uint32_t)n;
    return true;
}

/* The sizes of the pack's files into w: all of them, or none if one is not
   there with the size the pack was made for. */
static void swap_sizes(Swap *s, Walk *w)
{
    uint32_t found = 0;
    for (uint32_t i = 0; i < w->n; i++) {
        int k = w->e[i].dir ? -1 : o2n_rfil_find(s->e, s->n, w->e[i].path);
        if (k < 0) {
            continue;
        }
        if (w->e[i].size != s->e[k].old_size) {
            O2N_ERR("romfs: %s is 0x%lx bytes, %s was made for 0x%lx; the game's own files are "
                    "served",
                    w->e[i].path, (unsigned long)w->e[i].size, O2N_RFIL_NAME,
                    (unsigned long)s->e[k].old_size);
            swap_close(s);
            return;
        }
        s->at[k] = i;
        found++;
    }
    if (found != s->n) {
        O2N_ERR("romfs: %s has %u files, the RomFS only %u of them; the game's own files are "
                "served",
                O2N_RFIL_NAME, s->n, found);
        swap_close(s);
        return;
    }
    uint64_t was = 0, now = 0;
    for (uint32_t k = 0; k < s->n; k++) {
        was += s->e[k].old_size;
        now += s->e[k].size;
        w->e[s->at[k]].size = s->e[k].size;
    }
    O2N_INFO("romfs: %s: %u files are served from it (%lu KiB in place of %lu)", O2N_RFIL_NAME,
             s->n, (unsigned long)(now >> 10), (unsigned long)(was >> 10));
}

/* The pack's files read from it. */
static void swap_handles(const Swap *s)
{
    for (uint32_t k = 0; k < s->n; k++) {
        O2nRomfsHandle *h = &g_handles[s->at[k]];
        if (s->title.storage) {
            *h = s->title;
            h->base += s->e[k].data;
        } else {
            *h = (O2nRomfsHandle){.session = g_swap_part.session, .object = g_swap_part.object,
                                  .nparts = 1, .parts = &g_swap_part, .part_sizes = &g_swap_size,
                                  .base = s->e[k].data};
        }
    }
}

bool o2n_romfs_start(const char *dir, const char *const *hide, uint32_t nhide, const char *pics)
{
    if (!dir || !dir[0]) {
        O2N_INFO("romfs: the dump has no romfs folder; fsp-srv 200 goes to the service");
        return false;
    }
    const char *dev = "sdmc:";
    /* A packed title's: its data parts are read from the title's own RomFS. */
    const bool title = title_path(dir) != NULL;
    if (!title && strncmp(dir, dev, strlen(dev)) != 0) {
        O2N_ERR("romfs: %s is not on the SD card; not served", dir);
        return false;
    }
    /* Discovery chose this folder because it had a regular manifest. A
       loose game's own manifest.ini is an ordinary file in its RomFS. */
    const char *name = strrchr(dir, '/');
    if (name && strcmp(name + 1, O2N_ROMFS_IMG_DIR) == 0) {
        return start_image(dir, dir + strlen(dev));
    }
    u64 t0 = armGetSystemTick();
    Walk w = {0};
    w.hide = hide;
    w.nhide = nhide < O2N_ROMFS_HIDE_MAX ? nhide : O2N_ROMFS_HIDE_MAX;
    /* A packed RomFS beside the folder's name is served in its place. */
    char pack[O2N_PATH_MAX], index[O2N_PATH_MAX + 16];
    snprintf(pack, sizeof(pack), "%s%s", dir, O2N_ROMFS_PACK_SUFFIX);
    snprintf(index, sizeof(index), "%s/%s", pack, O2N_ROMFS_PACK_INDEX);
    struct stat ist;
    bool packed = stat(index, &ist) == 0;
    uint64_t *bases = NULL;
    O2nRomfsPackIndex ix = {0};
    char err[160] = "";
    if (title && !packed) {
        O2N_ERR("romfs: %s is a plain romfs folder in the title; a packed title carries the "
                "game's RomFS only packed, as romfs%s (pack-game.py packs it so); not served",
                dir, O2N_ROMFS_PACK_SUFFIX);
        return false;
    }
    Swap swap = {0};
    if (pics && pics[0]) {
        swap_open(pics, &swap);
    }
    if (packed) {
        if (!pack_read(index, &w, &bases, &ix)) {
            swap_close(&swap);
            free(bases);
            free_walk(&w);
            return false;
        }
    } else {
        w.e = (O2nRomfsEntry *)calloc(ROMFS_MAX_ENTRIES, sizeof(O2nRomfsEntry));
        w.nparts = (uint8_t *)calloc(ROMFS_MAX_ENTRIES, 1);
        if (!w.e || !w.nparts) {
            O2N_ERR("romfs: out of memory; not served");
            swap_close(&swap);
            free_walk(&w);
            return false;
        }
        if (!walk(&w, dir, "")) {
            if (w.full) {
                O2N_ERR("romfs: more than %u files and folders; not served (a packed RomFS has "
                        "no such limit: scripts/sdftp.py push-romfs --pack)",
                        ROMFS_MAX_ENTRIES);
            }
            swap_close(&swap);
            free_walk(&w);
            return false;
        }
    }
    for (uint32_t i = 0; i < w.nhide; i++) {
        if (!w.hit[i]) {
            O2N_ERR("romfs: romfs_hide %s matches nothing in %s", w.hide[i], packed ? pack : dir);
        }
    }
    if (swap.n) {
        swap_sizes(&swap, &w);
    }
    if (o2n_romfs_build(w.e, w.n, &g_img, err, sizeof(err)) != 0) {
        O2N_ERR("romfs: %s; not served", err);
        swap_close(&swap);
        free(bases);
        free_walk(&w);
        return false;
    }
    FsFileSystem *sd = fsdevGetDeviceFileSystem("sdmc");
    g_handles = (O2nRomfsHandle *)calloc(w.n ? w.n : 1, sizeof(O2nRomfsHandle));
    g_files = (FsFile *)calloc(w.n && !packed ? w.n : 1, sizeof(FsFile));
    uint32_t np = packed ? ix.parts : w.parts ? w.parts : 1, parts_open = 0;
    g_part_files = (FsFile *)calloc(np, sizeof(FsFile));
    g_part_handles = (O2nRomfsHandle *)calloc(np, sizeof(O2nRomfsHandle));
    O2nRomfsHole *holes;
    g_part_sizes = part_sizes_new(np, &w, &holes);
    o2n_romfs_io_set_holes(holes, w.nholes);
    /* More files (and parts) than O2N_ROMFS_OPEN_AT_BOOT: the rest are
       opened when first read, as objects of the SD card's domain session,
       by their path in the folder (the read log's names). */
    uint32_t want = 0;
    for (uint32_t i = 0; !packed && i < w.n; i++) {
        want += w.e[i].dir ? 0 : w.nparts[i] ? w.nparts[i] : 1;
    }
    bool lazy = want > O2N_ROMFS_OPEN_AT_BOOT;
    if (lazy) {
        g_lazy = (O2nRomfsLazy *)calloc(w.n ? w.n : 1, sizeof(O2nRomfsLazy));
        g_root = strdup(dir + strlen(dev));
    }
    /* For the read log and those opens: each file's path, the walk's until
       the romfs is served, and its counters. Without them the reads are
       only counted in total. */
    g_names = (const char **)calloc(w.n ? w.n : 1, sizeof(char *));
    g_fstat = (O2nRomfsFileStat *)calloc(w.n ? w.n : 1, sizeof(O2nRomfsFileStat));
    if (g_names && g_fstat) {
        for (uint32_t i = 0; i < w.n; i++) {
            g_names[i] = w.e[i].path;
        }
    } else {
        if (!lazy) {
            O2N_ERR("romfs: out of memory for the per-file read log; reads are counted in total");
        }
        free(g_names);
        free(g_fstat);
        g_names = NULL;
        g_fstat = NULL;
    }
    bool ok = (sd || title) && g_handles && g_files && g_part_files && g_part_handles &&
              g_part_sizes && (!lazy || (g_lazy && g_root && g_names));
    if (ok && lazy && sd->s.object_id == 0) {
        O2N_ERR("romfs: %u files, and the SD card's session is not a domain to open those past "
                "%u on; not served",
                want, O2N_ROMFS_OPEN_AT_BOOT);
        ok = false;
    } else if (!ok) {
        O2N_ERR("romfs: %s; not served", sd || title ? "out of memory" : "no SD card file system");
    }
    uint32_t opened = 0, later = 0;
    if (ok && title) {
        ok = pack_open_title(pack, &ix, &w, bases);
    } else if (ok && packed) {
        ok = pack_open(sd, pack + strlen(dev), &ix, &w, bases, &parts_open);
        opened = parts_open;
    }
    for (uint32_t i = 0; ok && !packed && i < w.n; i++) {
        if (w.e[i].dir) {
            continue;
        }
        char path[FS_MAX_PATH];
        snprintf(path, sizeof(path), "%s/%s", dir + strlen(dev), w.e[i].path);
        if (w.nparts[i]) {
            ok = open_parts(sd, path, &w, i, &parts_open);
            opened += ok ? w.nparts[i] : 0;
            continue;
        }
        if (lazy && opened >= O2N_ROMFS_OPEN_AT_BOOT) {
            g_lazy[i].lazy = 1;
            g_lazy[i].part = -1;
            g_lazy[i].name = w.e[i].path;
            g_handles[i].lazy = &g_lazy[i];
            later++;
            continue;
        }
        Result rc = fsFsOpenFile(sd, path, FsOpenMode_Read, &g_files[i]);
        if (R_FAILED(rc)) {
            O2N_ERR("romfs: open %s: 0x%x; not served", path, rc);
            ok = false;
            break;
        }
        g_handles[i].session = g_files[i].s.session;
        g_handles[i].object = g_files[i].s.object_id;
        if (opened++ == 0) {
            O2N_INFO("romfs: file objects on session 0x%x (own handle %u), first object %u",
                     g_files[i].s.session, g_files[i].s.own_handle, g_files[i].s.object_id);
        }
    }
    if (ok && !(packed ? pack_check(pack, &w, bases, &ix) : self_check(dir, &w))) {
        O2N_ERR("romfs: the raw read path does not match stdio; not served");
        ok = false;
    }
    if (ok && lazy) {
        o2n_romfs_io_set_lazy(g_lazy, sd->s.session, sd->s.object_id, g_root);
        o2n_romfs_io_set(&g_img, g_handles, g_names, NULL);
        if (!lazy_check(dir, &w)) {
            O2N_ERR("romfs: opening files at their first read does not work; not served");
            ok = false;
        }
    }
    if (!ok) {
        o2n_romfs_io_set(NULL, NULL, NULL, NULL);
        o2n_romfs_io_set_holes(NULL, 0);
        o2n_romfs_io_set_lazy(NULL, 0, 0, NULL);
        free(g_lazy);
        free(g_root);
        free(g_names); /* its paths are the walk's */
        free(g_fstat);
        g_lazy = NULL;
        g_root = NULL;
        g_names = NULL;
        g_fstat = NULL;
        for (uint32_t i = 0; g_files && !packed && i < w.n; i++) {
            if (!w.e[i].dir && serviceIsActive(&g_files[i].s)) {
                fsFileClose(&g_files[i]);
            }
        }
        for (uint32_t k = 0; g_part_files && k < parts_open; k++) {
            fsFileClose(&g_part_files[k]);
        }
        if (title) {
            title_close();
        }
        free(g_files);
        free(g_handles);
        free(g_part_files);
        free(g_part_handles);
        free(g_part_sizes);
        g_files = NULL;
        g_handles = NULL;
        g_part_files = NULL;
        g_part_handles = NULL;
        g_part_sizes = NULL;
        o2n_romfs_free(&g_img);
        swap_close(&swap);
        free(bases);
        free_walk(&w);
        return false;
    }
    swap_handles(&swap);
    free(swap.e);
    free(swap.at);
    free(bases);
    /* The names take the walk's paths over. */
    for (uint32_t i = 0; g_names && i < w.n; i++) {
        w.e[i].path = NULL;
    }
    free_walk(&w);
    o2n_romfs_io_set(&g_img, g_handles, g_names, g_fstat);
    g_storage.size = g_img.size;
    g_storage.read = o2n_romfs_io_read;
    g_storage.ctx = o2n_romfs_io_base();
    o2n_ipc_set_rom_storage(&g_storage);
    char more[96] = "";
    if (later) {
        snprintf(more, sizeof(more), " (%u more opened at their first read, at most %u at once)",
                 later, O2N_ROMFS_LAZY_OPEN);
    } else if (title) {
        snprintf(more, sizeof(more), " (the data parts of the packed RomFS in %s%s, read from "
                 "the title's own RomFS)", "romfs", O2N_ROMFS_PACK_SUFFIX);
    } else if (packed) {
        snprintf(more, sizeof(more), " (the data parts of the packed RomFS in %s%s)", "romfs",
                 O2N_ROMFS_PACK_SUFFIX);
    }
    O2N_INFO("romfs: %u files, %u directories, image 0x%lx bytes (metadata 0x%x at 0x%lx), "
             "%u files open%s, %lu ms; served for fsp-srv 200",
             g_img.file_count, g_img.dir_count, (unsigned long)g_img.size, g_img.meta_size,
             (unsigned long)g_img.meta_offset, opened, more,
             (unsigned long)(armTicksToNs(armGetSystemTick() - t0) / 1000000));
    return true;
}

/* The image file of entry e (its size), or NULL. */
static const O2nRomfsFile *file_of_entry(uint32_t e)
{
    for (uint32_t j = 0; j < g_img.file_count; j++) {
        if (g_img.files[j].entry == e) {
            return &g_img.files[j];
        }
    }
    return NULL;
}

/* Whether range r (file entry e) still holds the bytes the pack was made
   over: the file's size and the hash of the range's first bytes. */
static bool overlay_check(const O2nRovlEntry *r, uint32_t e, uint8_t *buf)
{
    const O2nRomfsFile *f = file_of_entry(e);
    if (!f || f->size != r->file_size) {
        O2N_ERR("romfs: %s: %s is 0x%lx bytes, the pack was made for 0x%lx; its range at "
                "+0x%lx is left out",
                O2N_ROVL_NAME, r->path, (unsigned long)(f ? f->size : 0),
                (unsigned long)r->file_size, (unsigned long)r->offset);
        return false;
    }
    uint64_t n = r->length < O2N_ROVL_CHECK ? r->length : O2N_ROVL_CHECK;
    uint32_t rc = o2n_romfs_io_read_file(e, r->offset, (uint64_t)(uintptr_t)buf, n);
    if (rc || o2n_fnv64(O2N_FNV64_INIT, buf, n) != r->check) {
        O2N_ERR("romfs: %s: the bytes of %s at +0x%lx are not the ones the pack was made over "
                "(read 0x%x); the range is left out",
                O2N_ROVL_NAME, r->path, (unsigned long)r->offset, rc);
        return false;
    }
    return true;
}

static bool image_overlay(const O2nRovlEntry *r, uint8_t *buf, uint64_t *off)
{
    uint64_t data, size;
    if (!o2n_romfs_img_find(&g_img_header, o2n_romfs_view_read, &g_view, r->path, &data, &size) ||
        size != r->file_size) {
        O2N_ERR("romfs: %s: %s missing or wrong size in the packed image; range left out",
                O2N_ROVL_NAME, r->path);
        return false;
    }
    *off = g_img_header.data_off + data + r->offset;
    size_t n = r->length < O2N_ROVL_CHECK ? (size_t)r->length : O2N_ROVL_CHECK;
    if (!o2n_romfs_view_read(&g_view, *off, buf, n) ||
        o2n_fnv64(O2N_FNV64_INIT, buf, n) != r->check) {
        O2N_ERR("romfs: %s: the bytes of %s at +0x%lx differ; range left out",
                O2N_ROVL_NAME, r->path, (unsigned long)r->offset);
        return false;
    }
    return true;
}

/* The overlay pack's entry table (tab bytes) through the title's storage,
   as the game's reads will get the pack's bytes, checked against stdio. */
static bool overlay_table_title(const char *path, const O2nRomfsHandle *h, uint8_t *buf,
                                size_t tab)
{
    uint64_t got = 0;
    uint8_t want[CHECK_BYTES];
    size_t n = tab < CHECK_BYTES ? tab : CHECK_BYTES;
    FILE *f = fopen(path, "rb");
    bool have = f && fread(want, 1, n, f) == n;
    if (f) {
        fclose(f);
    }
    uint32_t rc = o2n_romfs_file_read(h, 0, (uint64_t)(uintptr_t)buf, tab, &got);
    bool same = have && rc == 0 && got == tab && memcmp(buf, want, n) == 0;
    if (!same) {
        O2N_ERR("romfs: %s at 0x%lx of the title's RomFS: read 0x%x through its storage, %s", path,
                (unsigned long)h->base, rc,
                have ? "DIFFERENT from stdio" : "and stdio cannot read it");
    }
    return same;
}

void o2n_romfs_overlay_start(const char *path)
{
    const char *dev = "sdmc:";
    bool packed = g_base.handle.nparts != 0;
    /* In a packed title's own RomFS: read through its data storage. */
    const bool title = title_path(path) != NULL;
    if ((!packed && (!g_handles || !g_names)) || (!title && strncmp(path, dev, strlen(dev)) != 0)) {
        return;
    }
    FsFileSystem *sd = fsdevGetDeviceFileSystem("sdmc");
    struct stat st;
    if ((!sd && !title) || stat(path, &st) != 0) {
        return; /* no pack: the game's own bytes */
    }
    s64 size = 0;
    O2nRomfsHandle th = {0};
    uint64_t tsize = 0;
    Result rc;
    if (title) {
        rc = title_file(path, &th, &tsize) ? 0 : MAKERESULT(Module_Libnx, LibnxError_NotFound);
        size = (s64)tsize;
    } else {
        rc = fsFsOpenFile(sd, path + strlen(dev), FsOpenMode_Read, &g_ovl_file);
        if (R_SUCCEEDED(rc)) {
            rc = fsFileGetSize(&g_ovl_file, &size);
        }
    }
    if (R_FAILED(rc)) {
        O2N_ERR("romfs: open %s: 0x%x; the game's own bytes are served", path, rc);
        return;
    }
    size_t tab = O2N_ROVL_HEADER + (size_t)O2N_ROVL_MAX * O2N_ROVL_ENTRY;
    if ((uint64_t)size < tab) {
        tab = (size_t)size;
    }
    uint8_t *buf = (uint8_t *)malloc(tab > O2N_ROVL_CHECK ? tab : O2N_ROVL_CHECK);
    O2nRovlEntry *ents = (O2nRovlEntry *)calloc(O2N_ROVL_MAX, sizeof(O2nRovlEntry));
    g_ovl = (O2nRovl *)calloc(O2N_ROVL_MAX, sizeof(O2nRovl));
    u64 got = 0;
    char err[128] = "";
    int n = -1;
    if (buf && ents && g_ovl &&
        (title ? overlay_table_title(path, &th, buf, tab)
               : R_SUCCEEDED(fsFileRead(&g_ovl_file, 0, buf, tab, FsReadOption_None, &got)) &&
                     got == tab)) {
        n = o2n_rovl_parse(buf, tab, (uint64_t)size, ents, O2N_ROVL_MAX, err, sizeof(err));
    } else {
        snprintf(err, sizeof(err), "cannot read its entry table");
    }
    uint32_t kept = 0, files = 0, last = UINT32_MAX;
    int last_path = -1;
    uint64_t bytes = 0;
    for (int i = 0; i < n; i++) {
        uint32_t e = 0;
        uint64_t off = ents[i].offset;
        if (packed) {
            if (!image_overlay(&ents[i], buf, &off)) {
                continue;
            }
        } else {
            e = UINT32_MAX;
            for (uint32_t k = 0; k < g_img.file_count && e == UINT32_MAX; k++) {
                uint32_t ek = g_img.files[k].entry;
                if (g_names[ek] && strcmp(g_names[ek], ents[i].path) == 0) {
                    e = ek;
                }
            }
            if (e == UINT32_MAX) {
                O2N_ERR("romfs: %s names %s, which the RomFS does not have; left out",
                        O2N_ROVL_NAME, ents[i].path);
                continue;
            }
            if (!overlay_check(&ents[i], e, buf)) {
                continue;
            }
        }
        /* Packed ranges all use entry zero and are sorted by image offset. */
        uint32_t at = kept;
        while (at && (g_ovl[at - 1].entry > e ||
                      (g_ovl[at - 1].entry == e && g_ovl[at - 1].offset > off))) {
            at--;
        }
        if (packed && ((at && g_ovl[at - 1].offset + g_ovl[at - 1].length > off) ||
                       (at < kept && off + ents[i].length > g_ovl[at].offset))) {
            O2N_ERR("romfs: %s: overlapping image range for %s; range left out",
                    O2N_ROVL_NAME, ents[i].path);
            continue;
        }
        for (uint32_t k = kept; k > at; k--) {
            g_ovl[k] = g_ovl[k - 1];
        }
        g_ovl[at] = (O2nRovl){e, off, ents[i].length, ents[i].data};
        kept++;
        files += packed ? (last_path < 0 || strcmp(ents[last_path].path, ents[i].path) != 0)
                        : e != last;
        last_path = i;
        last = e;
        bytes += ents[i].length;
    }
    free(ents);
    free(buf);
    if (n < 0) {
        O2N_ERR("romfs: %s: %s; the game's own bytes are served", path, err);
    }
    if (!kept) {
        if (!title) {
            fsFileClose(&g_ovl_file);
        }
        free(g_ovl);
        g_ovl = NULL;
        return;
    }
    O2nRomfsHandle h = {.session = g_ovl_file.s.session, .object = g_ovl_file.s.object_id};
    o2n_romfs_io_set_overlay(g_ovl, kept, title ? &th : &h);
    O2N_INFO("romfs: %s: %u of %d ranges over %u file(s) are served from it (0x%lx bytes of "
             "the files)",
             O2N_ROVL_NAME, kept, n, files, (unsigned long)bytes);
}

/* --- DLC (o2n/dlc.h) ------------------------------------------------------
   Each DLC folder the rules let through becomes an image of its own, served
   for fsp-srv 202. Every file of it is opened when first read, from the
   slots the base game's files past its boot budget use, so the base game's
   open files stay as they are; the read check's file is closed again. */

_Static_assert(O2N_ROMFS_IMAGES == 1u + O2N_DLC_MAX, "an image for the base game and each DLC");

/* Memory the DLC images keep at most (their tables, names, handles and
   file states), so DLC cannot take the launcher heap the later boot steps
   need; a DLC past it is not served. */
#define DLC_KEEP_MAX (8u << 20)
/* The runtime heap the boot steps between the DLC and the graphics start
   take (lazy memory, RAM compression's bookkeeping), on top of the
   graphics start's own (o2n_gfx_start_heap) when o2n_gfx_keep_heap did
   not keep that. */
#define DLC_HEAP_MARGIN (4u << 20)
/* dlc/ entries with a DLC folder's name looked at at most. */
#define DLC_SCAN_MAX 256u

typedef struct {
    O2nRomfsServe serve;
    O2nRomfsImage img;
    O2nRomfsHandle *handles;      /* by entry */
    O2nRomfsHandle *part_handles; /* each file part, or each data part of a packed image */
    uint64_t *part_sizes;
    O2nRomfsLazy *lazy; /* each file on the card */
    const char **names; /* by entry, the walk's paths */
    char *root;         /* card path of the romfs folder or pack */
    O2nIpcRomStorage storage;
    uint32_t n; /* entries */
} Dlc;

static O2nDlcSet g_dlc_set;
static uint64_t g_dlc_kept; /* bytes the DLC served keep */

static void dlc_free(Dlc *d)
{
    if (!d) {
        return;
    }
    o2n_romfs_io_drop(&d->serve);
    for (uint32_t i = 0; d->names && i < d->n; i++) {
        free((void *)d->names[i]);
    }
    free(d->names);
    free(d->handles);
    free(d->part_handles);
    free(d->part_sizes);
    free(d->lazy);
    free(d->root);
    o2n_romfs_free(&d->img);
    free(d);
}

/* The first CHECK_BYTES of one file of d through its read path (the file
   opened at the read and closed after) against stdio. path: the card path
   of the romfs folder or pack ("sdmc:/..."), or a packed title's pack
   ("romfs:/..."). */
static bool dlc_check(Dlc *d, const char *path, bool packed, const Walk *w,
                      const uint64_t *bases, const O2nRomfsPackIndex *ix)
{
    for (uint32_t i = 0; i < w->n; i++) {
        char full[O2N_PATH_MAX + O2N_ROMFS_PATH_MAX + 128];
        uint64_t at = 0;
        if (w->e[i].dir || w->e[i].size < CHECK_BYTES || (!packed && w->nparts[i])) {
            continue;
        }
        if (packed) {
            uint32_t k;
            if (!stored_at(w, ix, bases[i], &k, &at)) {
                continue;
            }
            snprintf(full, sizeof(full), "%s/%u", path, k);
        } else {
            snprintf(full, sizeof(full), "%s/%s", path, d->names[i]);
        }
        uint8_t *raw = (uint8_t *)malloc(CHECK_BYTES), want[CHECK_BYTES];
        FILE *f = fopen(full, "rb");
        bool have = f && fseek(f, (long)at, SEEK_SET) == 0 &&
                    fread(want, 1, CHECK_BYTES, f) == CHECK_BYTES;
        if (f) {
            fclose(f);
        }
        uint32_t rc = raw ? o2n_romfs_io_read_entry(&d->serve, i, 0, (uint64_t)(uintptr_t)raw,
                                                    CHECK_BYTES)
                          : 1;
        bool same = have && rc == 0 && memcmp(raw, want, CHECK_BYTES) == 0;
        o2n_romfs_io_drop(&d->serve);
        O2N_INFO("dlc %016lx: read check on %s: result 0x%x, %s", (unsigned long)d->serve.id,
                 d->names[i], rc, same ? "same as stdio" : "DIFFERENT from stdio");
        free(raw);
        return same;
    }
    O2N_INFO("dlc %016lx: no file of %u bytes to check the read path with",
             (unsigned long)d->serve.id, CHECK_BYTES);
    return true;
}

/* The sizes of the np parts of a file stored in parts (path: its parts
   folder) into sizes; whether they add up to total. */
static bool dlc_part_sizes(const char *path, uint32_t np, uint64_t total, uint64_t *sizes)
{
    uint64_t sum = 0;
    for (uint32_t k = 0; k < np; k++) {
        char pp[O2N_PATH_MAX + O2N_ROMFS_PATH_MAX + 160];
        struct stat st;
        snprintf(pp, sizeof(pp), "%s/%u", path, k);
        if (stat(pp, &st) != 0 || !S_ISREG(st.st_mode)) {
            return false;
        }
        sizes[k] = (uint64_t)st.st_size;
        sum += sizes[k];
    }
    return sum == total;
}

/* Builds the image of DLC id from its folder dir ("sdmc:/.../dlc/<id>",
   or a packed title's "romfs:/.../dlc/<id>"), as image `image`. A DLC that
   only unlocks content in the game (a file of a few bytes) is served like
   any other. NULL when it is not served (logged): no romfs, a bad tree,
   past the memory DLC may keep, too little heap left, or a read check that
   fails. */
static Dlc *dlc_build(FsFileSystem *sd, const char *dir, uint64_t id, uint32_t image)
{
    const char *dev = "sdmc:";
    unsigned long lid = (unsigned long)id;
    uint32_t index = o2n_dlc_index(id);
    u64 t0 = armGetSystemTick();
    char romfs[O2N_PATH_MAX + 64], pack[O2N_PATH_MAX + 80], index_path[O2N_PATH_MAX + 96];
    snprintf(romfs, sizeof(romfs), "%s/romfs", dir);
    snprintf(pack, sizeof(pack), "%s%s", romfs, O2N_ROMFS_PACK_SUFFIX);
    snprintf(index_path, sizeof(index_path), "%s/%s", pack, O2N_ROMFS_PACK_INDEX);
    struct stat st;
    bool packed = stat(index_path, &st) == 0;
    /* In a packed title's own RomFS: its data parts are read through the
       title's data storage, nothing is opened at a read. */
    const bool title = title_path(dir) != NULL;
    if (!packed && (stat(romfs, &st) != 0 || !S_ISDIR(st.st_mode))) {
        O2N_ERR("dlc %016lx: no romfs folder and no romfs%s in its folder; not served", lid,
                O2N_ROMFS_PACK_SUFFIX);
        return NULL;
    }
    if (title && !packed) {
        O2N_ERR("dlc %016lx: a plain romfs folder in the title; a packed title carries DLC only "
                "packed, as romfs%s; not served",
                lid, O2N_ROMFS_PACK_SUFFIX);
        return NULL;
    }
    Walk w = {0};
    uint64_t *bases = NULL;
    O2nRomfsPackIndex ix = {0};
    Dlc *d = NULL;
    bool ok;
    if (packed) {
        ok = pack_read(index_path, &w, &bases, &ix);
        if (!ok) {
            O2N_ERR("dlc %016lx: its packed RomFS cannot be read; not served", lid);
        }
    } else {
        w.e = (O2nRomfsEntry *)calloc(ROMFS_MAX_ENTRIES, sizeof(O2nRomfsEntry));
        w.nparts = (uint8_t *)calloc(ROMFS_MAX_ENTRIES, 1);
        ok = w.e && w.nparts && walk(&w, romfs, "");
        if (!ok) {
            O2N_ERR("dlc %016lx: %s; not served", lid,
                    !w.e || !w.nparts ? "out of memory"
                    : w.full          ? "more than 32768 files and folders (a packed RomFS has "
                                        "no such limit)"
                                      : "its romfs folder cannot be read");
        }
    }
    uint64_t bytes = 0;
    uint32_t files = 0, nlazy = 0;
    uint64_t names = 0;
    for (uint32_t i = 0; ok && i < w.n; i++) {
        names += strlen(w.e[i].path) + 1;
        if (!w.e[i].dir) {
            bytes += w.e[i].size;
            files++;
            nlazy += !packed && w.nparts[i] ? w.nparts[i] : 1u;
        }
    }
    char err[160] = "";
    d = ok ? (Dlc *)calloc(1, sizeof(Dlc)) : NULL;
    if (ok && (!d || o2n_romfs_build(w.e, w.n, &d->img, err, sizeof(err)) != 0)) {
        O2N_ERR("dlc %016lx: %s; not served", lid, d ? err : "out of memory");
        ok = false;
    }
    /* What it keeps: the image's tables, the names, a handle per entry and
       per part, and a state per file on the card. */
    uint32_t nparts = packed ? ix.parts : w.parts;
    if (packed) {
        nlazy = title ? 0 : ix.parts;
    }
    uint64_t cost = ok ? sizeof(Dlc) + d->img.meta_size +
                             (uint64_t)d->img.file_count * sizeof(O2nRomfsFile) + names +
                             (uint64_t)w.n * (sizeof(char *) + sizeof(O2nRomfsHandle)) +
                             (uint64_t)nparts * (sizeof(O2nRomfsHandle) + sizeof(uint64_t)) +
                             (uint64_t)w.nholes * sizeof(O2nRomfsHole) +
                             (uint64_t)nlazy * sizeof(O2nRomfsLazy)
                       : 0;
    if (ok && g_dlc_kept + cost > DLC_KEEP_MAX) {
        O2N_ERR("dlc %016lx: it needs %lu KiB of tables, and DLC may keep %u KiB in all (%lu KiB "
                "kept); not served",
                lid, (unsigned long)(cost >> 10), DLC_KEEP_MAX >> 10,
                (unsigned long)(g_dlc_kept >> 10));
        ok = false;
    }
    O2nRomfsHole *holes = NULL;
    if (ok) {
        d->n = w.n;
        d->names = (const char **)calloc(w.n ? w.n : 1, sizeof(char *));
        d->handles = (O2nRomfsHandle *)calloc(w.n ? w.n : 1, sizeof(O2nRomfsHandle));
        d->part_handles = (O2nRomfsHandle *)calloc(nparts ? nparts : 1, sizeof(O2nRomfsHandle));
        d->part_sizes = part_sizes_new(nparts ? nparts : 1, &w, &holes);
        d->lazy = (O2nRomfsLazy *)calloc(nlazy ? nlazy : 1, sizeof(O2nRomfsLazy));
        d->root = strdup(title ? title_path(pack) : (packed ? pack : romfs) + strlen(dev));
        ok = d->names && d->handles && d->part_handles && d->part_sizes && d->lazy && d->root;
        if (!ok) {
            O2N_ERR("dlc %016lx: out of memory; not served", lid);
        }
    }
    /* The names take the walk's paths over. */
    for (uint32_t i = 0; ok && i < w.n; i++) {
        d->names[i] = w.e[i].path;
        w.e[i].path = NULL;
    }
    for (uint32_t k = 0; ok && title && k < ix.parts; k++) {
        char pp[O2N_PATH_MAX + 96];
        uint64_t have = 0;
        snprintf(pp, sizeof(pp), "%s/%u", pack, k);
        if (!title_file(pp, &d->part_handles[k], &have) || have != ix.sizes[k]) {
            O2N_ERR("dlc %016lx: data part %s is 0x%lx bytes in the title, the index says 0x%lx; "
                    "not served",
                    lid, pp, (unsigned long)have, (unsigned long)ix.sizes[k]);
            ok = false;
        }
        d->part_sizes[k] = ix.sizes[k];
    }
    if (ok && title) {
        for (uint32_t i = 0; i < w.n; i++) {
            if (!w.e[i].dir) {
                d->handles[i] = (O2nRomfsHandle){.nparts = ix.parts,
                                                 .parts = d->part_handles,
                                                 .part_sizes = d->part_sizes,
                                                 .base = bases[i]};
            }
        }
        ok = title_parts_check(pack, d->part_handles, d->part_sizes, ix.parts);
    } else if (ok && packed) {
        for (uint32_t k = 0; k < ix.parts; k++) {
            char pp[O2N_PATH_MAX + 96];
            snprintf(pp, sizeof(pp), "%s/%u", pack, k);
            uint64_t have = stat(pp, &st) == 0 ? (uint64_t)st.st_size : 0;
            if (have != ix.sizes[k]) {
                O2N_ERR("dlc %016lx: data part %s is 0x%lx bytes, the index says 0x%lx; not "
                        "served",
                        lid, pp, (unsigned long)have, (unsigned long)ix.sizes[k]);
                ok = false;
                break;
            }
            d->lazy[k] = (O2nRomfsLazy){.lazy = 1, .part = (int16_t)k};
            d->part_handles[k].lazy = &d->lazy[k];
            d->part_sizes[k] = ix.sizes[k];
        }
        for (uint32_t i = 0; ok && i < w.n; i++) {
            if (!w.e[i].dir) {
                d->handles[i] = (O2nRomfsHandle){.nparts = ix.parts,
                                                 .parts = d->part_handles,
                                                 .part_sizes = d->part_sizes,
                                                 .base = bases[i]};
            }
        }
    } else if (ok) {
        uint32_t u = 0, p = 0;
        for (uint32_t i = 0; ok && i < w.n; i++) {
            if (w.e[i].dir) {
                continue;
            }
            if (!w.nparts[i]) {
                d->lazy[u] = (O2nRomfsLazy){.lazy = 1, .part = -1, .name = d->names[i]};
                d->handles[i].lazy = &d->lazy[u++];
                continue;
            }
            char pp[O2N_PATH_MAX + O2N_ROMFS_PATH_MAX + 96];
            snprintf(pp, sizeof(pp), "%s/%s%s", romfs, d->names[i], O2N_ROMFS_PARTS_SUFFIX);
            if (!dlc_part_sizes(pp, w.nparts[i], w.e[i].size, &d->part_sizes[p])) {
                O2N_ERR("dlc %016lx: the parts of %s changed since they were listed; not served",
                        lid, d->names[i]);
                ok = false;
                break;
            }
            for (uint32_t k = 0; k < w.nparts[i]; k++) {
                d->lazy[u] = (O2nRomfsLazy){.lazy = 1, .part = (int16_t)k, .name = d->names[i]};
                d->part_handles[p + k].lazy = &d->lazy[u++];
            }
            d->handles[i] = (O2nRomfsHandle){.nparts = w.nparts[i],
                                             .parts = &d->part_handles[p],
                                             .part_sizes = &d->part_sizes[p]};
            p += w.nparts[i];
        }
    }
    if (ok) {
        d->serve = (O2nRomfsServe){.img = &d->img,
                                   .holes = holes,
                                   .nholes = w.nholes,
                                   .handles = d->handles,
                                   .names = d->names,
                                   .fs_session = sd ? sd->s.session : 0,
                                   .fs_object = sd ? sd->s.object_id : 0,
                                   .root = d->root,
                                   .image = image,
                                   .id = id};
        ok = dlc_check(d, packed ? pack : romfs, packed, &w, bases, &ix);
        if (!ok) {
            O2N_ERR("dlc %016lx: the read path does not match stdio; not served", lid);
        }
    }
    free(bases);
    free_walk(&w);
    /* The graphics start later takes the GPU driver's memory and the
       framebuffers from the same heap: a DLC that leaves too little for
       them is not served, so the game starts without it. */
    uint64_t tmem, fb;
    o2n_gfx_start_heap(&tmem, &fb);
    if (o2n_gfx_heap_kept()) {
        tmem = fb = 0;
    }
    if (ok && !o2n_heap_room(tmem, fb, DLC_HEAP_MARGIN)) {
        char heap[192];
        o2n_heap_text(heap, sizeof(heap), true);
        O2N_ERR("dlc %016lx: the runtime heap left after it cannot hold the GPU driver's memory "
                "(%lu KiB, 0 when kept) and the framebuffers (%lu KiB) with %u KiB to spare; not "
                "served",
                lid, (unsigned long)(tmem >> 10), (unsigned long)(fb >> 10),
                DLC_HEAP_MARGIN >> 10);
        O2N_ERR("dlc %016lx: runtime heap: %s", lid, heap);
        ok = false;
    }
    if (!ok) {
        dlc_free(d);
        return NULL;
    }
    g_dlc_kept += cost;
    d->storage.size = d->img.size;
    d->storage.read = o2n_romfs_io_read;
    d->storage.ctx = &d->serve;
    O2N_INFO("dlc %016lx: index %u, %u file(s), %lu bytes, image 0x%lx bytes (%s), built in %lu "
             "ms; served",
             lid, index, files, (unsigned long)bytes, (unsigned long)d->img.size,
             title ? "packed RomFS in the title" : packed ? "packed RomFS" : "romfs folder",
             (unsigned long)(armTicksToNs(armGetSystemTick() - t0) / 1000000));
    return d;
}

void o2n_dlc_start(const char *game_dir, const char *off)
{
    char dir[O2N_PATH_MAX];
    snprintf(dir, sizeof(dir), "%s/%s", game_dir, O2N_DLC_DIR);
    DIR *dd = opendir(dir);
    if (!dd) {
        O2N_INFO("dlc: no %s folder in the game's folder; aoc:u and fsp-srv 202 go to the system",
                 O2N_DLC_DIR);
        return;
    }
    /* The DLC folders' IDs and names as the card writes them. */
    typedef struct {
        uint64_t id;
        char name[17];
    } Found;
    Found *found = (Found *)calloc(DLC_SCAN_MAX, sizeof(Found));
    uint64_t *ids = (uint64_t *)calloc(DLC_SCAN_MAX, sizeof(uint64_t));
    uint32_t n = 0, more = 0;
    struct dirent *de;
    while (found && ids && (de = readdir(dd)) != NULL) {
        uint64_t id;
        if (!o2n_dlc_parse_name(de->d_name, &id)) {
            continue;
        }
        if (n < DLC_SCAN_MAX) {
            found[n].id = id;
            memcpy(found[n].name, de->d_name, 16);
            ids[n++] = id;
        } else {
            more++;
        }
    }
    closedir(dd);
    if (!found || !ids) {
        O2N_ERR("dlc: out of memory; none served");
        free(found);
        free(ids);
        return;
    }
    if (more) {
        O2N_ERR("dlc: %u more DLC folders past the first %u are not looked at", more, DLC_SCAN_MAX);
    }
    /* By ascending ID: the card lists a folder in no set order, and which
       base is served first and which DLC the cap leaves out must not
       depend on it. Each DLC then joins the set at its end, so its image
       number is its slot + 1. */
    o2n_dlc_sort(ids, n);
    /* Turned off in the settings app (a packed title's own DLC). */
    uint64_t off_ids[O2N_PACKED_DLC_MAX];
    uint32_t noff = off && n ? o2n_packed_dlc_off_read(off, off_ids, O2N_PACKED_DLC_MAX) : 0;
    FsFileSystem *sd = fsdevGetDeviceFileSystem("sdmc");
    /* A packed title's DLC are read through its data storage, not the card. */
    if (n && !title_path(game_dir) && (!sd || sd->s.object_id == 0)) {
        O2N_ERR("dlc: the SD card's session is not a domain to open DLC files on; none served");
        n = 0;
    }
    /* The graphics start's blocks, before the DLC's tables split the free
       space. */
    if (n && !o2n_gfx_keep_heap()) {
        O2N_ERR("memory: the runtime heap cannot keep the GPU driver's memory and the "
                "framebuffers now; the graphics start takes them later");
    }
    uint32_t full = 0;
    for (uint32_t i = 0; i < n; i++) {
        unsigned long lid = (unsigned long)ids[i];
        const char *name = NULL;
        for (uint32_t j = 0; j < n && !name; j++) {
            name = found[j].id == ids[i] ? found[j].name : NULL;
        }
        bool turned_off = false;
        for (uint32_t k = 0; k < noff; k++) {
            turned_off |= off_ids[k] == ids[i];
        }
        if (turned_off) {
            O2N_INFO("dlc %016lx: turned off in the settings app (%s); not served", lid, off);
            continue;
        }
        O2nDlcVerdict v = o2n_dlc_check(&g_dlc_set, ids[i]);
        char sub[O2N_PATH_MAX + 32];
        struct stat st;
        snprintf(sub, sizeof(sub), "%s/%s", dir, name);
        if (v == O2N_DLC_INDEX_ZERO) {
            O2N_ERR("dlc %016lx: index 0 (DLC indices start at 1); not served", lid);
        } else if (v == O2N_DLC_OTHER_BASE) {
            O2N_ERR("dlc %016lx: base %016lx, not the base %016lx of the DLC served first; not "
                    "served",
                    lid, (unsigned long)o2n_dlc_base(ids[i]), (unsigned long)g_dlc_set.base);
        } else if (v == O2N_DLC_SAME_INDEX) {
            O2N_ERR("dlc %016lx: served already from another folder; not served again", lid);
        } else if (v == O2N_DLC_FULL) {
            full++;
        } else if (stat(sub, &st) != 0 || !S_ISDIR(st.st_mode)) {
            O2N_ERR("dlc %016lx: not a folder; not served", lid);
        } else {
            Dlc *d = dlc_build(sd, sub, ids[i], g_dlc_set.count + 1);
            if (d && o2n_dlc_add(&g_dlc_set, ids[i], &d->storage)) {
                o2n_romfs_io_add(&d->serve);
            } else {
                dlc_free(d);
            }
        }
    }
    free(found);
    free(ids);
    if (full) {
        O2N_ERR("dlc: %u more DLC not served: at most %u are", full, O2N_DLC_MAX);
    }
    if (!g_dlc_set.count) {
        O2N_INFO("dlc: none served; aoc:u and fsp-srv 202 go to the system");
        return;
    }
    /* The indices, as many as keep the line within one log line. */
    char list[128];
    size_t used = 0;
    list[0] = 0;
    for (uint32_t i = 0; i < g_dlc_set.count; i++) {
        if (used + 12 >= sizeof(list)) {
            snprintf(list + used, sizeof(list) - used, ", ...");
            break;
        }
        used += (size_t)snprintf(list + used, sizeof(list) - used, "%s%u", i ? ", " : "",
                                 o2n_dlc_index(g_dlc_set.items[i].id));
    }
    o2n_ipc_set_dlc(&g_dlc_set);
    O2N_INFO("dlc: %u served, base %016lx, indices %s; aoc:u and fsp-srv 202 answered for them",
             g_dlc_set.count, (unsigned long)g_dlc_set.base, list);
    char heap[192];
    o2n_heap_text(heap, sizeof(heap), false);
    O2N_INFO("memory: runtime heap after the DLC%s: %s",
             o2n_gfx_heap_kept() ? " (the graphics start's blocks kept)" : "", heap);
}
