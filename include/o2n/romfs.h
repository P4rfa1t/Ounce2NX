#pragma once

/*
 * A RomFS image built over an extracted RomFS tree (the dump's romfs folder
 * on the SD card), so the game's own RomFS reader can mount it: the
 * runtime serves fsp-srv OpenDataStorageByCurrentProcess with it.
 *
 * Only the metadata is built in memory; file contents stay in the files.
 * Layout, as other RomFS builders write it:
 *   0x000  header (0x50 bytes), zero up to 0x200
 *   0x200  file partition: each file's data at a 16-byte aligned offset
 *   then   directory hash table, directory table, file hash table, file
 *          table (the metadata), at a 4-byte aligned offset
 * Tables are sorted by full path. Entry names are padded to 4 bytes. A hash
 * bucket holds the first entry offset of its chain (0xFFFFFFFF: empty).
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define O2N_ROMFS_HEADER_SIZE 0x50u
#define O2N_ROMFS_PARTITION 0x200u
#define O2N_ROMFS_EMPTY 0xFFFFFFFFu
#define O2N_ROMFS_PATH_MAX 0x300u /* full path bytes, with the leading '/' */

/* One item of the tree: path relative to the tree's root, '/'-separated, no
   leading or trailing '/'. Directories are needed only when empty; the
   builder creates every parent directory itself. */
typedef struct {
    const char *path;
    uint64_t size;
    bool dir;
} O2nRomfsEntry;

/* A file's data in the image. */
typedef struct {
    uint64_t offset; /* from the start of the image */
    uint64_t size;
    uint32_t entry; /* index of its O2nRomfsEntry */
} O2nRomfsFile;

typedef struct {
    uint8_t header[O2N_ROMFS_HEADER_SIZE];
    uint8_t *meta; /* the four tables, meta_size bytes at meta_offset */
    uint64_t meta_offset;
    uint32_t meta_size;
    O2nRomfsFile *files; /* by offset */
    uint32_t file_count;
    uint32_t dir_count; /* with the root */
    uint64_t data_end;   /* end of the file partition */
    uint64_t size;       /* of the image */
} O2nRomfsImage;

/* Allocates with malloc. Returns 0, or -1 with err set. */
int o2n_romfs_build(const O2nRomfsEntry *entries, uint32_t count, O2nRomfsImage *img, char *err,
                    size_t errsz);
void o2n_romfs_free(O2nRomfsImage *img);

/* The RomFS name hash, of an entry's name and its parent's entry offset. */
uint32_t o2n_romfs_hash(uint32_t parent, const char *name, size_t len);
/* Bucket count of a hash table for n entries. */
uint32_t o2n_romfs_buckets(uint32_t n);

enum {
    O2N_ROMFS_SPAN_MEM,  /* bytes at mem */
    O2N_ROMFS_SPAN_ZERO, /* padding */
    O2N_ROMFS_SPAN_FILE, /* file_off in files[file] */
};

typedef struct {
    int kind;
    uint64_t len;
    const uint8_t *mem;
    uint32_t file;
    uint64_t file_off;
} O2nRomfsSpan;

/* The first piece of [off, off + len) (len > 0): what it is and how long.
   False if off is at or past the end of the image. Safe on game threads. */
bool o2n_romfs_span(const O2nRomfsImage *img, uint64_t off, uint64_t len, O2nRomfsSpan *s);

/* Files of 4 GiB or more, which FAT32 cannot store, lie on the card in
   parts: a folder <name>.o2n-parts holding the files 0, 1, ... in order, each
   below 4 GiB (scripts/sdftp.py writes them 0xFFFF0000 bytes long, the last
   one shorter). The game sees one file <name> of their summed size. */
#define O2N_ROMFS_PARTS_SUFFIX ".o2n-parts"
#define O2N_ROMFS_PART_MAX 64u

#define O2N_ROMFS_IMG_DIR "romfs.o2n-img"
#define O2N_ROMFS_IMG_MANIFEST "manifest.ini"
#define O2N_ROMFS_IMG_FORMAT "o2n-romfs-img-v1"
#define O2N_ROMFS_IMG_FORMAT_V2 "o2n-romfs-img-v2"
#define O2N_ROMFS_DELTA_DIR "romfs.overlay.o2n-img"
#define O2N_ROMFS_DELTA_MANIFEST "overlay-manifest.ini"
#define O2N_ROMFS_IMG_MANIFEST_MAX 4096u
#define O2N_ROMFS_MAX_PARTS O2N_ROMFS_PART_MAX

