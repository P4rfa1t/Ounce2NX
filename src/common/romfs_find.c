#include "o2n/romfs_find.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "o2n/romfs.h"
#include "o2n/util.h"

#define DIR_ENTRY 0x18u
#define FILE_ENTRY 0x20u
#define NO_NAME ((size_t)-1)

/* Whether [off, off + len) lies after the header and, when the image's size
   is known, inside the image. */
static bool in_image(const O2nRomfsFind *f, uint64_t off, uint64_t len)
{
    return off >= O2N_ROMFS_HEADER_SIZE && off + len >= off && (!f->size || off + len <= f->size);
}

int o2n_romfs_find_open(O2nRomfsFind *f, O2nRomfsFindReadFn read, void *ctx, uint64_t size,
                        char *err, size_t errsz)
{
    memset(f, 0, sizeof(*f));
    uint8_t h[O2N_ROMFS_HEADER_SIZE];
    if (!read || (size && size < sizeof(h)) || read(ctx, 0, h, sizeof(h)) != 0) {
        snprintf(err, errsz, "cannot read the RomFS header");
        return -1;
    }
    if (o2n_rd64(h) != O2N_ROMFS_HEADER_SIZE) {
        snprintf(err, errsz, "the RomFS header gives its size as 0x%lx, not 0x%x",
                 (unsigned long)o2n_rd64(h), O2N_ROMFS_HEADER_SIZE);
        return -1;
    }
    f->read = read;
    f->ctx = ctx;
    f->size = size;
    f->dir_table = o2n_rd64(h + 0x18);
    f->dir_size = o2n_rd64(h + 0x20);
    f->file_table = o2n_rd64(h + 0x38);
    f->file_size = o2n_rd64(h + 0x40);
    f->data = o2n_rd64(h + 0x48);
    if (f->dir_size < DIR_ENTRY || f->dir_size > UINT32_MAX || f->file_size > UINT32_MAX ||
        !in_image(f, f->dir_table, f->dir_size) || !in_image(f, f->file_table, f->file_size) ||
        !in_image(f, f->data, 0)) {
        snprintf(err, errsz,
                 "the RomFS header's tables do not fit the image (directories 0x%lx+0x%lx, files "
                 "0x%lx+0x%lx, data at 0x%lx, image 0x%lx bytes)",
                 (unsigned long)f->dir_table, (unsigned long)f->dir_size,
                 (unsigned long)f->file_table, (unsigned long)f->file_size,
                 (unsigned long)f->data, (unsigned long)size);
        memset(f, 0, sizeof(*f));
        return -1;
    }
    return 0;
}

typedef struct {
    uint32_t sibling, child_dir, child_file; /* a directory's links */
    uint64_t data, size;                     /* a file's data, from the file data's start */
} Entry;

/* The entry at off of the directory or file table into *e; with a name of
   len bytes, whether the entry's name is that one (NO_NAME: not read). */
static int entry_read(const O2nRomfsFind *f, bool dir, uint32_t off, const char *name,
                      size_t len, Entry *e, bool *same, char *err, size_t errsz)
{
    const char *what = dir ? "directory" : "file";
    uint64_t table = dir ? f->dir_table : f->file_table;
    uint64_t tsize = dir ? f->dir_size : f->file_size;
    uint32_t hs = dir ? DIR_ENTRY : FILE_ENTRY;
    uint8_t b[FILE_ENTRY];
    if ((uint64_t)off + hs > tsize) {
        snprintf(err, errsz, "a %s entry at 0x%x lies outside its table (0x%lx bytes)", what, off,
                 (unsigned long)tsize);
        return -1;
    }
    if (f->read(f->ctx, table + off, b, hs) != 0) {
        snprintf(err, errsz, "cannot read the %s entry at 0x%x", what, off);
        return -1;
    }
    memset(e, 0, sizeof(*e));
    e->sibling = o2n_rd32(b + 4);
    uint32_t name_len;
    if (dir) {
        e->child_dir = o2n_rd32(b + 8);
        e->child_file = o2n_rd32(b + 12);
        name_len = o2n_rd32(b + 20);
    } else {
        e->data = o2n_rd64(b + 8);
        e->size = o2n_rd64(b + 16);
        name_len = o2n_rd32(b + 28);
    }
    if (name_len > O2N_ROMFS_PATH_MAX || (uint64_t)off + hs + name_len > tsize) {
        snprintf(err, errsz, "the name of the %s entry at 0x%x (0x%x bytes) runs past its table",
                 what, off, name_len);
        return -1;
    }
    *same = false;
    if (len != NO_NAME && name_len == len) {
        char nb[O2N_ROMFS_PATH_MAX];
        if (len && f->read(f->ctx, table + off + hs, nb, len) != 0) {
            snprintf(err, errsz, "cannot read the name of the %s entry at 0x%x", what, off);
            return -1;
        }
        *same = memcmp(nb, name, len) == 0;
    }
    return 0;
}

