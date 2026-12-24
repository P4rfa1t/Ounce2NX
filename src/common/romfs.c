#include "o2n/romfs.h"

#include <stdlib.h>
#include <string.h>

#include "o2n/util.h"

#define DIR_ENTRY 0x18u
#define FILE_ENTRY 0x20u

typedef struct {
    char *path; /* full path, leading '/'; "" for the root */
    uint32_t name_off, name_len;
    uint32_t parent; /* index into the sorted directories */
    uint32_t entry_offset;
    uint32_t child, sibling, file; /* indices, UINT32_MAX = none */
    uint32_t src;
    uint64_t size, data; /* files */
} Node;

#define NONE UINT32_MAX

uint32_t o2n_romfs_hash(uint32_t parent, const char *name, size_t len)
{
    uint32_t h = parent ^ 123456789u;
    for (size_t i = 0; i < len; i++) {
        h = (h >> 5) | (h << 27);
        h ^= (uint32_t)(uint8_t)name[i];
    }
    return h;
}

uint32_t o2n_romfs_buckets(uint32_t n)
{
    if (n < 3) {
        return 3;
    }
    if (n < 19) {
        return n | 1;
    }
    uint32_t c = n;
    while (c % 2 == 0 || c % 3 == 0 || c % 5 == 0 || c % 7 == 0 || c % 11 == 0 || c % 13 == 0 ||
           c % 17 == 0) {
        c++;
    }
    return c;
}

static int by_path(const void *a, const void *b)
{
    return strcmp(((const Node *)a)->path, ((const Node *)b)->path);
}

static uint32_t align4(uint32_t v)
{
    return (v + 3) & ~3u;
}

/* Index of the directory with this full path in the sorted array, or NONE. */
static uint32_t find_dir(const Node *dirs, uint32_t n, const char *path, size_t len)
{
    uint32_t lo = 0, hi = n;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        const char *p = dirs[mid].path;
        int c = strncmp(p, path, len);
        if (c == 0 && p[len] != 0) {
            c = 1;
        }
        if (c == 0) {
            return mid;
        }
        if (c < 0) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return NONE;
}

static char *full_path(const char *rel, size_t len)
{
    char *p = (char *)malloc(len + 2);
    if (p) {
        p[0] = '/';
        memcpy(p + 1, rel, len);
        p[len + 1] = 0;
    }
    return p;
}

static void set_name(Node *n)
{
    const char *slash = strrchr(n->path, '/');
    n->name_off = slash ? (uint32_t)(slash - n->path + 1) : 0;
    n->name_len = (uint32_t)strlen(n->path) - n->name_off;
}

static void free_nodes(Node *v, uint32_t n)
{
    for (uint32_t i = 0; v && i < n; i++) {
        free(v[i].path);
    }
    free(v);
}

void o2n_romfs_free(O2nRomfsImage *img)
{
    free(img->meta);
    free(img->files);
    memset(img, 0, sizeof(*img));
}