typedef struct {
    char id[17];
    uint64_t total_size, chunk_size;
    uint32_t chunks;
    uint32_t block_size; /* zero for v1, otherwise independent LZ4 blocks */
    uint64_t table_offset;
    uint64_t chunk_sizes[O2N_ROMFS_MAX_PARTS];
} O2nRomfsImgManifest;

typedef struct {
    uint64_t offset, size;
} O2nRomfsImgTable;

typedef struct {
    uint64_t data_off;
    O2nRomfsImgTable dir_hash, dir_meta, file_hash, file_meta;
} O2nRomfsImgHeader;

/* True on an exact read of size bytes at an absolute image offset. */
typedef bool (*O2nRomfsReadFn)(void *ctx, uint64_t off, void *dst, size_t size);

/* Launcher allocates scratch and verifies the entire table before publication.
   A reader has a single owner at a time. The physical callback spans chunks. */
#define O2N_ROMFS_TABLE_PAGE 4096u
/* One page, a compressed input buffer and a decoded block. */
#define O2N_ROMFS_SCRATCH(block) (O2N_ROMFS_TABLE_PAGE + 2u * (block))
typedef int (*O2nRomfsDecodeFn)(const char *, char *, int, int);
typedef struct {
    O2nRomfsImgManifest manifest;
    O2nRomfsImgHeader header;
    O2nRomfsReadFn physical;
    void *ctx;
    O2nRomfsDecodeFn decode;
    uint8_t *scratch;
    uint64_t page, cached;
} O2nRomfsReader;

bool o2n_romfs_reader_open(O2nRomfsReader *reader, O2nRomfsReadFn physical, void *ctx,
                           O2nRomfsDecodeFn decode);
void o2n_romfs_reader_close(O2nRomfsReader *reader);
/* A v2 slice stays valid until the next read with this scratch buffer. */
const uint8_t *o2n_romfs_block_slice(O2nRomfsReader *r, uint64_t off, size_t *size);
/* Clamp at EOF. SIZE_MAX indicates invalid data or an I/O error. */
size_t o2n_romfs_reader_read(O2nRomfsReader *reader, uint64_t off, void *dst, size_t size);

/* The merged storage has two contiguous file partitions and one in-memory
   header and metadata section. No per-file runtime lookup is required. */
typedef struct {
    O2nRomfsReader *base, *delta;
    uint64_t delta_start, meta_start, size;
    uint8_t header[O2N_ROMFS_PARTITION];
    uint8_t *meta;
} O2nRomfsView;

bool o2n_romfs_delta_matches(const char *text, size_t size, const char *base, const char *id);
bool o2n_romfs_merge(O2nRomfsView *view, O2nRomfsReader *base, O2nRomfsReader *delta);
/* Return a contiguous span. With no source, copy mem or zero-fill if NULL. */
size_t o2n_romfs_view_span(const O2nRomfsView *v, uint64_t off, size_t size,
                           O2nRomfsReader **source, uint64_t *pos, const uint8_t **mem);
bool o2n_romfs_view_read(void *ctx, uint64_t off, void *dst, size_t size);

bool o2n_romfs_img_manifest_parse(const char *text, size_t size, O2nRomfsImgManifest *out);
bool o2n_romfs_img_header_parse(const uint8_t hdr[O2N_ROMFS_HEADER_SIZE], uint64_t total_size,
                               O2nRomfsImgHeader *out);
/* Finds a file by its exact relative path. out_data_off is relative to data_off. */
bool o2n_romfs_img_find(const O2nRomfsImgHeader *hdr, O2nRomfsReadFn read_fn, void *ctx,
                        const char *rel_path, uint64_t *out_data_off, uint64_t *out_size);

/* If name ends in O2N_ROMFS_PARTS_SUFFIX (with something before it), the
   length of the file name it stands for; else 0. */
size_t o2n_romfs_parts_base(const char *name);
/* A part's index from its file name ("0" to "63", no leading zeros), or -1. */
int o2n_romfs_part_index(const char *name);

/* A file in parts: the part that holds byte off of the whole, the offset in
   it and the bytes from there to its end. False at or past the end. Safe on
   game threads. */
bool o2n_romfs_part_at(const uint64_t *sizes, uint32_t n, uint64_t off, uint32_t *part,
                       uint64_t *in_part, uint64_t *left);