/* The entry named name (len bytes) in the chain of siblings from first, of
   the directory or file table: its offset into *at and the entry into *e.
   1, 0 if the chain has none, -1 on an error. *steps counts down the entries
   that may still be read; at 0 the chain is a loop. */
static int chain_find(const O2nRomfsFind *f, bool dir, uint32_t first, const char *name,
                      size_t len, uint64_t *steps, uint32_t *at, Entry *e, char *err,
                      size_t errsz)
{
    for (uint32_t off = first; off != O2N_ROMFS_EMPTY; off = e->sibling) {
        if (*steps == 0) {
            snprintf(err, errsz, "the RomFS %s entries make a loop", dir ? "directory" : "file");
            return -1;
        }
        --*steps;
        bool same;
        if (entry_read(f, dir, off, name, len, e, &same, err, errsz) != 0) {
            return -1;
        }
        if (same) {
            *at = off;
            return 1;
        }
    }
    return 0;
}

int o2n_romfs_find(const O2nRomfsFind *f, const char *path, uint64_t *offset, uint64_t *size,
                   char *err, size_t errsz)
{
    if (!f->read || !path) {
        snprintf(err, errsz, "no RomFS open");
        return -1;
    }
    const char *p = path[0] == '/' ? path + 1 : path;
    /* Every name of the path is checked first, so a bad path is refused
       wherever the walk would stop. */
    for (const char *q = p;;) {
        const char *slash = strchr(q, '/');
        size_t len = slash ? (size_t)(slash - q) : strlen(q);
        if (len == 0 || len > O2N_ROMFS_PATH_MAX) {
            snprintf(err, errsz, "%s is not a path in a RomFS", path);
            return -1;
        }
        if (!slash) {
            break;
        }
        q = slash + 1;
    }
    /* Each entry is read at most once on a sound walk: more reads than
       entries, and the links go round. */
    uint64_t steps = f->dir_size / DIR_ENTRY + f->file_size / FILE_ENTRY + 1;
    uint32_t dir = 0; /* the root */
    for (;;) {
        const char *slash = strchr(p, '/');
        size_t len = slash ? (size_t)(slash - p) : strlen(p);
        Entry d, e;
        bool unused;
        if (entry_read(f, true, dir, NULL, NO_NAME, &d, &unused, err, errsz) != 0) {
            return -1;
        }
        uint32_t at;
        int r = chain_find(f, slash != NULL, slash ? d.child_dir : d.child_file, p, len, &steps,
                           &at, &e, err, errsz);
        if (r <= 0) {
            return r;
        }
        if (slash) {
            dir = at;
            p = slash + 1;
            continue;
        }
        uint64_t start = f->data + e.data;
        if (start < f->data || start + e.size < start || (f->size && start + e.size > f->size)) {
            snprintf(err, errsz,
                     "the data of %s (0x%lx bytes at 0x%lx of the file data) lies outside the "
                     "image",
                     path, (unsigned long)e.size, (unsigned long)e.data);
            return -1;
        }
        *offset = start;
        *size = e.size;
        return 1;
    }
}