int o2n_romfs_build(const O2nRomfsEntry *entries, uint32_t count, O2nRomfsImage *img, char *err,
                    size_t errsz)
{
    memset(img, 0, sizeof(*img));
    /* Upper bounds: every file, and every path component of every entry. */
    uint32_t max_dirs = 1, nf = 0;
    for (uint32_t i = 0; i < count; i++) {
        const char *p = entries[i].path;
        size_t len = strlen(p);
        if (!len || p[0] == '/' || p[len - 1] == '/' || strstr(p, "//") || len + 1 > O2N_ROMFS_PATH_MAX) {
            o2n_snprintf(err, errsz, "bad RomFS path \"%s\"", p);
            return -1;
        }
        for (size_t k = 0; k < len; k++) {
            max_dirs += p[k] == '/';
        }
        max_dirs += entries[i].dir;
        nf += !entries[i].dir;
    }
    Node *dirs = (Node *)calloc(max_dirs, sizeof(Node));
    Node *files = (Node *)calloc(nf ? nf : 1, sizeof(Node));
    if (!dirs || !files) {
        free(dirs);
        free(files);
        o2n_snprintf(err, errsz, "out of memory for %u RomFS entries", count);
        return -1;
    }
    uint32_t nd = 0;
    int rc = -1;
    dirs[nd++].path = full_path("", 0);
    dirs[0].path[0] = 0;
    nf = 0;
    for (uint32_t i = 0; i < count; i++) {
        const char *p = entries[i].path;
        size_t len = strlen(p);
        for (size_t k = 0; k <= len; k++) {
            if ((k < len && p[k] == '/') || (k == len && entries[i].dir)) {
                dirs[nd++].path = full_path(p, k);
                if (!dirs[nd - 1].path) {
                    goto out;
                }
            }
        }
        if (!entries[i].dir) {
            files[nf].path = full_path(p, len);
            if (!files[nf].path) {
                goto out;
            }
            files[nf].src = i;
            files[nf].size = entries[i].size;
            nf++;
        }
    }
    /* Sort, then drop repeated directories. */
    qsort(dirs, nd, sizeof(Node), by_path);
    uint32_t u = 0;
    for (uint32_t i = 0; i < nd; i++) {
        if (u && strcmp(dirs[u - 1].path, dirs[i].path) == 0) {
            free(dirs[i].path);
            continue;
        }
        dirs[u++] = dirs[i];
    }
    nd = u;
    qsort(files, nf, sizeof(Node), by_path);
    for (uint32_t i = 1; i < nf; i++) {
        if (strcmp(files[i - 1].path, files[i].path) == 0) {
            o2n_snprintf(err, errsz, "RomFS path \"%s\" twice", files[i].path);
            goto out;
        }
    }
    for (uint32_t i = 0; i < nf; i++) {
        if (find_dir(dirs, nd, files[i].path, strlen(files[i].path)) != NONE) {
            o2n_snprintf(err, errsz, "RomFS path \"%s\" is a file and a directory", files[i].path);
            goto out;
        }
    }

    /* Names, parents, entry offsets, data offsets. */
    uint32_t dir_table = 0, file_table = 0;
    uint64_t part = 0;
    for (uint32_t i = 0; i < nd; i++) {
        Node *d = &dirs[i];
        set_name(d);
        d->child = d->sibling = d->file = NONE;
        d->parent = i == 0 ? 0 : find_dir(dirs, nd, d->path, d->name_off - 1);
        if (d->parent == NONE) {
            o2n_snprintf(err, errsz, "RomFS directory \"%s\" has no parent", d->path);
            goto out;
        }
        d->entry_offset = dir_table;
        dir_table += DIR_ENTRY + align4(d->name_len);
    }
    for (uint32_t i = 0; i < nf; i++) {
        Node *f = &files[i];
        set_name(f);
        f->sibling = NONE;
        f->parent = find_dir(dirs, nd, f->path, f->name_off - 1);
        if (f->parent == NONE) {
            o2n_snprintf(err, errsz, "RomFS file \"%s\" has no parent", f->path);
            goto out;
        }
        f->entry_offset = file_table;
        file_table += FILE_ENTRY + align4(f->name_len);
        part = (part + 15) & ~(uint64_t)15;
        f->data = part;
        part += f->size;
    }
    /* Children in path order: link from the back. */
    for (uint32_t i = nf; i-- > 0;) {
        files[i].sibling = dirs[files[i].parent].file;
        dirs[files[i].parent].file = i;
    }
    for (uint32_t i = nd; i-- > 1;) {
        dirs[i].sibling = dirs[dirs[i].parent].child;
        dirs[dirs[i].parent].child = i;
    }

    uint32_t dbk = o2n_romfs_buckets(nd), fbk = o2n_romfs_buckets(nf);
    uint64_t dir_hash_ofs = (O2N_ROMFS_PARTITION + part + 3) & ~(uint64_t)3;
    uint64_t meta_size = (uint64_t)dbk * 4 + dir_table + (uint64_t)fbk * 4 + file_table;
    if (meta_size > UINT32_MAX) {
        o2n_snprintf(err, errsz, "RomFS metadata too large");
        goto out;
    }
    img->meta = (uint8_t *)malloc(meta_size);
    img->files = (O2nRomfsFile *)calloc(nf ? nf : 1, sizeof(O2nRomfsFile));
    if (!img->meta || !img->files) {
        o2n_snprintf(err, errsz, "out of memory for RomFS metadata (%lu bytes)",
                     (unsigned long)meta_size);
        goto out;
    }
    uint8_t *dh = img->meta, *dt = dh + dbk * 4, *fh = dt + dir_table, *ft = fh + fbk * 4;
    memset(dh, 0xFF, dbk * 4);
    memset(fh, 0xFF, fbk * 4);
    memset(dt, 0, dir_table);
    memset(ft, 0, file_table);
    for (uint32_t i = 0; i < nf; i++) {
        const Node *f = &files[i];
        uint8_t *e = ft + f->entry_offset;
        uint32_t parent = dirs[f->parent].entry_offset;
        uint32_t b = o2n_romfs_hash(parent, f->path + f->name_off, f->name_len) % fbk;
        o2n_wr32(e, parent);
        o2n_wr32(e + 4, f->sibling == NONE ? O2N_ROMFS_EMPTY : files[f->sibling].entry_offset);
        o2n_wr64(e + 8, f->data);
        o2n_wr64(e + 16, f->size);
        o2n_wr32(e + 24, o2n_rd32(fh + b * 4));
        o2n_wr32(fh + b * 4, f->entry_offset);
        o2n_wr32(e + 28, f->name_len);
        memcpy(e + FILE_ENTRY, f->path + f->name_off, f->name_len);
        img->files[i].offset = O2N_ROMFS_PARTITION + f->data;
        img->files[i].size = f->size;
        img->files[i].entry = f->src;
    }
    for (uint32_t i = 0; i < nd; i++) {
        const Node *d = &dirs[i];
        uint8_t *e = dt + d->entry_offset;
        uint32_t parent = dirs[d->parent].entry_offset;
        uint32_t b = o2n_romfs_hash(parent, d->path + d->name_off, d->name_len) % dbk;
        o2n_wr32(e, parent);
        o2n_wr32(e + 4, d->sibling == NONE ? O2N_ROMFS_EMPTY : dirs[d->sibling].entry_offset);
        o2n_wr32(e + 8, d->child == NONE ? O2N_ROMFS_EMPTY : dirs[d->child].entry_offset);
        o2n_wr32(e + 12, d->file == NONE ? O2N_ROMFS_EMPTY : files[d->file].entry_offset);
        o2n_wr32(e + 16, o2n_rd32(dh + b * 4));
        o2n_wr32(dh + b * 4, d->entry_offset);
        o2n_wr32(e + 20, d->name_len);
        memcpy(e + DIR_ENTRY, d->path + d->name_off, d->name_len);
    }
    uint8_t *h = img->header;
    memset(h, 0, sizeof(img->header));
    o2n_wr64(h + 0x00, O2N_ROMFS_HEADER_SIZE);
    o2n_wr64(h + 0x08, dir_hash_ofs);
    o2n_wr64(h + 0x10, (uint64_t)dbk * 4);
    o2n_wr64(h + 0x18, dir_hash_ofs + dbk * 4);
    o2n_wr64(h + 0x20, dir_table);
    o2n_wr64(h + 0x28, dir_hash_ofs + dbk * 4 + dir_table);
    o2n_wr64(h + 0x30, (uint64_t)fbk * 4);
    o2n_wr64(h + 0x38, dir_hash_ofs + dbk * 4 + dir_table + fbk * 4);
    o2n_wr64(h + 0x40, file_table);
    o2n_wr64(h + 0x48, O2N_ROMFS_PARTITION);
    img->meta_offset = dir_hash_ofs;
    img->meta_size = (uint32_t)meta_size;
    img->file_count = nf;
    img->dir_count = nd;
    img->data_end = O2N_ROMFS_PARTITION + part;
    img->size = dir_hash_ofs + meta_size;
    rc = 0;
out:
    if (rc != 0) {
        if (!err[0]) {
            o2n_snprintf(err, errsz, "out of memory building the RomFS");
        }
        o2n_romfs_free(img);
    }
    free_nodes(dirs, nd);
    free_nodes(files, nf);
    return rc;
}

bool o2n_romfs_span(const O2nRomfsImage *img, uint64_t off, uint64_t len, O2nRomfsSpan *s)
{
    if (off >= img->size || len == 0) {
        return false;
    }
    o2n_memset(s, 0, sizeof(*s));
    uint64_t end;
    if (off < O2N_ROMFS_HEADER_SIZE) {
        s->kind = O2N_ROMFS_SPAN_MEM;
        s->mem = img->header + off;
        end = O2N_ROMFS_HEADER_SIZE;
    } else if (off < O2N_ROMFS_PARTITION) {
        s->kind = O2N_ROMFS_SPAN_ZERO;
        end = O2N_ROMFS_PARTITION;
    } else if (off < img->data_end) {
        /* The last file that starts at or before off. */
        uint32_t lo = 0, hi = img->file_count;
        while (lo < hi) {
            uint32_t mid = lo + (hi - lo) / 2;
            if (img->files[mid].offset <= off) {
                lo = mid + 1;
            } else {
                hi = mid;
            }
        }
        const O2nRomfsFile *f = lo ? &img->files[lo - 1] : NULL;
        if (f && off < f->offset + f->size) {
            s->kind = O2N_ROMFS_SPAN_FILE;
            s->file = lo - 1;
            s->file_off = off - f->offset;
            end = f->offset + f->size;
        } else {
            s->kind = O2N_ROMFS_SPAN_ZERO;
            end = lo < img->file_count ? img->files[lo].offset : img->data_end;
        }
    } else if (off < img->meta_offset) {
        s->kind = O2N_ROMFS_SPAN_ZERO;
        end = img->meta_offset;
    } else {
        s->kind = O2N_ROMFS_SPAN_MEM;
        s->mem = img->meta + (off - img->meta_offset);
        end = img->size;
    }
    s->len = end - off < len ? end - off : len;
    return true;
}