/* A packed RomFS: the folder <romfs folder>.o2n-pack holds an index and the
   tree's file data in parts 0, 1, ... (each below 4 GiB, read as one run of
   bytes, as the parts of a big file above). Every file of the tree is a range
   of that data, so a RomFS of tens of thousands of files is a few files on
   the card (tools/host/o2n_romfs_pack.py writes it, scripts/sdftp.py
   push-romfs copies it). The runtime serves it in place of the romfs folder
   when the folder holds an index.
     index, little endian:
       0x00  magic "O2NRPAK1"
       0x08  u32 entry count, u32 part count (1 to O2N_ROMFS_PART_MAX)
       0x10  u64 data size (the parts' sizes added up)
       0x18  u64 size of each part
       then  the entries, each at an 8-byte aligned offset: u64 offset in the
             data, u64 size, u16 flags (O2N_ROMFS_PACK_DIR: an empty
             directory, offset and size 0), u16 path length, the path
             (relative to the romfs folder, '/'-separated, no NUL)
   The index ends with the last entry.

   Holes: ranges of the data that are zero and not stored, such as what is
   left of a movie after its smaller one took its place. An index with some
   has the magic "O2NRPAK2" and, after the part sizes, a u32 count (1 to
   O2N_ROMFS_PACK_HOLES_MAX), a u32 0 and for each hole a u64 offset in the
   data and a u64 length, sorted, apart. The data size and the entries'
   offsets count the holes; the parts hold the data without them. */
#define O2N_ROMFS_PACK_SUFFIX ".o2n-pack"
#define O2N_ROMFS_PACK_INDEX "index"
#define O2N_ROMFS_PACK_MAGIC "O2NRPAK1"
#define O2N_ROMFS_PACK_MAGIC_HOLES "O2NRPAK2"
#define O2N_ROMFS_PACK_HOLES_MAX 16384u
#define O2N_ROMFS_PACK_DIR 1u
#define O2N_ROMFS_PACK_MAX_ENTRIES (1u << 20)

typedef struct {
    uint32_t count, parts;
    uint64_t data_size;
    uint64_t sizes[O2N_ROMFS_PART_MAX];
    size_t next;    /* offset of the next entry */
    uint32_t taken; /* entries read */
    uint32_t holes; /* their count, and where their list is in the index */
    size_t holes_at;
} O2nRomfsPackIndex;

/* A hole, and the length of all those before it. */
typedef struct {
    uint64_t offset, length, before;
} O2nRomfsHole;

typedef struct {
    uint64_t offset, size;
    bool dir;
    const char *path; /* into the index, path_len bytes, not NUL-terminated */
    uint32_t path_len;
} O2nRomfsPackItem;

/* Checks the header of an index of len bytes (magic, counts, part sizes that
   add up to the data size). Returns 0, or -1 with err set. */
int o2n_romfs_pack_open(const uint8_t *d, size_t len, O2nRomfsPackIndex *ix, char *err,
                        size_t errsz);
/* The holes of an index that o2n_romfs_pack_open took, into out[ix->holes]. */
void o2n_romfs_pack_holes(const uint8_t *d, const O2nRomfsPackIndex *ix, O2nRomfsHole *out);
/* Where byte off of the data is, with its holes h[n]: true in a hole, else
   false with *stored its offset in the parts. *left: the bytes from there to
   the hole's end, or to the next hole (UINT64_MAX: none). Safe on game
   threads. */
bool o2n_romfs_hole_at(const O2nRomfsHole *h, uint32_t n, uint64_t off, uint64_t *stored,
                       uint64_t *left);
/* The next entry into *it: 1, 0 after the last (which must end the index),
   or -1 with err set (a range past the data, a bad path, a cut entry). */
int o2n_romfs_pack_next(const uint8_t *d, size_t len, O2nRomfsPackIndex *ix,
                        O2nRomfsPackItem *it, char *err, size_t errsz);

/* RomFS overlay pack: byte ranges of RomFS files served from another file
   instead (movies.pack in the game's folder; tools/host/o2n_movies.py makes
   it with movies re-encoded to a smaller size). A range keeps its file's
   size and offsets, so a file table that lists the file (a RomFS, or an
   archive inside one) stays right.
     0x00  magic "O2NROVL1"
     0x08  u32 count, u32 entry size (O2N_ROVL_ENTRY)
     0x10  count entries, sorted by path, then offset, ranges not
           overlapping:
           +0x000 path relative to the romfs folder, NUL-terminated
           +0x100 u64 the file's size the range was made for
           +0x108 u64 offset in the file
           +0x110 u64 length (> 0)
           +0x118 u64 offset of the bytes in the pack
           +0x120 u64 FNV-1a 64 of the original bytes [offset, offset +
                  min(length, O2N_ROVL_CHECK))
           +0x128 zero up to O2N_ROVL_ENTRY
   The runtime serves a range only when the file's size and the hash of its
   original bytes are the ones the pack was made for. */
