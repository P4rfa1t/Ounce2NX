#pragma once

/*
 * Finds a file's data in a RomFS image by its path, reading the image
 * through a callback: the header at 0, then only the directory and file
 * entries on the way to the file (never a whole table). A packed title
 * (o2n/packed.h) uses it on its own RomFS, which the runtime then reads
 * with IStorage::Read at the offsets found here.
 *
 * The header (o2n/romfs.h has the layout) gives each table's offset and
 * size and the offset of the file data. A directory entry is u32 parent,
 * sibling, first child directory, first file, next in its hash chain, name
 * length, then the name; a file entry is u32 parent, sibling, u64 data
 * offset (from the file data), u64 size, u32 next in its hash chain, name
 * length, then the name. The root directory is entry 0 of the directory
 * table. The lookup walks each directory's child and sibling links by name,
 * so it does not depend on the hash tables.
 */

#include <stddef.h>
#include <stdint.h>

/* Reads n bytes at off of the image into buf: 0, or -1 (a short read too). */
typedef int (*O2nRomfsFindReadFn)(void *ctx, uint64_t off, void *buf, size_t n);

typedef struct {
    O2nRomfsFindReadFn read;
    void *ctx;
    uint64_t size; /* of the image; 0 when not known */
    uint64_t dir_table, dir_size, file_table, file_size;
    uint64_t data; /* where the file data starts */
} O2nRomfsFind;

/* Reads and checks the header (its size field, tables inside the image
   when size is known). Returns 0, or -1 with err set. */
int o2n_romfs_find_open(O2nRomfsFind *f, O2nRomfsFindReadFn read, void *ctx, uint64_t size,
                        char *err, size_t errsz);

/* The file at path ('/'-separated from the root, a leading '/' allowed):
   its data's offset from the start of the image and its size. Returns 1,
   0 when there is no such file (a folder of that name is not one), or -1
   with err set (a bad path, an entry outside its table, a loop, a failed
   read). */
int o2n_romfs_find(const O2nRomfsFind *f, const char *path, uint64_t *offset, uint64_t *size,
                   char *err, size_t errsz);