size_t o2n_romfs_parts_base(const char *name)
{
    size_t n = o2n_strlen(name), s = sizeof(O2N_ROMFS_PARTS_SUFFIX) - 1;
    return n > s && o2n_strcmp(name + n - s, O2N_ROMFS_PARTS_SUFFIX) == 0 ? n - s : 0;
}

int o2n_romfs_part_index(const char *name)
{
    int v = 0;
    size_t n = o2n_strlen(name);
    if (n == 0 || n > 2 || (n == 2 && name[0] == '0')) {
        return -1;
    }
    for (size_t i = 0; i < n; i++) {
        if (name[i] < '0' || name[i] > '9') {
            return -1;
        }
        v = v * 10 + (name[i] - '0');
    }
    return v < (int)O2N_ROMFS_PART_MAX ? v : -1;
}

bool o2n_romfs_part_at(const uint64_t *sizes, uint32_t n, uint64_t off, uint32_t *part,
                       uint64_t *in_part, uint64_t *left)
{
    for (uint32_t k = 0; k < n; k++) {
        if (off < sizes[k]) {
            *part = k;
            *in_part = off;
            *left = sizes[k] - off;
            return true;
        }
        off -= sizes[k];
    }
    return false;
}

static bool manifest_space(char c)
{
    return c == ' ' || c == '\t' || c == '\r';
}

static bool manifest_key(const char *p, size_t n, const char *key)
{
    return n == o2n_strlen(key) && o2n_memcmp(p, key, n) == 0;
}

static bool manifest_uint(const char *p, const char *end, uint64_t *out)
{
    if (p == end) {
        return false;
    }
    uint64_t n = 0;
    for (; p != end; p++) {
        uint32_t digit = (uint32_t)(*p - '0');
        if (digit > 9 || n > (UINT64_MAX - digit) / 10) {
            return false;
        }
        n = n * 10 + digit;
    }
    *out = n;
    return true;
}

bool o2n_romfs_img_manifest_parse(const char *text, size_t size, O2nRomfsImgManifest *out)
{
    if (size > O2N_ROMFS_IMG_MANIFEST_MAX) {
        return false;
    }
    enum { FORMAT = 1, ID = 2, TOTAL = 4, CHUNK_SIZE = 8, CHUNKS = 16, REQUIRED = 31 };
    enum { COMPRESSION = 32, BLOCK = 64, TABLE = 128 };
    bool v2 = false;
    unsigned seen = 0;
    O2nRomfsImgManifest m;
    o2n_memset(&m, 0, sizeof(m));
    const char *end = text + size;
    while (text != end) {
        const char *p = text;
        while (text != end && *text != '\n') {
            text++;
        }
        const char *line = text;
        text += text != end;
        while (p != line && manifest_space(*p)) {
            p++;
        }
        while (p != line && manifest_space(line[-1])) {
            line--;
        }
        if (p == line) {
            continue;
        }
        const char *val = p;
        while (val != line && *val != '=') {
            val++;
        }
        if (val == line) {
            return false;
        }
        const char *key = val++;
        while (key != p && manifest_space(key[-1])) {
            key--;
        }
        while (val != line && manifest_space(*val)) {
            val++;
        }
        size_t n = (size_t)(key - p);
        unsigned field = 0;
        uint64_t number;
        if (manifest_key(p, n, "format")) {
            field = FORMAT;
            v2 = manifest_key(val, line - val, O2N_ROMFS_IMG_FORMAT_V2);
            if (!v2 && !manifest_key(val, line - val, O2N_ROMFS_IMG_FORMAT)) {
                return false;
            }
        } else if (manifest_key(p, n, "id")) {
            field = ID;
            if (line - val != 16) {
                return false;
            }
            for (size_t i = 0; i < 16; i++) {
                char c = val[i];
                if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) {
                    return false;
                }
                m.id[i] = c;
            }
        } else if (manifest_key(p, n, "compression")) {
            field = COMPRESSION;
            if (!manifest_key(val, line - val, "lz4")) {
                return false;
            }
        } else if (!manifest_uint(val, line, &number) || !number) {
            return false;
        } else if (manifest_key(p, n, "block_size") && number >= 4096 &&
                   number <= (4u << 20) && !(number & (number - 1))) {
            field = BLOCK;
            m.block_size = (uint32_t)number;
        } else if (manifest_key(p, n, "table_offset")) {
            field = TABLE;
            m.table_offset = number;
        } else if (manifest_key(p, n, "total_size")) {
            field = TOTAL;
            m.total_size = number;
        } else if (manifest_key(p, n, "chunk_size") && number <= UINT32_MAX) {
            field = CHUNK_SIZE;
            m.chunk_size = number;
        } else if (manifest_key(p, n, "chunks") && number <= O2N_ROMFS_MAX_PARTS) {
            field = CHUNKS;
            m.chunks = (uint32_t)number;
        } else if (n > 6 && (n == 7 || p[6] != '0') && o2n_memcmp(p, "chunk_", 6) == 0) {
            uint64_t i;
            if (!manifest_uint(p + 6, key, &i) || i >= O2N_ROMFS_MAX_PARTS || m.chunk_sizes[i]) {
                return false;
            }
            m.chunk_sizes[i] = number;
        } else {
            return false;
        }
        if (seen & field) {
            return false;
        }
        seen |= field;
    }
    if (seen != (v2 ? REQUIRED | COMPRESSION | BLOCK | TABLE : REQUIRED)) {
        return false;
    }
    uint64_t left = m.total_size;
    if (v2) {
        uint64_t count = 1 + (m.total_size - 1) / m.block_size;
        if (m.table_offset > m.total_size || count > (UINT64_MAX - m.table_offset) / 16) {
            return false;
        }
        left = m.table_offset + 16 * count;
    }
    for (uint32_t i = 0; i < O2N_ROMFS_MAX_PARTS; i++) {
        uint64_t n = m.chunk_sizes[i];
        if ((i < m.chunks) != (n != 0) || n > m.chunk_size || n > left) {
            return false;
        }
        left -= n;
    }
    if (left) {
        return false;
    }
    o2n_memcpy(out, &m, sizeof(m));
    return true;
}