#define O2N_ROVL_NAME "movies.pack"
#define O2N_ROVL_MAGIC "O2NROVL1"
#define O2N_ROVL_HEADER 0x10u
#define O2N_ROVL_ENTRY 0x140u
#define O2N_ROVL_PATH 0x100u
#define O2N_ROVL_CHECK 4096u
#define O2N_ROVL_MAX 256u

typedef struct {
    char path[O2N_ROVL_PATH];
    uint64_t file_size, offset, length, data, check;
} O2nRovlEntry;

/* One range as the runtime serves it. */
typedef struct {
    uint32_t entry; /* the file's O2nRomfsEntry index */
    uint64_t offset, length, data;
} O2nRovl;

/* FNV-1a 64 of n bytes, continuing from h (start with O2N_FNV64_INIT). */
#define O2N_FNV64_INIT 0xcbf29ce484222325ull
uint64_t o2n_fnv64(uint64_t h, const void *p, size_t n);

/* The pack's header and entry table (the first n bytes of a pack of
   pack_size bytes) into out[max]. Returns the entry count, or -1 with err
   set (bad magic, entry size, sorting, overlap, a range past the pack). */
int o2n_rovl_parse(const uint8_t *d, size_t n, uint64_t pack_size, O2nRovlEntry *out,
                   uint32_t max, char *err, size_t errsz);

/* The first piece of [off, off + len) (len > 0) of file entry: its length;
   *pack the offset in the pack it comes from and *index its range, or
   *pack = UINT64_MAX when the file's own bytes are read. ov[n] is sorted by
   entry, then offset. Safe on game threads. */
uint64_t o2n_rovl_piece(const O2nRovl *ov, uint32_t n, uint32_t entry, uint64_t off, uint64_t len,
                        uint64_t *pack, uint32_t *index);

/* Whole files of a RomFS replaced ahead of time (pictures.pack in the game's
   folder; tools/host/o2n_pictures.py makes it with menu pictures at the
   console's picture size). Unlike a range of the overlay pack above, a file
   may have another size: it goes into the image's file table, so the pack is
   read before the image is built.
     0x00  magic "O2NRFIL1"
     0x08  u32 count, u32 entry size (O2N_RFIL_ENTRY)
     0x10  count entries, sorted by path, each path once:
           +0x000 path relative to the romfs folder, NUL-terminated
           +0x100 u64 size of the file it replaces
           +0x108 u64 its own size (> 0)
           +0x110 u64 offset of its bytes in the pack
   The files belong together (a table of file sizes and the files it lists),
   so the runtime takes all of them or none: every path must be there with
   the size the pack was made for. */
#define O2N_RFIL_NAME "pictures.pack"
#define O2N_RFIL_MAGIC "O2NRFIL1"
#define O2N_RFIL_HEADER 0x10u
#define O2N_RFIL_ENTRY 0x118u
#define O2N_RFIL_PATH 0x100u
#define O2N_RFIL_MAX 1024u

typedef struct {
    char path[O2N_RFIL_PATH];
    uint64_t old_size, size, data;
} O2nRfilEntry;

/* The pack's header and entry table (the first n bytes of a pack of
   pack_size bytes) into out[max]. Returns the entry count, or -1 with err
   set (bad magic, entry size, sorting, a file past the pack). */
int o2n_rfil_parse(const uint8_t *d, size_t n, uint64_t pack_size, O2nRfilEntry *out, uint32_t max,
                   char *err, size_t errsz);

/* The entry of path in e[n] (as o2n_rfil_parse sorted them), or -1. */
int o2n_rfil_find(const O2nRfilEntry *e, uint32_t n, const char *path);

/* A read of a packed title's own RomFS on game threads (romfs_io.c): the
   request libnx's fsStorageRead sends, IStorage command 0 with (s64 offset,
   u64 size) and one receive buffer (map alias, non-secure allowed), built
   into m (O2N_ROMFS_MSG_SIZE bytes, the thread's message buffer) for the
   domain object `object` (0: a plain session). Its reply carries no data:
   the read is whole or fails. Safe on game threads. */
#define O2N_ROMFS_MSG_SIZE 0x100u
void o2n_romfs_storage_read_msg(uint8_t *m, uint32_t object, uint64_t off, uint64_t addr,
                                uint64_t size);