bool o2n_romfs_img_header_parse(const uint8_t hdr[O2N_ROMFS_HEADER_SIZE], uint64_t total_size,
                               O2nRomfsImgHeader *out)
{
    if (o2n_rd64(hdr) != O2N_ROMFS_HEADER_SIZE || o2n_rd64(hdr + 0x48) != O2N_ROMFS_PARTITION) {
        return false;
    }
    O2nRomfsImgHeader h;
    h.data_off = O2N_ROMFS_PARTITION;
    O2nRomfsImgTable *const tables[] = {&h.dir_hash, &h.dir_meta, &h.file_hash, &h.file_meta};
    uint64_t end = h.data_off;
    for (size_t i = 0; i < O2N_ARRAY_SIZE(tables); i++) {
        O2nRomfsImgTable *t = tables[i];
        t->offset = o2n_rd64(hdr + 8 + i * 16);
        t->size = o2n_rd64(hdr + 16 + i * 16);
        if (((t->offset | t->size) & 3) || t->offset < end || t->offset > total_size ||
            t->size > total_size - t->offset || t->size > UINT32_MAX) {
            return false;
        }
        end = t->offset + t->size;
    }
    if (!h.dir_hash.size || !h.file_hash.size || h.dir_meta.size < DIR_ENTRY) {
        return false;
    }
    o2n_memcpy(out, &h, sizeof(h));
    return true;
}

enum { TABLE_PAGE = O2N_ROMFS_TABLE_PAGE, RECORD_BYTES = 16 };

static const uint8_t *block_record(O2nRomfsReader *r, uint64_t i)
{
    const O2nRomfsImgManifest *m = &r->manifest;
    uint64_t count = 1 + (m->total_size - 1) / m->block_size;
    uint64_t page = O2N_ALIGN_DOWN(i * RECORD_BYTES, TABLE_PAGE);
    if (r->page != page) {
        uint64_t left = count * RECORD_BYTES - page;
        r->page = UINT64_MAX;
        if (!r->physical(r->ctx, m->table_offset + page, r->scratch,
                         left < TABLE_PAGE ? (size_t)left : TABLE_PAGE)) {
            return NULL;
        }
        r->page = page;
    }
    const uint8_t *rec = r->scratch + (i * RECORD_BYTES - page);
    uint64_t off = o2n_rd64(rec), remaining = m->total_size - i * m->block_size;
    uint32_t stored = o2n_rd32(rec + 8), raw = o2n_rd32(rec + 12);
    if (raw != (remaining < m->block_size ? remaining : m->block_size) ||
        !stored || (stored != raw && (raw <= 64 || stored >= raw - 64)) ||
        off > m->table_offset || stored > m->table_offset - off) {
        return NULL;
    }
    return rec;
}

const uint8_t *o2n_romfs_block_slice(O2nRomfsReader *r, uint64_t off, size_t *size)
{
    uint32_t block = r->manifest.block_size;
    if (!block || off >= r->manifest.total_size) {
        return NULL;
    }
    uint64_t index = off / block;
    uint32_t skip = off % block;
    uint8_t *input = r->scratch + TABLE_PAGE, *output = input + block;
    if (index != r->cached) {
        const uint8_t *rec = block_record(r, index);
        if (!rec) {
            return NULL;
        }
        uint32_t stored = o2n_rd32(rec + 8), raw = o2n_rd32(rec + 12);
        r->cached = UINT64_MAX;
        if (!r->physical(r->ctx, o2n_rd64(rec), stored == raw ? output : input, stored) ||
            (stored != raw && r->decode((const char *)input, (char *)output,
                                        (int)stored, (int)raw) != (int)raw)) {
            return NULL;
        }
        r->cached = index;
    }
    uint64_t left = r->manifest.total_size - off;
    if (*size > left) {
        *size = (size_t)left;
    }
    if (*size > block - skip) {
        *size = block - skip;
    }
    return output + skip;
}

size_t o2n_romfs_reader_read(O2nRomfsReader *r, uint64_t off, void *dst, size_t size)
{
    const O2nRomfsImgManifest *m = &r->manifest;
    if (off >= m->total_size || !size) {
        return 0;
    }
    if (size > m->total_size - off) {
        size = (size_t)(m->total_size - off);
    }
    uint32_t block = m->block_size;
    if (!block) {
        return r->physical(r->ctx, off, dst, size) ? size : SIZE_MAX;
    }
    size_t done = 0;
    while (done < size) {
        size_t n = size - done;
        const uint8_t *slice = o2n_romfs_block_slice(r, off, &n);
        if (!slice) {
            return SIZE_MAX;
        }
        o2n_memcpy((uint8_t *)dst + done, slice, n);
        done += n;
        off += n;
    }
    return done;
}

void o2n_romfs_reader_close(O2nRomfsReader *r)
{
    free(r->scratch);
    r->scratch = NULL;
}

bool o2n_romfs_reader_open(O2nRomfsReader *r, O2nRomfsReadFn physical, void *ctx,
                           O2nRomfsDecodeFn decode)
{
    const O2nRomfsImgManifest *m = &r->manifest;
    r->physical = physical;
    r->ctx = ctx;
    r->decode = decode;
    r->cached = r->page = UINT64_MAX;
    r->scratch = NULL;
    if (m->block_size) {
        if (!decode || !(r->scratch = malloc(O2N_ROMFS_SCRATCH(m->block_size)))) {
            return false;
        }
        uint64_t pos = 0, count = 1 + (m->total_size - 1) / m->block_size;
        for (uint64_t i = 0; i < count; ++i) {
            const uint8_t *rec = block_record(r, i);
            if (!rec || o2n_rd64(rec) != pos) {
                goto fail;
            }
            pos += o2n_rd32(rec + 8);
        }
        if (pos != m->table_offset) {
            goto fail;
        }
    }
    uint8_t hdr[O2N_ROMFS_HEADER_SIZE];
    if (o2n_romfs_reader_read(r, 0, hdr, sizeof(hdr)) == sizeof(hdr) &&
        o2n_romfs_img_header_parse(hdr, m->total_size, &r->header)) {
        return true;
    }
fail:
    o2n_romfs_reader_close(r);
    return false;
}

bool o2n_romfs_delta_matches(const char *text, size_t size, const char *base, const char *id)
{
    /* Both IDs have already passed the image manifest's lowercase hex check. */
    const char *parts[] = {"format = o2n-romfs-overlay-v1\nbase_id = ", base,
                           "\nid = ", id, "\nimage = " O2N_ROMFS_DELTA_DIR "\n"};
    for (size_t i = 0; i < O2N_ARRAY_SIZE(parts); i++) {
        size_t len = strlen(parts[i]);
        if (size < len || memcmp(text, parts[i], len)) {
            return false;
        }
        text += len;
        size -= len;
    }
    return !size;
}

/* Rebuild both indices and sibling chains at boot. The packer places parents
   before children, even when a locality log reorders the file table. Load
   each input directly into unused output space and compact duplicates there. */
typedef struct {
    uint8_t *hash, *entries;
    uint32_t buckets, used;
} MergeTable;

static uint8_t *merge_entry(MergeTable *t, uint32_t fixed, uint32_t parent,
                            const uint8_t *name, uint32_t len, uint32_t *bucket)
{
    *bucket = o2n_romfs_hash(parent, (const char *)name, len) % t->buckets;
    uint32_t at = o2n_rd32(t->hash + 4 * *bucket);
    while (at != NONE) {
        uint8_t *e = t->entries + at;
        if (o2n_rd32(e) == parent && o2n_rd32(e + fixed - 4) == len &&
            !memcmp(e + fixed, name, len)) {
            return e;
        }
        at = o2n_rd32(e + fixed - 8);
    }
    return NULL;
}

static bool merge_table(MergeTable tables[2], O2nRomfsReader *r, bool file,
                        uint32_t *parents, uint64_t shift)
{
    O2nRomfsImgHeader *h = &r->header;
    O2nRomfsImgTable src = file ? h->file_meta : h->dir_meta;
    MergeTable *t = &tables[file];
    uint32_t fixed = file ? FILE_ENTRY : DIR_ENTRY;
    uint8_t *input = t->entries + t->used;
    if (o2n_romfs_reader_read(r, src.offset, input, src.size) != src.size) {
        return false;
    }
    for (uint32_t pos = 0; pos < src.size;) {
        if (src.size - pos < fixed) {
            return false;
        }
        uint8_t *e = input + pos;
        uint32_t len = o2n_rd32(e + fixed - 4), parent = o2n_rd32(e);
        bool root = !file && !pos;
        if (len >= O2N_ROMFS_PATH_MAX || align4(len) > src.size - pos - fixed ||
            (root ? len || parent : !len) || (parent & 3) || parent >= h->dir_meta.size ||
            (!root && parents[parent / 4] == NONE) ||
            memchr(e + fixed, '/', len) || memchr(e + fixed, 0, len)) {
            return false;
        }
        parent = root ? 0 : parents[parent / 4];
        uint32_t bytes = fixed + align4(len), bucket;
        uint8_t *match = merge_entry(t, fixed, parent, e + fixed, len, &bucket);
        uint64_t data = 0, size = 0;
        if (file) {
            uint64_t limit = h->dir_hash.offset - h->data_off;
            data = o2n_rd64(e + 8);
            size = o2n_rd64(e + 16);
            if ((data & 15) || data > limit || size > limit - data) {
                return false;
            }
        }
        if (!match) {
            match = t->entries + t->used;
            memmove(match, e, bytes);
            o2n_wr32(match, parent);
            o2n_wr32(match + fixed - 8, o2n_rd32(t->hash + 4 * bucket));
            o2n_wr32(t->hash + 4 * bucket, t->used);
            if (!file) {
                memset(match + 4, 0xff, 12);
            }
            if (!root) {
                uint8_t *head = tables[0].entries + parent + (file ? 12 : 8);
                o2n_wr32(match + 4, o2n_rd32(head));
                o2n_wr32(head, t->used);
            }
            t->used += bytes;
        }
        if (file) {
            o2n_wr64(match + 8, shift + data);
            o2n_wr64(match + 16, size);
        } else {
            parents[pos / 4] = (uint32_t)(match - t->entries);
        }
        pos += bytes;
    }
    return true;
}

bool o2n_romfs_merge(O2nRomfsView *view, O2nRomfsReader *base, O2nRomfsReader *delta)
{
    O2nRomfsImgHeader *a = &base->header, *b = &delta->header;
    uint64_t start = O2N_ALIGN_UP(a->dir_hash.offset, 16);
    uint64_t length = b->dir_hash.offset - b->data_off;
    if (start < a->dir_hash.offset || length > UINT64_MAX - start) {
        return false;
    }
    uint64_t meta = start + length;
    uint64_t sizes[] = {a->dir_hash.size + b->dir_hash.size, a->dir_meta.size + b->dir_meta.size,
                        a->file_hash.size + b->file_hash.size, a->file_meta.size + b->file_meta.size};
    uint64_t cap = sizes[0] + sizes[1] + sizes[2] + sizes[3];
    if (cap > UINT32_MAX || meta > UINT64_MAX - cap) {
        return false;
    }
    uint8_t *buf = malloc((size_t)cap);
    if (!buf) {
        return false;
    }
    MergeTable tables[2] = {
        {buf, buf + sizes[0], (uint32_t)(sizes[0] / 4), 0},
        {buf + sizes[0] + sizes[1], buf + sizes[0] + sizes[1] + sizes[2],
         (uint32_t)(sizes[2] / 4), 0},
    };
    memset(tables[0].hash, 0xff, sizes[0]);
    memset(tables[1].hash, 0xff, sizes[2]);
    for (unsigned layer = 0; layer < 2; layer++) {
        O2nRomfsReader *r = layer ? delta : base;
        size_t bytes = r->header.dir_meta.size;
        uint32_t *parents = malloc(bytes);
        if (parents) {
            memset(parents, 0xff, bytes);
        }
        bool ok = parents && merge_table(tables, r, false, parents, 0) &&
                  merge_table(tables, r, true, parents, layer ? start - b->data_off : 0);
        free(parents);
        if (!ok) {
            free(buf);
            return false;
        }
    }
    sizes[1] = tables[0].used;
    sizes[3] = tables[1].used;
    memmove(buf + sizes[0] + sizes[1], tables[1].hash, sizes[2] + sizes[3]);
    *view = (O2nRomfsView){.base = base, .delta = delta, .delta_start = start,
                           .meta_start = meta, .size = meta, .meta = buf};
    o2n_wr64(view->header, O2N_ROMFS_HEADER_SIZE);
    for (unsigned i = 0; i < 4; i++) {
        o2n_wr64(view->header + 8 + 16 * i, view->size);
        o2n_wr64(view->header + 16 + 16 * i, sizes[i]);
        view->size += sizes[i];
    }
    o2n_wr64(view->header + 72, O2N_ROMFS_PARTITION);
    return true;
}

size_t o2n_romfs_view_span(const O2nRomfsView *v, uint64_t off, size_t size,
                           O2nRomfsReader **source, uint64_t *pos, const uint8_t **mem)
{
    *mem = NULL;
    *source = NULL;
    *pos = off;
    uint64_t end = v->size;
    if (off >= end) {
        return 0;
    }
    if (!v->delta) {
        *source = v->base;
    } else if (off < O2N_ROMFS_PARTITION) {
        *mem = v->header + off;
        end = O2N_ROMFS_PARTITION;
    } else if (off < v->base->header.dir_hash.offset) {
        *source = v->base;
        end = v->base->header.dir_hash.offset;
    } else if (off < v->delta_start) {
        end = v->delta_start;
    } else if (off < v->meta_start) {
        *source = v->delta;
        *pos = off - v->delta_start + O2N_ROMFS_PARTITION;
        end = v->meta_start;
    } else {
        *mem = v->meta + (off - v->meta_start);
    }
    return end - off < size ? (size_t)(end - off) : size;
}

bool o2n_romfs_view_read(void *ctx, uint64_t off, void *dst, size_t size)
{
    O2nRomfsView *v = ctx;
    if (off > v->size || size > v->size - off) {
        return false;
    }
    uint8_t *out = dst;
    while (size) {
        O2nRomfsReader *source;
        uint64_t pos;
        const uint8_t *mem;
        size_t n = o2n_romfs_view_span(v, off, size, &source, &pos, &mem);
        if (source) {
            if (o2n_romfs_reader_read(source, pos, out, n) != n) {
                return false;
            }
        } else if (mem) {
            o2n_memcpy(out, mem, n);
        } else {
            o2n_memset(out, 0, n);
        }
        off += n;
        out += n;
        size -= n;
    }
    return true;
}

/* Search one chain. Read names only for entries with a matching parent and length. */
static bool img_find_name(const O2nRomfsImgTable *hash, const O2nRomfsImgTable *meta, bool file,
                          O2nRomfsReadFn read_fn, void *ctx, uint32_t parent,
                          const char *name, size_t len, uint32_t *entry, uint8_t *record)
{
    uint32_t fixed = file ? FILE_ENTRY : DIR_ENTRY;
    uint64_t bucket = o2n_romfs_hash(parent, name, len) % (hash->size / 4);
    uint8_t head[4];
    if (!read_fn(ctx, hash->offset + bucket * 4, head, sizeof(head))) {
        return false;
    }
    uint32_t off = o2n_rd32(head);
    /* Even a corrupt chain with a cycle can only consume bounded boot I/O. */
    uint64_t limit = meta->size / fixed;
    for (uint64_t i = 0; off != NONE && i < limit && i < 4096; i++) {
        if ((off & 3) || off > meta->size || fixed > meta->size - off ||
            !read_fn(ctx, meta->offset + off, record, fixed)) {
            return false;
        }
        uint32_t name_len = o2n_rd32(record + fixed - 4);
        if (O2N_ALIGN_UP((uint64_t)name_len, 4) > meta->size - off - fixed) {
            return false;
        }
        if (name_len == len && o2n_rd32(record) == parent) {
            uint8_t stored[O2N_ROMFS_PATH_MAX];
            if (!read_fn(ctx, meta->offset + off + fixed, stored, len)) {
                return false;
            }
            if (o2n_memcmp(stored, name, len) == 0) {
                *entry = off;
                return true;
            }
        }
        uint32_t next = o2n_rd32(record + fixed - 8);
        if (next == off) {
            return false;
        }
        off = next;
    }
    return false;
}

bool o2n_romfs_img_find(const O2nRomfsImgHeader *hdr, O2nRomfsReadFn read_fn, void *ctx,
                        const char *rel_path, uint64_t *out_data_off, uint64_t *out_size)
{
    size_t len = o2n_strnlen(rel_path, O2N_ROMFS_PATH_MAX);
    if (!len || len == O2N_ROMFS_PATH_MAX) {
        return false;
    }
    uint32_t parent = 0;
    const char *end = rel_path + len;
    const char *p = rel_path;
    for (;;) {
        const char *name = p;
        while (p != end && *p != '/') {
            p++;
        }
        size_t n = (size_t)(p - name);
        if (!n || (name[0] == '.' && (n == 1 || (n == 2 && name[1] == '.')))) {
            return false;
        }
        bool file = p == end;
        uint8_t record[FILE_ENTRY];
        if (!img_find_name(file ? &hdr->file_hash : &hdr->dir_hash,
                           file ? &hdr->file_meta : &hdr->dir_meta,
                           file, read_fn, ctx, parent, name, n, &parent, record)) {
            return false;
        }
        if (file) {
            uint64_t off = o2n_rd64(record + 8), size = o2n_rd64(record + 16);
            uint64_t partition = hdr->dir_hash.offset - hdr->data_off;
            if ((off & 15) || off > partition || size > partition - off) {
                return false;
            }
            *out_data_off = off;
            *out_size = size;
            return true;
        }
        p++;
    }
}

uint64_t o2n_fnv64(uint64_t h, const void *p, size_t n)
{
    const uint8_t *b = (const uint8_t *)p;
    for (size_t i = 0; i < n; i++) {
        h = (h ^ b[i]) * 0x100000001b3ull;
    }
    return h;
}

/* A path of a packed RomFS: relative, no empty, "." or ".." component. */
static bool pack_path_ok(const char *p, uint32_t n)
{
    if (n == 0 || n >= O2N_ROMFS_PATH_MAX) {
        return false;
    }
    uint32_t start = 0;
    for (uint32_t i = 0; i <= n; i++) {
        if (i < n && p[i] == 0) {
            return false;
        }
        if (i == n || p[i] == '/') {
            uint32_t len = i - start;
            if (len == 0 || (len == 1 && p[start] == '.') ||
                (len == 2 && p[start] == '.' && p[start + 1] == '.')) {
                return false;
            }
            start = i + 1;
        }
    }
    return true;
}

int o2n_romfs_pack_open(const uint8_t *d, size_t len, O2nRomfsPackIndex *ix, char *err,
                        size_t errsz)
{
    o2n_memset(ix, 0, sizeof(*ix));
    const bool holes = len >= 0x18 && o2n_memcmp(d, O2N_ROMFS_PACK_MAGIC_HOLES, 8) == 0;
    if (len < 0x18 || (!holes && o2n_memcmp(d, O2N_ROMFS_PACK_MAGIC, 8) != 0)) {
        o2n_snprintf(err, errsz, "not a packed RomFS index (magic)");
        return -1;
    }
    ix->count = o2n_rd32(d + 8);
    ix->parts = o2n_rd32(d + 12);
    ix->data_size = o2n_rd64(d + 16);
    if (ix->count > O2N_ROMFS_PACK_MAX_ENTRIES) {
        o2n_snprintf(err, errsz, "%u entries, more than %u", ix->count,
                     O2N_ROMFS_PACK_MAX_ENTRIES);
        return -1;
    }
    if (ix->parts == 0 || ix->parts > O2N_ROMFS_PART_MAX || len < 0x18 + 8ull * ix->parts) {
        o2n_snprintf(err, errsz, "%u data parts (1 to %u)", ix->parts, O2N_ROMFS_PART_MAX);
        return -1;
    }
    uint64_t sum = 0;
    for (uint32_t k = 0; k < ix->parts; k++) {
        ix->sizes[k] = o2n_rd64(d + 0x18 + 8 * k);
        if (ix->sizes[k] == 0 || ix->sizes[k] >= (1ull << 32) || sum + ix->sizes[k] < sum) {
            o2n_snprintf(err, errsz, "data part %u of 0x%lx bytes (1 byte to below 4 GiB)", k,
                         (unsigned long)ix->sizes[k]);
            return -1;
        }
        sum += ix->sizes[k];
    }
    ix->next = 0x18 + 8 * (size_t)ix->parts;
    if (holes) {
        ix->holes = len >= ix->next + 8 ? o2n_rd32(d + ix->next) : 0;
        ix->holes_at = ix->next + 8;
        if (ix->holes == 0 || ix->holes > O2N_ROMFS_PACK_HOLES_MAX ||
            len < ix->holes_at + 16ull * ix->holes) {
            o2n_snprintf(err, errsz, "%u holes (1 to %u)", ix->holes, O2N_ROMFS_PACK_HOLES_MAX);
            return -1;
        }
        uint64_t end = 0;
        for (uint32_t k = 0; k < ix->holes; k++) {
            const uint8_t *h = d + ix->holes_at + 16 * (size_t)k;
            uint64_t off = o2n_rd64(h), n = o2n_rd64(h + 8);
            if ((k && off <= end) || n == 0 || off > ix->data_size || n > ix->data_size - off) {
                o2n_snprintf(err, errsz, "hole %u at 0x%lx (0x%lx bytes) is out of place", k,
                             (unsigned long)off, (unsigned long)n);
                return -1;
            }
            end = off + n;
            sum += n;
        }
        ix->next = ix->holes_at + 16 * (size_t)ix->holes;
    }
    if (sum != ix->data_size) {
        o2n_snprintf(err, errsz, "the data parts add up to 0x%lx bytes, the index says 0x%lx",
                     (unsigned long)sum, (unsigned long)ix->data_size);
        return -1;
    }
    return 0;
}

void o2n_romfs_pack_holes(const uint8_t *d, const O2nRomfsPackIndex *ix, O2nRomfsHole *out)
{
    uint64_t before = 0;
    for (uint32_t k = 0; k < ix->holes; k++) {
        const uint8_t *h = d + ix->holes_at + 16 * (size_t)k;
        out[k] = (O2nRomfsHole){.offset = o2n_rd64(h), .length = o2n_rd64(h + 8), .before = before};
        before += out[k].length;
    }
}

bool o2n_romfs_hole_at(const O2nRomfsHole *h, uint32_t n, uint64_t off, uint64_t *stored,
                       uint64_t *left)
{
    uint32_t lo = 0, hi = n; /* the first hole that starts after off */
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (h[mid].offset <= off) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    const O2nRomfsHole *p = lo ? &h[lo - 1] : NULL;
    if (p && off - p->offset < p->length) {
        *stored = 0;
        *left = p->length - (off - p->offset);
        return true;
    }
    *stored = off - (p ? p->before + p->length : 0);
    *left = lo < n ? h[lo].offset - off : UINT64_MAX;
    return false;
}

int o2n_romfs_pack_next(const uint8_t *d, size_t len, O2nRomfsPackIndex *ix,
                        O2nRomfsPackItem *it, char *err, size_t errsz)
{
    size_t at = (ix->next + 7) & ~(size_t)7;
    if (ix->taken == ix->count) {
        if (ix->next != len) {
            o2n_snprintf(err, errsz, "0x%lx bytes after the last of %u entries",
                         (unsigned long)(len - (ix->next < len ? ix->next : len)), ix->count);
            return -1;
        }
        return 0;
    }
    if (at > len || len - at < 20) {
        o2n_snprintf(err, errsz, "entry %u is cut short", ix->taken);
        return -1;
    }
    it->offset = o2n_rd64(d + at);
    it->size = o2n_rd64(d + at + 8);
    uint32_t flags = (uint32_t)d[at + 16] | (uint32_t)d[at + 17] << 8;
    it->path_len = (uint32_t)d[at + 18] | (uint32_t)d[at + 19] << 8;
    it->path = (const char *)d + at + 20;
    it->dir = (flags & O2N_ROMFS_PACK_DIR) != 0;
    if (len - at - 20 < it->path_len) {
        o2n_snprintf(err, errsz, "entry %u is cut short", ix->taken);
        return -1;
    }
    if (flags & ~O2N_ROMFS_PACK_DIR || !pack_path_ok(it->path, it->path_len)) {
        o2n_snprintf(err, errsz, "entry %u has a bad path or flags", ix->taken);
        return -1;
    }
    if (it->dir ? it->offset || it->size
                : it->offset > ix->data_size || it->size > ix->data_size - it->offset) {
        o2n_snprintf(err, errsz, "entry %u: 0x%lx bytes at 0x%lx lie outside the 0x%lx of data",
                     ix->taken, (unsigned long)it->size, (unsigned long)it->offset,
                     (unsigned long)ix->data_size);
        return -1;
    }
    ix->next = at + 20 + it->path_len;
    ix->taken++;
    return 1;
}

static int rovl_err(char *err, size_t errsz, const char *what, uint32_t i)
{
    if (i == UINT32_MAX) {
        o2n_snprintf(err, errsz, "%s", what);
    } else {
        o2n_snprintf(err, errsz, "%s (entry %u)", what, i);
    }
    return -1;
}

int o2n_rovl_parse(const uint8_t *d, size_t n, uint64_t pack_size, O2nRovlEntry *out,
                   uint32_t max, char *err, size_t errsz)
{
    if (n < O2N_ROVL_HEADER || o2n_memcmp(d, O2N_ROVL_MAGIC, 8) != 0) {
        return rovl_err(err, errsz, "not a RomFS overlay pack", UINT32_MAX);
    }
    uint32_t count = o2n_rd32(d + 8), esz = o2n_rd32(d + 12);
    if (esz != O2N_ROVL_ENTRY) {
        return rovl_err(err, errsz, "unknown entry size", UINT32_MAX);
    }
    if (count > max || count > O2N_ROVL_MAX) {
        return rovl_err(err, errsz, "too many entries", UINT32_MAX);
    }
    uint64_t table_end = O2N_ROVL_HEADER + (uint64_t)count * O2N_ROVL_ENTRY;
    if (table_end > n || table_end > pack_size) {
        return rovl_err(err, errsz, "the entry table is cut short", UINT32_MAX);
    }
    for (uint32_t i = 0; i < count; i++) {
        const uint8_t *e = d + O2N_ROVL_HEADER + (size_t)i * O2N_ROVL_ENTRY;
        O2nRovlEntry *o = &out[i];
        size_t pl = 0;
        while (pl < O2N_ROVL_PATH && e[pl]) {
            pl++;
        }
        if (pl == 0 || pl == O2N_ROVL_PATH || e[0] == '/') {
            return rovl_err(err, errsz, "bad path", i);
        }
        o2n_memset(o->path, 0, sizeof(o->path));
        o2n_memcpy(o->path, e, pl);
        o->file_size = o2n_rd64(e + 0x100);
        o->offset = o2n_rd64(e + 0x108);
        o->length = o2n_rd64(e + 0x110);
        o->data = o2n_rd64(e + 0x118);
        o->check = o2n_rd64(e + 0x120);
        if (!o->length || o->offset > o->file_size || o->length > o->file_size - o->offset) {
            return rovl_err(err, errsz, "a range outside its file", i);
        }
        if (o->data < table_end || o->data > pack_size || o->length > pack_size - o->data) {
            return rovl_err(err, errsz, "a range's bytes outside the pack", i);
        }
        if (i) {
            int c = o2n_strcmp(out[i - 1].path, o->path);
            if (c > 0 || (c == 0 && out[i - 1].offset + out[i - 1].length > o->offset)) {
                return rovl_err(err, errsz, "entries not sorted, or ranges overlapping", i);
            }
        }
    }
    return (int)count;
}

int o2n_rfil_parse(const uint8_t *d, size_t n, uint64_t pack_size, O2nRfilEntry *out, uint32_t max,
                   char *err, size_t errsz)
{
    if (n < O2N_RFIL_HEADER || o2n_memcmp(d, O2N_RFIL_MAGIC, 8) != 0) {
        return rovl_err(err, errsz, "not a pack of RomFS files", UINT32_MAX);
    }
    uint32_t count = o2n_rd32(d + 8);
    if (o2n_rd32(d + 12) != O2N_RFIL_ENTRY) {
        return rovl_err(err, errsz, "unknown entry size", UINT32_MAX);
    }
    if (count > max || count > O2N_RFIL_MAX) {
        return rovl_err(err, errsz, "too many entries", UINT32_MAX);
    }
    uint64_t table_end = O2N_RFIL_HEADER + (uint64_t)count * O2N_RFIL_ENTRY;
    if (table_end > n || table_end > pack_size) {
        return rovl_err(err, errsz, "the entry table is cut short", UINT32_MAX);
    }
    for (uint32_t i = 0; i < count; i++) {
        const uint8_t *e = d + O2N_RFIL_HEADER + (size_t)i * O2N_RFIL_ENTRY;
        O2nRfilEntry *o = &out[i];
        size_t pl = 0;
        while (pl < O2N_RFIL_PATH && e[pl]) {
            pl++;
        }
        if (pl == 0 || pl == O2N_RFIL_PATH || e[0] == '/') {
            return rovl_err(err, errsz, "bad path", i);
        }
        o2n_memset(o->path, 0, sizeof(o->path));
        o2n_memcpy(o->path, e, pl);
        o->old_size = o2n_rd64(e + 0x100);
        o->size = o2n_rd64(e + 0x108);
        o->data = o2n_rd64(e + 0x110);
        if (!o->size || o->data < table_end || o->data > pack_size ||
            o->size > pack_size - o->data) {
            return rovl_err(err, errsz, "a file's bytes outside the pack", i);
        }
        if (i && o2n_strcmp(out[i - 1].path, o->path) >= 0) {
            return rovl_err(err, errsz, "entries not sorted", i);
        }
    }
    return (int)count;
}

int o2n_rfil_find(const O2nRfilEntry *e, uint32_t n, const char *path)
{
    uint32_t lo = 0, hi = n;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        int c = o2n_strcmp(e[mid].path, path);
        if (c == 0) {
            return (int)mid;
        }
        if (c < 0) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return -1;
}

uint64_t o2n_rovl_piece(const O2nRovl *ov, uint32_t n, uint32_t entry, uint64_t off, uint64_t len,
                        uint64_t *pack, uint32_t *index)
{
    *pack = UINT64_MAX;
    *index = UINT32_MAX;
    for (uint32_t i = 0; i < n; i++) {
        const O2nRovl *r = &ov[i];
        if (r->entry < entry || (r->entry == entry && r->offset + r->length <= off)) {
            continue;
        }
        if (r->entry > entry || r->offset >= off + len) {
            break; /* the rest of the read is the file's own */
        }
        if (r->offset > off) {
            return r->offset - off;
        }
        uint64_t in = off - r->offset, left = r->length - in;
        *pack = r->data + in;
        *index = i;
        return left < len ? left : len;
    }
    return len;
}

void o2n_romfs_storage_read_msg(uint8_t *m, uint32_t object, uint64_t off, uint64_t addr,
                                uint64_t size)
{
    o2n_memset(m, 0, O2N_ROMFS_MSG_SIZE);
    o2n_wr32(m, 4u | (1u << 24)); /* Request, one receive buffer */
    /* Data words: 16 bytes of alignment slack, the domain header, the CMIF
       header and 16 bytes of arguments. */
    o2n_wr32(m + 4, object ? 16 : 12);
    /* The B descriptor: size and address, then mode 1 (non-secure) with
       the address bits 36..41, the size bits 32..35, the address bits
       32..35. */
    o2n_wr32(m + 8, (uint32_t)size);
    o2n_wr32(m + 12, (uint32_t)addr);
    o2n_wr32(m + 16, 1u | (uint32_t)(((addr >> 36) & 0x3FFFFF) << 2) |
                         (uint32_t)(((size >> 32) & 0xF) << 24) |
                         (uint32_t)(((addr >> 32) & 0xF) << 28));
    uint8_t *p = m + 32; /* the data words start at 20; 16-byte aligned */
    if (object) {
        p[0] = 1;  /* SendMessage */
        p[2] = 32; /* CMIF header and arguments */
        o2n_wr32(p + 4, object);
        p += 16;
    }
    o2n_wr32(p, 0x49434653u); /* "SFCI" */
    o2n_wr32(p + 8, 0);       /* Read */
    o2n_wr64(p + 16, off);
    o2n_wr64(p + 24, size);
}
