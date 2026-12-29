/* Brings an installed title to this version (o2n/title_update.h). The formats
 * are the public ones: NCA3 content files, their IVFC (RomFS) and SHA-256
 * (PFS0) hash trees, the two BKTR tables of an update, the CNMT list. */
#include "o2n/title_update.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "o2n/codec.h"
#include "o2n/config.h"
#include "o2n/content.h"
#include "o2n/nsp_install.h"
#include "o2n/packed.h"
#include "o2n/parts.h"
#include "o2n/romfs.h"
#include "o2n/util.h"

#define BLOCK 0x4000u /* what one hash of a RomFS covers */
#define PER_BLOCK (BLOCK / 32)
#define HEADER 0xC00u
#define SECTOR 0x200u
#define NODE 0x4000u      /* a node or a set of entries of an update's tables */
#define TABLE (2 * NODE)  /* ours have one of each */
#define GENERATION 1u     /* the counter's in an update's joined part */
#define PIECE 0x40000u    /* read at once */
#define PER_PIECE (PIECE / BLOCK)
#define TABLES_MAX (16u << 20) /* a RomFS's own tables */
#define FILES_MAX 4096u
#define INI_MAX (1u << 20)

enum { PROGRAM, META, CONTROL };           /* an NCA's kind */
enum { PLAIN = 1, CTR = 3, JOINED = 4 };   /* a section's encryption */
enum { EXEFS, ROMFS };                     /* a program NCA's sections */

#define NRO_PATH O2N_PACKED_DIR "/" O2N_PACKED_NRO
#define INI_PATH O2N_PACKED_DIR "/" O2N_PACKED_NAME
#define GAME_PATH O2N_PACKED_DIR "/game/" O2N_GAME_INFO_NAME
#define BUILD_PATH O2N_PACKED_DIR "/" O2N_PACKED_BUILD
#define VERSION_PATH O2N_PACKED_DIR "/" O2N_BUILT_NAME
#define PARTS_PATH O2N_PACKED_DIR "/" O2N_PARTS_NAME
#define DUMP_PATH O2N_PACKED_DIR "/module-dump"

typedef struct {
    const O2nTupIn *in;
    const O2nTupCrypto *c;
    O2nTupEnd end;
    char *why;
    size_t whysz;
    uint8_t *piece; /* PIECE + 32 bytes, section_read's */
    uint8_t *check; /* PIECE + PER_PIECE * 32 bytes, image_read's */
    uint64_t done, total;
} Job;

typedef struct {
    uint8_t *p;
    size_t n;
} Buf;

__attribute__((format(printf, 3, 4))) static bool fail(Job *j, O2nTupEnd end, const char *f, ...)
{
    if (!j->end) {
        va_list ap;
        va_start(ap, f);
        vsnprintf(j->why, j->whysz, f, ap);
        va_end(ap);
        j->end = end;
    }
    return false;
}

static bool go(Job *j)
{
    return !j->in->go || j->in->go(j->in->go_ctx, j->done, j->total) ||
           fail(j, O2N_TUP_STOPPED, "stopped");
}

static bool room(Job *j, Buf *b, size_t n)
{
    b->p = calloc(1, n ? n : 1);
    b->n = n;
    return b->p || fail(j, O2N_TUP_MEMORY, "no memory for %zu bytes", n);
}

static uint64_t up(uint64_t v, uint64_t to)
{
    return (v + to - 1) / to * to;
}
/* What follows a RomFS image up to the end of its last block, a whole block
   when it ends with one. */
static uint64_t padded(uint64_t size)
{
    return size + BLOCK - size % BLOCK;
}
static uint64_t blocks(uint64_t size)
{
    return up(size, BLOCK) / BLOCK;
}

/* --- Reading content files -------------------------------------------------- */

typedef struct {
    const O2nTupFile *f;
    uint8_t h[HEADER], key[16];
} Nca;

typedef struct {
    uint64_t at, off;
    uint32_t update; /* off is in the update's section, else in the title's */
} Part;

/* A RomFS, the title's or as the title and its update make it. */
typedef struct {
    const Nca *title, *update; /* update NULL: the title's alone */
    int section;
    Part *part;
    uint32_t parts;
    uint64_t end;      /* of the joined section */
    uint32_t gen;      /* the update's counter */
    uint64_t at, size; /* the image in the section */
} Image;

static const uint8_t *section(const Nca *n, int s)
{
    return n->h + 0x400 + 0x200 * s;
}
static uint64_t start_of(const Nca *n, int s)
{
    return (uint64_t)o2n_rd32(n->h + 0x240 + 0x10 * s) * SECTOR;
}
static uint64_t end_of(const Nca *n, int s)
{
    return (uint64_t)o2n_rd32(n->h + 0x244 + 0x10 * s) * SECTOR;
}

static bool nca_open(Job *j, Nca *n, const O2nTupFile *f, int kind)
{
    n->f = f;
    if (f->size < HEADER) {
        return fail(j, O2N_TUP_OTHER, "a content file of %llu bytes", (unsigned long long)f->size);
    }
    uint32_t rc = f->read(f->ctx, 0, n->h, HEADER);
    if (rc) {
        return fail(j, O2N_TUP_CONSOLE, "a header cannot be read (%#x)", rc);
    }
    j->c->xts(j->c->header_key, false, n->h, HEADER);
    static const uint8_t none[16];
    if (memcmp(n->h + 0x200, "NCA3", 4) != 0) {
        return fail(j, O2N_TUP_KEYS, "a header does not open");
    }
    if (n->h[0x205] != kind || o2n_rd64(n->h + 0x208) != f->size) {
        return fail(j, O2N_TUP_DAMAGED, "a content file of the kind %u, not %d", n->h[0x205], kind);
    }
    if (n->h[0x207] != 0 || memcmp(n->h + 0x230, none, sizeof(none)) != 0) {
        return fail(j, O2N_TUP_OTHER, "a content file with a ticket or another key");
    }
    for (int s = 0; s < 4; s++) {
        uint8_t d[32];
        if (!end_of(n, s)) {
            continue;
        }
        o2n_sha256(section(n, s), 0x200, d);
        if (memcmp(d, n->h + 0x280 + 0x20 * s, sizeof(d)) != 0 || start_of(n, s) < HEADER ||
            start_of(n, s) >= end_of(n, s) || end_of(n, s) > f->size) {
            return fail(j, O2N_TUP_DAMAGED, "section %d of a content file", s);
        }
    }
    uint8_t gen = n->h[0x206] > n->h[0x220] ? n->h[0x206] : n->h[0x220];
    return j->c->unwrap(j->c->ctx, gen, n->h + 0x320, n->key) ||
           fail(j, O2N_TUP_KEYS, "no key of generation %u", gen);
}

static void counter_of(const uint8_t *fs, uint32_t gen, uint64_t at, uint8_t out[16])
{
    for (int i = 0; i < 4; i++) {
        out[i] = fs[0x147 - i];
        out[4 + i] = (uint8_t)(gen >> (24 - 8 * i));
    }
    for (int i = 0; i < 8; i++) {
        out[8 + i] = (uint8_t)(at >> 4 >> (56 - 8 * i));
    }
}

/* n bytes at off of a section, decrypted. */
static bool section_read(Job *j, const Nca *c, int s, uint32_t gen, uint64_t off, void *buf,
                         size_t n)
{
    const uint8_t *fs = section(c, s);
    uint64_t size = end_of(c, s) - start_of(c, s);
    if (off > size || n > size - off) {
        return fail(j, O2N_TUP_DAMAGED, "%zu bytes at %#llx, past a section's end", n,
                    (unsigned long long)off);
    }
    for (uint8_t *out = buf; n;) {
        size_t skip = off % 16, k = n < PIECE - skip ? n : PIECE - skip;
        uint64_t at = start_of(c, s) + off - skip;
        size_t whole = (size_t)up(skip + k, 16);
        uint32_t rc = c->f->read(c->f->ctx, at, j->piece, whole);
        if (rc) {
            return fail(j, O2N_TUP_CONSOLE, "%zu bytes at %#llx cannot be read (%#x)", whole,
                        (unsigned long long)at, rc);
        }
        if (fs[4] != PLAIN) {
            uint8_t counter[16];
            counter_of(fs, gen, at, counter);
            j->c->ctr(c->key, counter, j->piece, whole);
        }
        memcpy(out, j->piece + skip, k);
        out += k, off += k, n -= k;
        if (!go(j)) {
            return false;
        }
    }
    return true;
}

static uint32_t own_gen(const Nca *c, int s)
{
    return o2n_rd32(section(c, s) + 0x140);
}

/* Level l (0 to 5) of a RomFS's hash tree: 5 is the image. */
static uint64_t level_at(const uint8_t *fs, int l)
{
    return o2n_rd64(fs + 0x18 + 0x18 * l);
}
static uint64_t level_size(const uint8_t *fs, int l)
{
    return o2n_rd64(fs + 0x20 + 0x18 * l);
}

static bool romfs_ok(Job *j, const Nca *c, int s, uint8_t crypt)
{
    const uint8_t *fs = section(c, s);
    bool ok = end_of(c, s) && fs[2] == 0 && fs[3] == 3 && (fs[4] == PLAIN || fs[4] == crypt) &&
              !memcmp(fs + 8, "IVFC", 4) && o2n_rd32(fs + 0x14) == 7;
    for (int l = 0; ok && l < 6; l++) {
        ok = o2n_rd32(fs + 0x28 + 0x18 * l) == 14 && level_size(fs, l) > 0 &&
             level_size(fs, l) < 1ull << 40 && level_at(fs, l) < 1ull << 41 &&
             (l == 5 || level_size(fs, l) % BLOCK == 0);
    }
    return ok || fail(j, O2N_TUP_OTHER, "a RomFS of another kind");
}

/* The tables of an update that Ounce2NX made. */
static bool joined_open(Job *j, Image *g)
{
    const Nca *u = g->update;
    const uint8_t *fs = section(u, g->section);
    uint64_t at = o2n_rd64(fs + 0x100), counters = o2n_rd64(fs + 0x120);
    Buf t = { 0 };
    if (memcmp(fs + 0x110, "BKTR", 4) != 0 || memcmp(fs + 0x130, "BKTR", 4) != 0 ||
        o2n_rd64(fs + 0x108) != TABLE || o2n_rd64(fs + 0x128) != TABLE) {
        return fail(j, O2N_TUP_OTHER, "an update of another kind");
    }
    if (!room(j, &t, TABLE)) {
        return false;
    }
    bool ok = section_read(j, u, g->section, own_gen(u, g->section), counters, t.p, TABLE);
    if (ok) {
        g->gen = o2n_rd32(t.p + NODE + 0x10 + 0xC);
        ok = (o2n_rd32(t.p + NODE + 4) == 1 && o2n_rd64(t.p + NODE + 0x10) == 0) ||
             fail(j, O2N_TUP_OTHER, "an update with several counters");
    }
    ok = ok && section_read(j, u, g->section, g->gen, at, t.p, TABLE);
    if (ok) {
        const uint8_t *set = t.p + NODE;
        g->parts = o2n_rd32(set + 4);
        g->end = o2n_rd64(set + 8);
        ok = (o2n_rd32(t.p + 4) == 1 && g->parts && g->parts <= (NODE - 0x10) / 0x14) ||
             fail(j, O2N_TUP_DAMAGED, "an update's table");
        g->part = ok ? calloc(g->parts, sizeof(*g->part)) : NULL;
        ok = ok && (g->part || fail(j, O2N_TUP_MEMORY, "no memory for a table"));
        for (uint32_t i = 0; ok && i < g->parts; i++) {
            const uint8_t *e = set + 0x10 + 0x14 * i;
            g->part[i] = (Part){ o2n_rd64(e), o2n_rd64(e + 8), o2n_rd32(e + 16) };
            ok = (i ? g->part[i].at > g->part[i - 1].at : g->part[i].at == 0) ||
                 fail(j, O2N_TUP_DAMAGED, "an update's table is out of order");
        }
    }
    free(t.p);
    return ok;
}

static bool image_open(Job *j, Image *g, const Nca *title, const Nca *update, int s)
{
    *g = (Image){ .title = title, .update = update, .section = s };
    const Nca *top = update ? update : title;
    if (!romfs_ok(j, top, s, update ? JOINED : CTR) || (update && !joined_open(j, g))) {
        return false;
    }
    g->at = level_at(section(top, s), 5);
    g->size = level_size(section(top, s), 5);
    return level_size(section(top, s), 4) / 32 >= blocks(g->size) ||
           fail(j, O2N_TUP_DAMAGED, "too few hashes for a RomFS");
}

/* n bytes at off of the section as the console joins it. */
static bool joined_read(Job *j, const Image *g, uint64_t off, void *buf, size_t n)
{
    if (!g->update) {
        return section_read(j, g->title, g->section, own_gen(g->title, g->section), off, buf, n);
    }
    uint32_t i = 0;
    for (uint8_t *out = buf; n; ) {
        while (i + 1 < g->parts && g->part[i + 1].at <= off) {
            i++;
        }
        const Part *p = &g->part[i];
        uint64_t end = i + 1 < g->parts ? g->part[i + 1].at : g->end;
        if (off >= end) {
            return fail(j, O2N_TUP_DAMAGED, "past the end of a joined RomFS");
        }
        size_t k = n < end - off ? n : (size_t)(end - off);
        const Nca *from = p->update ? g->update : g->title;
        uint32_t gen = p->update ? g->gen : own_gen(g->title, g->section);
        if (!section_read(j, from, g->section, gen, p->off + (off - p->at), out, k)) {
            return false;
        }
        out += k, off += k, n -= k;
    }
    return true;
}

/* n bytes at off of the image, each block they are in checked with its hash:
   what is copied into an update gets a new one. */
static bool image_read(Job *j, const Image *g, uint64_t off, void *buf, size_t n)
{
    const uint64_t hashes = level_at(section(g->update ? g->update : g->title, g->section), 4);
    uint8_t *want = j->check + PIECE, got[32];
    if (off > g->size || n > g->size - off) {
        return fail(j, O2N_TUP_DAMAGED, "a file past the end of a RomFS");
    }
    for (uint8_t *out = buf; n;) {
        const uint64_t first = off / BLOCK, at = first * BLOCK;
        const size_t skip = (size_t)(off - at), k = n < PIECE - skip ? n : PIECE - skip;
        const uint32_t count = (uint32_t)blocks(skip + k);
        const uint64_t left = g->size - at;
        const size_t have = left < count * BLOCK ? (size_t)left : count * BLOCK;
        memset(j->check + have, 0, count * BLOCK - have);
        if (!joined_read(j, g, g->at + at, j->check, have) ||
            !joined_read(j, g, hashes + first * 32, want, count * 32)) {
            return false;
        }
        for (uint32_t b = 0; b < count; b++) {
            o2n_sha256(j->check + b * BLOCK, BLOCK, got);
            if (memcmp(got, want + b * 32, sizeof(got)) != 0) {
                return fail(j, O2N_TUP_DAMAGED, "block %llu of a RomFS is wrong",
                            (unsigned long long)(first + b));
            }
        }
        memcpy(out, j->check + skip, k);
        out += k, off += k, n -= k;
    }
    return true;
}

/* --- A RomFS's files ---------------------------------------------------------- */

typedef struct {
    char *path;
    uint64_t size;
    uint64_t from;       /* where the image read has it */
    uint64_t off;        /* its place in the new one */
    const uint8_t *data; /* a new file; NULL: the one the image has */
    uint8_t *own;        /* data, to be freed here */
    bool stays;          /* in the title */
} File;

typedef struct {
    File *v;
    uint32_t n;
} Files;

static void files_free(Files *l)
{
    for (uint32_t i = 0; i < l->n; i++) {
        free(l->v[i].path);
        free(l->v[i].own);
    }
    free(l->v);
    *l = (Files){ 0 };
}

static File *file_at(const Files *l, const char *path)
{
    for (uint32_t i = 0; i < l->n; i++) {
        if (!strcmp(l->v[i].path, path)) {
            return &l->v[i];
        }
    }
    return NULL;
}

static File *file_add(Job *j, Files *l, const char *path)
{
    if (!l->v && !(l->v = calloc(FILES_MAX, sizeof(*l->v)))) {
        fail(j, O2N_TUP_MEMORY, "no memory for a list of files");
        return NULL;
    }
    if (l->n == FILES_MAX) {
        fail(j, O2N_TUP_OTHER, "more than %u files", FILES_MAX);
        return NULL;
    }
    File *f = &l->v[l->n];
    if (!(f->path = strdup(path))) {
        fail(j, O2N_TUP_MEMORY, "no memory for a file's name");
        return NULL;
    }
    l->n++;
    return f;
}

/* The file at path holds these bytes, whether it was there or not. */
static bool file_put(Job *j, Files *l, const char *path, const void *data, size_t n, uint8_t *own)
{
    File *f = file_at(l, path);
    if (!f && !(f = file_add(j, l, path))) {
        free(own);
        return false;
    }
    free(f->own);
    f->data = data;
    f->own = own;
    f->size = n;
    f->stays = false;
    return true;
}

typedef struct {
    const uint8_t *dirs, *files;
    uint64_t dirs_size, files_size, data;
    uint32_t left; /* entries still to be seen: a loop ends here */
} Tables;

static bool name_at(const uint8_t *t, uint64_t size, uint32_t at, uint32_t head, char *path,
                    size_t len, size_t *got)
{
    if (at % 4 || at > size || size - at < head) {
        return false;
    }
    uint32_t n = o2n_rd32(t + at + head - 4);
    if (n > size - at - head || len + n + 2 > O2N_ROMFS_PATH_MAX ||
        memchr(t + at + head, 0, n) || memchr(t + at + head, '/', n)) {
        return false;
    }
    memcpy(path + len, t + at + head, n);
    path[len + n] = 0;
    *got = len + n;
    return true;
}

static bool walk(Job *j, Tables *t, uint32_t dir, char *path, size_t len, int depth, Files *out)
{
    if (dir > t->dirs_size || t->dirs_size - dir < 0x18 || depth > 32) {
        return fail(j, O2N_TUP_DAMAGED, "a RomFS's folders");
    }
    size_t n = 0;
    for (uint32_t at = o2n_rd32(t->dirs + dir + 12); at != O2N_ROMFS_EMPTY;
         at = o2n_rd32(t->files + at + 4)) {
        if (!t->left-- || !name_at(t->files, t->files_size, at, 0x20, path, len, &n)) {
            t->left = 0;
            return fail(j, O2N_TUP_DAMAGED, "a RomFS's files");
        }
        File *f = file_add(j, out, path);
        if (!f) {
            return false;
        }
        f->from = t->data + o2n_rd64(t->files + at + 8);
        f->size = o2n_rd64(t->files + at + 16);
    }
    for (uint32_t at = o2n_rd32(t->dirs + dir + 8); at != O2N_ROMFS_EMPTY;
         at = o2n_rd32(t->dirs + at + 4)) {
        if (!t->left-- || !name_at(t->dirs, t->dirs_size, at, 0x18, path, len, &n)) {
            t->left = 0;
            return fail(j, O2N_TUP_DAMAGED, "a RomFS's folders");
        }
        path[n++] = '/';
        if (!walk(j, t, at, path, n, depth + 1, out)) {
            return false;
        }
    }
    return true;
}

static bool image_files(Job *j, const Image *g, Files *out)
{
    uint8_t h[O2N_ROMFS_HEADER_SIZE];
    char path[O2N_ROMFS_PATH_MAX + 1];
    if (!image_read(j, g, 0, h, sizeof(h))) {
        return false;
    }
    Tables t = { .dirs_size = o2n_rd64(h + 0x20), .files_size = o2n_rd64(h + 0x40),
                 .data = o2n_rd64(h + 0x48) };
    if (o2n_rd64(h) != sizeof(h) || t.data != O2N_ROMFS_PARTITION || t.dirs_size > TABLES_MAX ||
        t.files_size > TABLES_MAX) {
        return fail(j, O2N_TUP_DAMAGED, "a RomFS's header");
    }
    t.left = (uint32_t)(t.dirs_size / 0x18 + t.files_size / 0x20);
    Buf d = { 0 }, f = { 0 };
    bool ok = room(j, &d, (size_t)t.dirs_size) && room(j, &f, (size_t)t.files_size) &&
              image_read(j, g, o2n_rd64(h + 0x18), d.p, d.n) &&
              image_read(j, g, o2n_rd64(h + 0x38), f.p, f.n);
    t.dirs = d.p, t.files = f.p;
    ok = ok && walk(j, &t, 0, path, 0, 0, out);
    free(d.p);
    free(f.p);
    return ok;
}

/* The bytes of a file the image holds, into memory. */
static bool file_load(Job *j, const Image *g, File *f)
{
    Buf b;
    if (f->data || !room(j, &b, (size_t)f->size)) {
        return f->data != NULL;
    }
    f->data = f->own = b.p;
    return image_read(j, g, f->from, b.p, b.n);
}

/* --- Writing content files ----------------------------------------------------- */

/* What a section holds, zeros between its parts: bytes in memory, or a file
   of the image read, which can be large (a shader pack) and is read when it is
   asked for. */
typedef struct {
    uint64_t at, size;
    const uint8_t *data; /* NULL: */
    uint64_t from;       /* in the image */
} Span;

typedef struct {
    Span *v; /* by at */
    uint32_t n, cap;
    uint8_t *own[2];
    uint64_t size;
} Body;

static bool body_put(Job *j, Body *b, uint64_t at, const uint8_t *data, uint64_t from,
                     uint64_t size)
{
    if (b->n == b->cap) {
        uint32_t cap = b->cap ? 2 * b->cap : 8;
        Span *v = realloc(b->v, cap * sizeof(*v));
        if (!v) {
            return fail(j, O2N_TUP_MEMORY, "no memory for a list of parts");
        }
        b->v = v, b->cap = cap;
    }
    b->v[b->n++] = (Span){ at, size, data, from };
    return true;
}

/* All of it is what was made in memory. */
static bool body_of(Job *j, Body *b, Buf made)
{
    b->own[0] = made.p;
    b->size = made.n;
    return body_put(j, b, 0, made.p, 0, made.n);
}

static void body_free(Body *b)
{
    free(b->v);
    free(b->own[0]);
    free(b->own[1]);
    *b = (Body){ 0 };
}

static bool body_read(Job *j, const Body *b, const Image *g, uint64_t off, uint8_t *buf, size_t n)
{
    uint32_t lo = 0, hi = b->n;
    memset(buf, 0, n);
    while (lo < hi) { /* the first part that ends past off */
        uint32_t m = (lo + hi) / 2;
        if (b->v[m].at + b->v[m].size > off) {
            hi = m;
        } else {
            lo = m + 1;
        }
    }
    for (; lo < b->n && b->v[lo].at < off + n; lo++) {
        const Span *p = &b->v[lo];
        uint64_t a = p->at > off ? p->at : off;
        uint64_t e = p->at + p->size < off + n ? p->at + p->size : off + n;
        if (e <= a) {
            continue; /* an empty file */
        }
        if (p->data) {
            memcpy(buf + (a - off), p->data + (a - p->at), (size_t)(e - a));
        } else if (!image_read(j, g, p->from + (a - p->at), buf + (a - off), (size_t)(e - a))) {
            return false;
        }
    }
    return true;
}

/* The tables of a RomFS with these files. Those that stay in the title keep
   their place, the others follow from start on; *end: where the image ends. */
typedef struct {
    uint8_t header[O2N_ROMFS_HEADER_SIZE];
    O2nRomfsImage img;
    uint64_t meta_at, end;
} Layout;

static bool layout(Job *j, Files *l, uint64_t start, Layout *y)
{
    char err[128] = "";
    O2nRomfsEntry *e = calloc(l->n, sizeof(*e));
    if (!e) {
        return fail(j, O2N_TUP_MEMORY, "no memory for a RomFS");
    }
    uint64_t at = start;
    for (uint32_t i = 0; i < l->n; i++) {
        File *f = &l->v[i];
        e[i] = (O2nRomfsEntry){ f->path, f->size, false };
        if (f->stays) {
            f->off = f->from;
        } else {
            f->off = at = up(at, 16);
            at += f->size;
        }
    }
    int rc = o2n_romfs_build(e, l->n, &y->img, err, sizeof(err));
    free(e);
    if (rc != 0) {
        return fail(j, O2N_TUP_MEMORY, "%s", err);
    }
    memcpy(y->header, y->img.header, sizeof(y->header));
    y->meta_at = up(at, 16);
    y->end = y->meta_at + y->img.meta_size;
    /* The builder put the files one after the other: its tables move, and each
       file's entry says where it is. */
    uint8_t *entry = y->img.meta + (o2n_rd64(y->header + 0x38) - y->img.meta_offset);
    for (int i = 0x08; i < 0x48; i += 0x10) {
        o2n_wr64(y->header + i, o2n_rd64(y->header + i) - y->img.meta_offset + y->meta_at);
    }
    for (uint32_t i = 0; i < y->img.file_count; i++) {
        o2n_wr64(entry + 8, l->v[y->img.files[i].entry].off - O2N_ROMFS_PARTITION);
        entry += 0x20 + up(o2n_rd32(entry + 0x1c), 4);
    }
    return true;
}

/* The hash of each block of n bytes, the last one filled up with zeros. */
static void hash_blocks(const uint8_t *p, uint64_t n, uint8_t *out)
{
    for (uint64_t at = 0; at < n; at += BLOCK, out += 32) {
        if (n - at >= BLOCK) {
            o2n_sha256(p + at, BLOCK, out);
        } else {
            static const uint8_t zero[BLOCK];
            O2nSha256 c;
            o2n_sha256_init(&c);
            o2n_sha256_update(&c, p + at, (size_t)(n - at));
            o2n_sha256_update(&c, zero, (size_t)(BLOCK - (n - at)));
            o2n_sha256_final(&c, out);
        }
    }
}

/* A RomFS section's header, but for the encryption: at[l] and size[l] of its
   levels, and the hash of the first. */
static void romfs_head(uint8_t *fs, const uint64_t at[6], const uint64_t size[6],
                       const uint8_t *first)
{
    fs[0] = 2;
    fs[3] = 3;
    memcpy(fs + 8, "IVFC", 4);
    o2n_wr32(fs + 0xC, 0x20000);
    o2n_wr32(fs + 0x10, 0x20);
    o2n_wr32(fs + 0x14, 7);
    for (int l = 0; l < 6; l++) {
        o2n_wr64(fs + 0x18 + 0x18 * l, at[l]);
        o2n_wr64(fs + 0x20 + 0x18 * l, size[l]);
        o2n_wr32(fs + 0x28 + 0x18 * l, 14);
    }
    o2n_sha256(first, (size_t)size[0], fs + 0xC8);
}

/* The sizes of the five levels over an image. */
static void level_sizes(uint64_t image, uint64_t at[6], uint64_t size[6])
{
    size[5] = image;
    for (int l = 4; l >= 0; l--) {
        size[l] = up(blocks(size[l + 1]) * 32, BLOCK);
    }
    at[0] = 0;
    for (int l = 1; l < 6; l++) {
        at[l] = at[l - 1] + size[l - 1];
    }
}

/* A RomFS section of its own, for files that are all in memory. */
static bool romfs_section(Job *j, Files *l, uint8_t *fs, Buf *out)
{
    uint64_t at[6], size[6];
    Layout y;
    if (!layout(j, l, O2N_ROMFS_PARTITION, &y)) {
        return false;
    }
    level_sizes(y.end, at, size);
    bool ok = room(j, out, (size_t)(at[5] + padded(y.end)));
    if (ok) {
        uint8_t *image = out->p + at[5];
        memcpy(image, y.header, sizeof(y.header));
        for (uint32_t i = 0; i < l->n; i++) {
            memcpy(image + l->v[i].off, l->v[i].data, (size_t)l->v[i].size);
        }
        memcpy(image + y.meta_at, y.img.meta, y.img.meta_size);
        for (int k = 4; k >= 0; k--) {
            hash_blocks(out->p + at[k + 1], size[k + 1], out->p + at[k]);
        }
        romfs_head(fs, at, size, out->p);
        fs[4] = CTR;
    }
    o2n_romfs_free(&y.img);
    return ok;
}

typedef struct {
    const char *name;
    const uint8_t *data;
    size_t size;
} Piece;

static bool pfs0(Job *j, const Piece *v, uint32_t n, Buf *out)
{
    size_t names = 0, data = 0;
    for (uint32_t i = 0; i < n; i++) {
        names += strlen(v[i].name) + 1;
        data += v[i].size;
    }
    size_t head = up(0x10 + 0x18 * n + names, 0x20);
    if (!room(j, out, head + data)) {
        return false;
    }
    memcpy(out->p, "PFS0", 4);
    o2n_wr32(out->p + 4, n);
    o2n_wr32(out->p + 8, (uint32_t)(head - 0x10 - 0x18 * n));
    char *name = (char *)out->p + 0x10 + 0x18 * n;
    size_t at = 0, off = 0;
    for (uint32_t i = 0; i < n; i++) {
        uint8_t *e = out->p + 0x10 + 0x18 * i;
        o2n_wr64(e, off);
        o2n_wr64(e + 8, v[i].size);
        o2n_wr32(e + 0x10, (uint32_t)at);
        strcpy(name + at, v[i].name);
        memcpy(out->p + head + off, v[i].data, v[i].size);
        at += strlen(v[i].name) + 1;
        off += v[i].size;
    }
    return true;
}

/* A section with these files: the hash of each block, then the files. */
static bool pfs0_section(Job *j, const Piece *v, uint32_t n, uint32_t block, uint8_t *fs, Buf *out)
{
    Buf files;
    if (!pfs0(j, v, n, &files)) {
        return false;
    }
    size_t hashes = (files.n + block - 1) / block * 32, at = up(hashes, SECTOR);
    bool ok = room(j, out, up(at + files.n, SECTOR));
    if (ok) {
        for (size_t i = 0, k = 0; i < files.n; i += block, k += 32) {
            o2n_sha256(files.p + i, files.n - i < block ? files.n - i : block, out->p + k);
        }
        memcpy(out->p + at, files.p, files.n);
        fs[0] = 2;
        fs[2] = 1;
        fs[3] = 2;
        fs[4] = CTR;
        o2n_sha256(out->p, hashes, fs + 8);
        o2n_wr32(fs + 0x28, block);
        o2n_wr32(fs + 0x2C, 2);
        o2n_wr64(fs + 0x38, hashes);
        o2n_wr64(fs + 0x40, at);
        o2n_wr64(fs + 0x48, files.n);
    }
    free(files.p);
    return ok;
}

/* A file of a PFS0 section, *out NULL when it has none of that name. */
static bool pfs0_file(Job *j, const Nca *c, int s, const char *name, Buf *out)
{
    const uint8_t *fs = section(c, s);
    uint64_t at = o2n_rd64(fs + 0x40), size = o2n_rd64(fs + 0x48);
    uint8_t h[0x10];
    Buf t = { 0 };
    *out = (Buf){ 0 };
    if (!end_of(c, s) || fs[2] != 1 || !section_read(j, c, s, own_gen(c, s), at, h, sizeof(h))) {
        return fail(j, O2N_TUP_OTHER, "no program files");
    }
    uint32_t n = o2n_rd32(h + 4), names = o2n_rd32(h + 8);
    if (memcmp(h, "PFS0", 4) != 0 || n > 64 || names > 0x4000) {
        return fail(j, O2N_TUP_DAMAGED, "the list of program files");
    }
    size_t list = (size_t)n * 0x18 + names;
    bool ok = room(j, &t, list + 1) &&
              section_read(j, c, s, own_gen(c, s), at + sizeof(h), t.p, list);
    for (uint32_t i = 0; ok && i < n; i++) {
        const uint8_t *e = t.p + 0x18 * i;
        uint64_t off = o2n_rd64(e), len = o2n_rd64(e + 8);
        uint32_t k = o2n_rd32(e + 0x10);
        if (k < names && !strcmp((const char *)t.p + 0x18 * n + k, name)) {
            ok = (len <= size && off <= size - len && len < 64u << 20) ||
                 fail(j, O2N_TUP_DAMAGED, "%s in the program files", name);
            ok = ok && room(j, out, (size_t)len) &&
                 section_read(j, c, s, own_gen(c, s), at + sizeof(h) + list + off, out->p, out->n);
            break;
        }
    }
    free(t.p);
    if (!ok) {
        free(out->p);
        *out = (Buf){ 0 };
    }
    return ok;
}

/* A content file that is made: its header, encrypted, and what follows. */
typedef struct {
    uint8_t h[HEADER], key[16], fs[2][0x200], hash[32];
    Body body[2];
    uint64_t start[2], size;
} Content;

static void content_free(Content *c)
{
    body_free(&c->body[0]);
    body_free(&c->body[1]);
}

/* n bytes of it at off, as they go into the file. */
static bool content_read(Job *j, const Content *c, const Image *g, uint64_t off, uint8_t *buf,
                         size_t n)
{
    while (n) {
        uint8_t edge[16], counter[16], *to = buf;
        size_t k = n;
        if (off < HEADER) {
            k = n < HEADER - off ? n : (size_t)(HEADER - off);
            memcpy(buf, c->h + off, k);
        } else {
            int s = c->body[1].size && off >= c->start[1];
            uint64_t skip = off % 16, at = off - skip, end = c->start[s] + c->body[s].size;
            k = n < end - off ? n : (size_t)(end - off);
            if (skip || k < 16) {
                to = edge;
                k = k < 16 - skip ? k : (size_t)(16 - skip);
            } else {
                k -= k % 16;
            }
            if (!body_read(j, &c->body[s], g, at - c->start[s], to, to == edge ? 16 : k)) {
                return false;
            }
            counter_of(c->fs[s], o2n_rd32(c->fs[s] + 0x140), at, counter);
            j->c->ctr(c->key, counter, to, to == edge ? 16 : k);
            if (to == edge) {
                memcpy(buf, edge + skip, k);
            }
        }
        buf += k, off += k, n -= k;
    }
    return true;
}

/* A content file with the sections in c, like the one title is: its keys, its
   SDK version. Ends with its hash. */
static bool content_make(Job *j, const Nca *title, int kind, uint64_t tid, const Image *g,
                         Content *c)
{
    uint8_t *h = c->h;
    memcpy(h, title->h, HEADER);
    memcpy(c->key, title->key, sizeof(c->key));
    memset(h, 0, 0x200);
    memset(h + 0x240, 0, 0xC0); /* the sections and their hashes */
    memset(h + 0x400, 0, 0x800);
    h[0x205] = (uint8_t)kind;
    o2n_wr64(h + 0x210, tid);
    c->size = HEADER;
    for (int s = 0; s < 2 && c->body[s].size; s++) {
        c->start[s] = c->size;
        c->size += c->body[s].size;
        memcpy(h + 0x400 + 0x200 * s, c->fs[s], 0x200);
        o2n_wr32(h + 0x240 + 0x10 * s, (uint32_t)(c->start[s] / SECTOR));
        o2n_wr32(h + 0x244 + 0x10 * s, (uint32_t)(c->size / SECTOR));
        h[0x248 + 0x10 * s] = 1;
        o2n_sha256(c->fs[s], 0x200, h + 0x280 + 0x20 * s);
    }
    o2n_wr64(h + 0x208, c->size);
    if (kind == PROGRAM) {
        o2n_tup_sign(h + 0x200, 0x200, h + 0x100);
    }
    j->c->xts(j->c->header_key, true, h, HEADER);

    Buf b;
    O2nSha256 sha;
    bool ok = room(j, &b, PIECE);
    o2n_sha256_init(&sha);
    for (uint64_t at = 0; ok && at < c->size; at += PIECE) {
        size_t n = c->size - at < PIECE ? (size_t)(c->size - at) : PIECE;
        ok = content_read(j, c, g, at, b.p, n);
        o2n_sha256_update(&sha, b.p, n);
        j->done += kind == PROGRAM ? n : 0; /* the others are small */
        ok = ok && go(j);
    }
    o2n_sha256_final(&sha, c->hash);
    free(b.p);
    return ok;
}

/* --- The program ----------------------------------------------------------------- */

/* main.npdm for this title: its ID and name, and the key that signs. */
static bool npdm_for(Job *j, const Nca *title, Buf *out)
{
    Buf old;
    const O2nTupIn *in = j->in;
    if (!pfs0_file(j, title, EXEFS, "main.npdm", &old)) {
        return false;
    }
    bool ok = (old.n >= 0x80 && !memcmp(old.p, "META", 4)) ||
              fail(j, O2N_TUP_OTHER, "no main.npdm in the title");
    ok = ok && room(j, out, in->npdm_size);
    if (ok) {
        memcpy(out->p, in->npdm, in->npdm_size);
        uint32_t aci = in->npdm_size >= 0x80 ? o2n_rd32(out->p + 0x70) : 0;
        uint32_t acid = in->npdm_size >= 0x80 ? o2n_rd32(out->p + 0x78) : 0;
        ok = (in->npdm_size >= 0x80 && !memcmp(out->p, "META", 4) && aci <= in->npdm_size &&
              acid <= in->npdm_size && in->npdm_size - aci >= 0x40 &&
              in->npdm_size - acid >= 0x240 && !memcmp(out->p + aci, "ACI0", 4) &&
              !memcmp(out->p + acid + 0x200, "ACID", 4)) ||
             fail(j, O2N_TUP_OTHER, "the new main.npdm is not whole");
        if (ok) {
            memcpy(out->p + 0x20, old.p + 0x20, 0x10);
            o2n_wr64(out->p + aci + 0x10, in->title_id);
            o2n_wr64(out->p + acid + 0x210, in->title_id);
            o2n_wr64(out->p + acid + 0x218, in->title_id);
            o2n_tup_modulus(out->p + acid + 0x100);
        }
    }
    free(old.p);
    return ok;
}

static bool exefs_section(Job *j, const Nca *title, Content *out)
{
    Buf npdm = { 0 }, made = { 0 };
    bool ok = npdm_for(j, title, &npdm);
    const Piece v[] = { { "main", j->in->main, j->in->main_size },
                        { "main.npdm", npdm.p, npdm.n } };
    ok = ok && pfs0_section(j, v, 2, 0x10000, out->fs[EXEFS], &made) &&
         body_of(j, &out->body[EXEFS], made);
    free(npdm.p);
    return ok;
}

/* The title's hash tree, checked down to its last level but one, which has a
   hash for each PER_BLOCK blocks of the image. */
static bool title_hashes(Job *j, const Image *t, Buf *list)
{
    const uint8_t *fs = section(t->title, t->section);
    Buf above = { 0 };
    for (int l = 0; l < 4; l++) {
        Buf b, got = { 0 };
        if (level_size(fs, l) > TABLES_MAX || level_size(fs, l) % BLOCK) {
            free(above.p);
            return fail(j, O2N_TUP_DAMAGED, "a RomFS's hashes");
        }
        bool ok = room(j, &b, (size_t)level_size(fs, l)) &&
                  room(j, &got, (size_t)blocks(b.n) * 32) &&
                  joined_read(j, t, level_at(fs, l), b.p, b.n);
        if (ok && l == 0) {
            o2n_sha256(b.p, b.n, got.p);
            ok = !memcmp(got.p, fs + 0xC8, 32);
        } else if (ok) {
            hash_blocks(b.p, b.n, got.p);
            ok = got.n <= above.n && !memcmp(got.p, above.p, got.n);
        }
        free(got.p);
        free(above.p);
        above = b;
        if (!ok) {
            free(above.p);
            return fail(j, O2N_TUP_DAMAGED, "level %d of the title's hashes is wrong", l + 1);
        }
    }
    *list = above;
    return true;
}

/* A block of the last hash level or of the image, checked with want. */
static bool title_block(Job *j, const Image *t, int l, uint64_t k, const uint8_t want[32],
                        uint8_t out[BLOCK])
{
    const uint8_t *fs = section(t->title, t->section);
    uint8_t got[32];
    uint64_t left = level_size(fs, l) - k * BLOCK;
    memset(out, 0, BLOCK);
    if (!joined_read(j, t, level_at(fs, l) + k * BLOCK, out, left < BLOCK ? (size_t)left : BLOCK)) {
        return false;
    }
    o2n_sha256(out, BLOCK, got);
    return !memcmp(got, want, sizeof(got)) ||
           fail(j, O2N_TUP_DAMAGED, "block %llu of level %d of the title is wrong",
                (unsigned long long)k, l + 1);
}

/* A part of the joined section, one piece with the last when it goes on. */
static void part_add(Part *v, uint32_t *n, uint64_t at, uint64_t off, uint32_t update)
{
    if (*n && v[*n - 1].update == update && v[*n - 1].off + (at - v[*n - 1].at) == off) {
        return;
    }
    v[(*n)++] = (Part){ at, off, update };
}

/* One node and one set of entries. */
static void table_write(uint8_t *t, uint32_t entries, uint64_t end)
{
    o2n_wr32(t + 4, 1);
    o2n_wr64(t + 8, end);
    o2n_wr32(t + NODE + 4, entries);
    o2n_wr64(t + NODE + 8, end);
}
static void table_head(uint8_t *p, uint64_t at, uint32_t entries)
{
    o2n_wr64(p, at);
    o2n_wr64(p + 8, TABLE);
    memcpy(p + 0x10, "BKTR", 4);
    o2n_wr32(p + 0x14, 1);
    o2n_wr32(p + 0x18, entries);
}

/* The hashes of the blocks from first on of the new files and tables, which
   begin at from in the section, into five, the new blocks of the last hash
   level: block 0, then those from tail on. */
static bool new_hashes(Job *j, const Body *b, const Image *g, uint64_t from, uint64_t first,
                       uint64_t all, uint64_t tail, uint8_t *five)
{
    Buf d;
    bool ok = room(j, &d, PIECE);
    for (uint64_t i = first; ok && i < all; i += PIECE / BLOCK) {
        uint64_t n = all - i < PIECE / BLOCK ? all - i : PIECE / BLOCK;
        ok = body_read(j, b, g, from + (i - first) * BLOCK, d.p, (size_t)(n * BLOCK));
        for (uint64_t k = i; ok && k < i + n; k++) {
            uint64_t in = k / PER_BLOCK ? 1 + k / PER_BLOCK - tail : 0;
            o2n_sha256(d.p + (k - i) * BLOCK, BLOCK, five + in * BLOCK + k % PER_BLOCK * 32);
        }
        j->done += n * BLOCK;
        ok = ok && go(j);
    }
    free(d.p);
    return ok;
}

/* The RomFS section of an update of t: the files in l that do not stay in the
   title, some of them from g. */
static bool update_section(Job *j, const Image *t, const Image *g, Files *l, uint8_t *fs, Body *out)
{
    const uint8_t *tfs = section(t->title, t->section);
    const uint64_t old = blocks(t->size); /* the title's blocks */
    uint64_t at[6], size[6];
    Buf list = { 0 }, first = { 0 }, last = { 0 };
    Layout y = { 0 };
    if (level_at(tfs, 5) + old * BLOCK > end_of(t->title, ROMFS) - start_of(t->title, ROMFS) ||
        level_size(tfs, 4) < old * 32) {
        return fail(j, O2N_TUP_DAMAGED, "the title's RomFS is cut short");
    }
    if (!layout(j, l, old * BLOCK, &y)) {
        return false;
    }
    level_sizes(y.end, at, size);
    /* Of the last hash level, block 0 is new, and those from tail on. */
    const uint64_t all = blocks(y.end), lists = blocks(size[4]);
    const uint64_t tail = old / PER_BLOCK > 1 ? old / PER_BLOCK : 1;
    /* In the update: levels 1 to 4, the new blocks of 5, block 0 of the image,
       the new files and tables; then the two tables of the join. */
    const uint64_t zero_at = at[4] + (1 + (lists - tail)) * BLOCK, new_at = zero_at + BLOCK;
    const uint64_t tables = new_at + padded(y.end) - old * BLOCK;
    const uint64_t last_at = new_at + y.meta_at - old * BLOCK;
    bool ok = title_hashes(j, t, &list) && (list.n >= blocks(old * 32) * 32 ||
                                            fail(j, O2N_TUP_DAMAGED, "too few hashes")) &&
              room(j, &first, (size_t)new_at);
    if (ok) {
        out->own[0] = first.p;
        ok = body_put(j, out, 0, first.p, 0, first.n) &&
             room(j, &last, (size_t)(tables + 2 * TABLE - last_at));
    }
    for (uint32_t i = 0; ok && i < l->n; i++) {
        const File *f = &l->v[i];
        ok = f->stays || body_put(j, out, new_at + f->off - old * BLOCK, f->data, f->from, f->size);
    }
    if (ok) {
        out->own[1] = last.p;
        out->size = tables + 2 * TABLE;
        memcpy(last.p, y.img.meta, y.img.meta_size);
        ok = body_put(j, out, last_at, last.p, 0, last.n);
        j->total += (all - old) * BLOCK + out->size;
    }
    if (ok) {
        uint8_t *p = first.p, *five = p + at[4], *four = p + at[3];
        for (uint64_t b = 0; ok && b * PER_BLOCK < old; b = b ? b + 1 : tail) {
            uint8_t *q = b ? five + (1 + b - tail) * BLOCK : five;
            ok = title_block(j, t, 4, b, list.p + b * 32, q);
            if (ok && b == 0) {
                ok = title_block(j, t, 5, 0, q, p + zero_at);
                memcpy(p + zero_at, y.header, sizeof(y.header));
                o2n_sha256(p + zero_at, BLOCK, q);
            }
            uint64_t have = old - b * PER_BLOCK;
            if (have < PER_BLOCK) {
                memset(q + have * 32, 0, (size_t)(PER_BLOCK - have) * 32);
            }
        }
        ok = ok && new_hashes(j, out, g, new_at, old, all, tail, five);
        for (uint64_t b = 0; ok && b < lists; b++) {
            if (b && b < tail) {
                memcpy(four + b * 32, list.p + b * 32, 32);
            } else {
                o2n_sha256(b ? five + (1 + b - tail) * BLOCK : five, BLOCK, four + b * 32);
            }
        }
    }
    if (ok) {
        uint8_t *p = first.p, *t1 = last.p + (tables - last_at), *t2 = t1 + TABLE;
        for (int k = 2; k >= 0; k--) {
            hash_blocks(p + at[k + 1], size[k + 1], p + at[k]);
        }
        Part v[8];
        uint32_t n = 0;
        part_add(v, &n, 0, 0, 1);
        if (tail > 1) {
            part_add(v, &n, at[4] + BLOCK, level_at(tfs, 4) + BLOCK, 0);
        }
        part_add(v, &n, at[4] + tail * BLOCK, at[4] + BLOCK, 1);
        if (old > 1) {
            part_add(v, &n, at[5] + BLOCK, level_at(tfs, 5) + BLOCK, 0);
        }
        part_add(v, &n, at[5] + old * BLOCK, new_at, 1);
        table_write(t1, n, at[5] + padded(y.end));
        for (uint32_t i = 0; i < n; i++) {
            uint8_t *e = t1 + NODE + 0x10 + 0x14 * i;
            o2n_wr64(e, v[i].at);
            o2n_wr64(e + 8, v[i].off);
            o2n_wr32(e + 16, v[i].update);
        }
        /* One counter for all of it. */
        table_write(t2, 1, tables + TABLE);
        o2n_wr32(t2 + NODE + 0x1C, GENERATION);
        romfs_head(fs, at, size, p);
        fs[4] = JOINED;
        table_head(fs + 0x100, tables, n);
        table_head(fs + 0x120, tables + TABLE, 1);
        o2n_wr32(fs + 0x140, GENERATION);
    }
    o2n_romfs_free(&y.img);
    free(list.p);
    return ok;
}

/* packed.ini with the new version, the stamp of the new game.ini ("": it
   stays), and the build of the title the update is for (NULL: a title without
   one). was: gets the old version. */
static bool new_ini(Job *j, const char *old, size_t n, const char *stamp, const char *build,
                    Buf *out, char was[32])
{
    bool runtime = false, update = false, stamped = false;
    if (!room(j, out, n + 256)) {
        return false;
    }
    char *p = (char *)out->p;
    size_t at = 0;
    for (const char *s = old, *end = old + n; s < end;) {
        const char *nl = memchr(s, '\n', (size_t)(end - s));
        size_t len = nl ? (size_t)(nl + 1 - s) : (size_t)(end - s);
        if (len >= 7 && !memcmp(s, "runtime", 7)) {
            if (!runtime) {
                char line[64];
                snprintf(line, sizeof(line), "%.*s", (int)(len < 63 ? len : 63), s);
                if (sscanf(line, "runtime = %31[0-9.]", was) != 1) {
                    was[0] = 0;
                }
                at += (size_t)snprintf(p + at, 64, "runtime = %.40s\n", j->in->built);
            }
            runtime = true;
        } else if (stamp[0] && len >= 6 && !memcmp(s, "stamp ", 6)) {
            if (!stamped) {
                at += (size_t)snprintf(p + at, 64, "stamp = %s\n", stamp);
            }
            stamped = true;
        } else {
            update = update || (len >= 6 && !memcmp(s, "update", 6));
            memcpy(p + at, s, len);
            at += len;
            if (!nl) {
                p[at++] = '\n';
            }
        }
        s += len;
    }
    if (!runtime) {
        at += (size_t)snprintf(p + at, 64, "runtime = %.40s\n", j->in->built);
    }
    if (!update && build) {
        at += (size_t)snprintf(p + at, 64, "update = %.*s\n", O2N_PACKED_STAMP_LEN, build);
    }
    out->n = at;
    return true;
}

/* All of an NSP that is made. */
struct O2nTup {
    Job j;
    O2nTupIn in;
    O2nTupCrypto c;
    Nca title, before, control;
    Image was; /* the RomFS of the title as it is installed */
    Files files;
    Buf ini, head; /* its packed.ini; the NSP's list of files */
    const void *patches; /* its new game.ini; NULL: it keeps its own */
    size_t patches_size;
    char was_by[32]; /* the version in the packed.ini before */
    Content part[3];
    uint64_t at[4]; /* the parts in the NSP, and its end */
};

/* The value of an ini's "key = value", the last one of the key, or "". */
static void ini_value(const char *ini, size_t n, const char *key, char *out, size_t outsz)
{
    const size_t k = strlen(key);
    out[0] = 0;
    for (const char *s = ini, *end = ini + n; s < end;) {
        const char *nl = memchr(s, '\n', (size_t)(end - s));
        size_t len = (size_t)((nl ? nl : end) - s);
        if (len > k + 3 && !memcmp(s, key, k) && !memcmp(s + k, " = ", 3)) {
            snprintf(out, outsz, "%.*s", (int)(len - k - 3), s + k + 3);
        }
        s += len + 1;
    }
}

/* The app's patches in place of the title's, when it has some for the same
   version of the game. stamp: what packed.ini says about them, or "". */
static bool new_patches(O2nTup *m, char stamp[O2N_PACKED_STAMP_LEN + 1])
{
    const O2nTupIn *in = m->j.in;
    File *f = file_at(&m->files, GAME_PATH);
    char version[O2N_GAME_VERSION_MAX];
    uint8_t hash[32];
    size_t n = 0;
    stamp[0] = 0;
    if (!in->patches || !f || f->size > INI_MAX) {
        return true;
    }
    if (!file_load(&m->j, &m->was, f)) {
        return false;
    }
    ini_value((const char *)f->data, (size_t)f->size, "game_version", version, sizeof(version));
    const void *p = version[0] ? in->patches(in->patches_ctx, version, &n) : NULL;
    if (!p || (n == f->size && !memcmp(p, f->data, n))) {
        return true;
    }
    o2n_sha256(p, n, hash);
    for (int i = 0; i < O2N_PACKED_STAMP_LEN / 2; i++) {
        snprintf(stamp + 2 * i, 3, "%02x", hash[i]);
    }
    m->patches = p;
    m->patches_size = n;
    return file_put(&m->j, &m->files, GAME_PATH, p, n, NULL);
}

/* The program file of an update of a packed title. */
static bool update_program(O2nTup *m, const Nca *before)
{
    Job *j = &m->j;
    Files *l = &m->files;
    Content *c = &m->part[0];
    Image t;
    if (!image_open(j, &t, &m->title, NULL, ROMFS) ||
        !image_open(j, &m->was, &m->title, before, ROMFS) || !image_files(j, &m->was, l)) {
        return false;
    }
    /* What the title holds stays there: an update puts nothing of its own
       before the title's end. */
    const uint64_t old = blocks(t.size) * BLOCK;
    for (uint32_t i = 0; i < l->n; i++) {
        l->v[i].stays = l->v[i].from < old;
    }
    File *ini = file_at(l, INI_PATH), *build = file_at(l, BUILD_PATH);
    if (!ini || ini->size > 0x10000 || file_at(l, DUMP_PATH)) {
        return fail(j, O2N_TUP_OTHER, ini ? "a title that saves modules" : "no packed.ini");
    }
    char name[O2N_PACKED_STAMP_LEN] = "", stamp[O2N_PACKED_STAMP_LEN + 1];
    const bool named = build && build->size >= sizeof(name);
    if (!file_load(j, &m->was, ini) ||
        (named && !image_read(j, &m->was, build->from, name, sizeof(name))) ||
        !new_patches(m, stamp) ||
        !new_ini(j, (const char *)ini->data, (size_t)ini->size, stamp, named ? name : NULL,
                 &m->ini, m->was_by) ||
        !file_put(j, l, INI_PATH, m->ini.p, m->ini.n, NULL) ||
        !file_put(j, l, NRO_PATH, j->in->app, j->in->app_size, NULL) ||
        !exefs_section(j, &m->title, c)) {
        return false;
    }
    j->total = HEADER + c->body[EXEFS].size;
    return update_section(j, &t, &m->was, l, c->fs[ROMFS], &c->body[ROMFS]) &&
           content_make(j, &m->title, PROGRAM, j->in->title_id, &m->was, c);
}

/* --- The rest of the title --------------------------------------------------------- */

/* A title without O2N_PARTS_NAME gets one that names the version that made
   it: the game's parts stay as they are. */
static size_t parts_text(const O2nTup *m, const File *version, char *out, size_t outsz)
{
    char was[32] = "";
    if (m->was_by[0]) {
        o2n_strlcpy(was, m->was_by, sizeof(was));
    } else if (version) {
        snprintf(was, sizeof(was), "%.*s", (int)(version->size < 31 ? version->size : 31),
                 (const char *)version->data);
        was[strspn(was, "0123456789.")] = 0;
    }
    return (size_t)snprintf(out, outsz, "before = %s\n", was[0] ? was : O2N_BUILT_LAST_WITHOUT);
}

/* The name and icon, with the new version beside them. */
static bool control(O2nTup *m)
{
    Job *j = &m->j;
    const O2nTupIn *in = j->in;
    char version[48], parts[64];
    size_t n = 0;
    Files l = { 0 };
    Image g;
    Buf made = { 0 };
    Content *c = &m->part[1];
    bool ok = nca_open(j, &m->control, in->up_control.size ? &in->up_control : &in->control,
                       CONTROL) &&
              image_open(j, &g, &m->control, NULL, 0) && image_files(j, &g, &l);
    for (uint32_t i = 0; ok && i < l.n; i++) {
        ok = (l.v[i].size < 16u << 20 || fail(j, O2N_TUP_OTHER, "a large icon")) &&
             file_load(j, &g, &l.v[i]);
    }
    if (ok && !file_at(&l, PARTS_PATH)) {
        n = parts_text(m, file_at(&l, VERSION_PATH), parts, sizeof(parts));
    }
    int len = snprintf(version, sizeof(version), "%.40s\n", in->built);
    ok = ok && (!n || file_put(j, &l, PARTS_PATH, parts, n, NULL)) &&
         file_put(j, &l, VERSION_PATH, version, (size_t)len, NULL) &&
         (!m->ini.p || file_put(j, &l, INI_PATH, m->ini.p, m->ini.n, NULL)) &&
         (!m->patches || file_put(j, &l, GAME_PATH, m->patches, m->patches_size, NULL)) &&
         romfs_section(j, &l, c->fs[0], &made) && body_of(j, &c->body[0], made) &&
         content_make(j, &m->control, CONTROL, in->title_id, NULL, c);
    files_free(&l);
    return ok;
}

/* The list of the title's files, and of whose update it is. */
static bool meta(O2nTup *m, bool update)
{
    static const uint8_t kind[2] = { 1, 3 }; /* program, control */
    Job *j = &m->j;
    const O2nTupIn *in = j->in;
    const uint64_t tid = in->title_id + (update ? O2N_NSP_UPDATE_ID : 0);
    const size_t ext = update ? 0x18 : 0x10;
    uint8_t d[0x20 + 0x18 + 2 * 0x38 + 0x20] = { 0 };
    char name[48];
    Buf made = { 0 };
    o2n_wr64(d, tid);
    o2n_wr32(d + 8, update ? in->version : 0);
    d[0xC] = update ? O2N_NSP_UPDATE : O2N_NSP_TITLE;
    d[0xE] = (uint8_t)ext;
    d[0x10] = 2;
    o2n_wr64(d + 0x20, update ? in->title_id : in->title_id + O2N_NSP_UPDATE_ID);
    if (update) {
        memcpy(d + 0x30, in->program_id, 8); /* the build it fits (o2n/nsp_install.h) */
    }
    for (int i = 0; i < 2; i++) {
        const Content *c = &m->part[i];
        uint8_t *r = d + 0x20 + ext + 0x38 * i;
        memcpy(r, c->hash, 32);
        memcpy(r + 0x20, c->hash, 16);
        for (int b = 0; b < 6; b++) {
            r[0x30 + b] = (uint8_t)(c->size >> (8 * b));
        }
        r[0x36] = kind[i];
    }
    snprintf(name, sizeof(name), "%s_%016llx.cnmt", update ? "Patch" : "Application",
             (unsigned long long)tid);
    const Piece v = { name, d, 0x20 + ext + 2 * 0x38 + 0x20 };
    Content *c = &m->part[2];
    return pfs0_section(j, &v, 1, 0x1000, c->fs[0], &made) && body_of(j, &c->body[0], made) &&
           content_make(j, &m->title, META, tid, NULL, c);
}

/* The NSP's list of files: each is named after its hash. */
static bool list(O2nTup *m)
{
    enum { N = 3, EACH = 48 };
    const size_t names = 0x10 + 0x18 * N, head = up(names + N * EACH, 0x20);
    if (!room(&m->j, &m->head, head)) {
        return false;
    }
    uint8_t *h = m->head.p;
    memcpy(h, "PFS0", 4);
    o2n_wr32(h + 4, N);
    o2n_wr32(h + 8, (uint32_t)(head - names));
    m->at[0] = head;
    for (int i = 0; i < N; i++) {
        char *name = (char *)h + names + EACH * i;
        for (int b = 0; b < 16; b++) {
            snprintf(name + 2 * b, 3, "%02x", m->part[i].hash[b]);
        }
        strcpy(name + 32, i == 2 ? ".cnmt.nca" : ".nca");
        o2n_wr64(h + 0x10 + 0x18 * i, m->at[i] - head);
        o2n_wr64(h + 0x18 + 0x18 * i, m->part[i].size);
        o2n_wr32(h + 0x20 + 0x18 * i, (uint32_t)(EACH * i));
        m->at[i + 1] = m->at[i] + m->part[i].size;
    }
    return true;
}

void o2n_tup_free(O2nTup *m)
{
    if (m) {
        for (int i = 0; i < 3; i++) {
            content_free(&m->part[i]);
        }
        files_free(&m->files);
        free(m->was.part);
        free(m->ini.p);
        free(m->head.p);
        free(m->j.piece);
        free(m->j.check);
        free(m);
    }
}

O2nTupEnd o2n_tup_make(const O2nTupIn *in, const O2nTupCrypto *crypto, O2nTup **out, char *why,
                       size_t whysz)
{
    O2nTup *m = calloc(1, sizeof(*m));
    *out = NULL;
    why[0] = 0;
    if (!m || !(m->j.piece = malloc(PIECE + 32)) ||
        !(m->j.check = malloc(PIECE + PER_PIECE * 32))) {
        o2n_tup_free(m);
        snprintf(why, whysz, "no memory");
        return O2N_TUP_MEMORY;
    }
    m->in = *in;
    m->c = *crypto;
    static const uint8_t any[sizeof(in->up_for)];
    if (memcmp(in->up_for, any, sizeof(any)) != 0 &&
        memcmp(in->up_for, in->program_id, sizeof(any)) != 0) {
        m->in.up_program = m->in.up_control = (O2nTupFile){ 0 };
    }
    Job *j = &m->j;
    j->in = &m->in, j->c = &m->c, j->why = why, j->whysz = whysz;
    bool ok = nca_open(j, &m->title, &m->in.program, PROGRAM);
    const bool packed = ok && end_of(&m->title, ROMFS) != 0;
    const bool again = packed && m->in.up_program.size != 0;
    ok = ok && (!again || nca_open(j, &m->before, &m->in.up_program, PROGRAM)) &&
         (packed ? update_program(m, again ? &m->before : NULL)
                 : exefs_section(j, &m->title, &m->part[0]) &&
                       content_make(j, &m->title, PROGRAM, in->title_id, NULL, &m->part[0])) &&
         control(m) && meta(m, packed) && list(m);
    O2nTupEnd end = j->end;
    m->in.go = NULL; /* only until here */
    if (ok) {
        *out = m;
    } else {
        o2n_tup_free(m);
    }
    return end;
}

uint64_t o2n_tup_size(const O2nTup *m)
{
    return m->at[3];
}

bool o2n_tup_read(O2nTup *m, uint64_t off, void *buf, size_t n)
{
    char why[160];
    m->j.end = O2N_TUP_OK;
    m->j.why = why, m->j.whysz = sizeof(why);
    if (off > m->at[3] || n > m->at[3] - off) {
        return false;
    }
    for (uint8_t *p = buf; n;) {
        size_t k = n;
        if (off < m->head.n) {
            k = n < m->head.n - off ? n : (size_t)(m->head.n - off);
            memcpy(p, m->head.p + off, k);
        } else {
            int i = off >= m->at[2] ? 2 : off >= m->at[1];
            k = n < m->at[i + 1] - off ? n : (size_t)(m->at[i + 1] - off);
            if (!content_read(&m->j, &m->part[i], &m->was, off - m->at[i], p, k)) {
                return false;
            }
        }
        p += k, off += k, n -= k;
    }
    return true;
}

uint32_t o2n_tup_version(uint64_t now, uint32_t installed)
{
    const uint64_t since = 1767225600; /* 2026 */
    uint64_t t = now > since ? now - since : 0, days = t / 86400;
    uint32_t v = days > 0x7fff ? 0 : (uint32_t)(days << 16 | t % 86400 / 2);
    return v > installed ? v : installed + 1;
}

void o2n_tup_words(O2nTupEnd end, const char **what, const char **todo)
{
    static const char *const words[][2] = {
        [O2N_TUP_OK] = { "", "" },
        [O2N_TUP_STOPPED] = { "Update cancelled", "" },
        [O2N_TUP_CONSOLE] = { "The console refused to read the title",
                              "Build the title again on the computer." },
        [O2N_TUP_OTHER] = { "This title can't be updated here",
                            "Build it again on the computer." },
        [O2N_TUP_DAMAGED] = { "The installed title is damaged", "Install it again." },
        [O2N_TUP_MEMORY] = { "Not enough memory for the update",
                             "Close the app, then try again." },
        [O2N_TUP_KEYS] = { "The console keys don't open this title",
                           "Choose another prod.keys under System > Console keys." },
    };
    size_t k = (size_t)end < sizeof(words) / sizeof(words[0]) ? (size_t)end : O2N_TUP_CONSOLE;
    *what = words[k][0];
    *todo = words[k][1];
}

/* --- The signature -------------------------------------------------------------------- */

/* The loader checks a program's second signature with the key in its own
   main.npdm, so any key pair does and none protects anything. This one needs
   no stored key: the modulus N = 2^2048 - 1942289 is a prime, so its private
   exponent follows from it. */
#define SMALL 1942289u /* 2^2048 - N */
#define EXPONENT 65537u
#define LIMBS 32
__extension__ typedef unsigned __int128 Wide;

static bool add_small(uint64_t r[LIMBS], uint64_t v)
{
    for (int i = 0; i < LIMBS && v; i++) {
        r[i] += v;
        v = r[i] < v;
    }
    return v != 0;
}

/* r = a * b mod N. */
static void times(uint64_t r[LIMBS], const uint64_t a[LIMBS], const uint64_t b[LIMBS])
{
    uint64_t t[2 * LIMBS] = { 0 }, high = 0, was[LIMBS];
    for (int i = 0; i < LIMBS; i++) {
        uint64_t c = 0;
        for (int k = 0; k < LIMBS; k++) {
            Wide w = (Wide)a[i] * b[k] + t[i + k] + c;
            t[i + k] = (uint64_t)w;
            c = (uint64_t)(w >> 64);
        }
        t[i + LIMBS] = c;
    }
    /* 2^2048 is SMALL more than a multiple of N. */
    for (int i = 0; i < LIMBS; i++) {
        Wide w = (Wide)t[i + LIMBS] * SMALL + t[i] + high;
        r[i] = (uint64_t)w;
        high = (uint64_t)(w >> 64);
    }
    if (add_small(r, high * SMALL)) {
        add_small(r, SMALL);
    }
    memcpy(was, r, sizeof(was));
    if (!add_small(r, SMALL)) { /* below N already */
        memcpy(r, was, sizeof(was));
    }
}

void o2n_tup_modulus(uint8_t out[256])
{
    memset(out, 0xff, 256);
    uint32_t low = 0u - SMALL;
    for (int i = 0; i < 4; i++) {
        out[255 - i] = (uint8_t)(low >> (8 * i));
    }
}

/* m^d mod N, big endian, d the inverse of EXPONENT modulo N - 1: with a k that
   makes it whole, (k * (N - 1) + 1) / EXPONENT. */
static void private_power(uint8_t m[256])
{
    uint32_t phi[64], d[64], k = 1, rest = 0;
    uint64_t base[LIMBS], r[LIMBS] = { 1 }, carry = 1;
    memset(phi, 0xff, sizeof(phi));
    phi[0] = 0u - SMALL - 1;
    for (int i = 63; i >= 0; i--) {
        rest = (uint32_t)(((uint64_t)rest << 32 | phi[i]) % EXPONENT);
    }
    while (((uint64_t)k * rest + 1) % EXPONENT != 0) {
        k++;
    }
    for (int i = 0; i < 64; i++) {
        carry += (uint64_t)phi[i] * k;
        d[i] = (uint32_t)carry;
        carry >>= 32;
    }
    for (int i = 63; i >= 0; i--) {
        carry = carry << 32 | d[i];
        d[i] = (uint32_t)(carry / EXPONENT);
        carry %= EXPONENT;
    }
    for (int i = 0; i < LIMBS; i++) {
        base[i] = 0;
        for (int b = 0; b < 8; b++) {
            base[i] |= (uint64_t)m[255 - 8 * i - b] << (8 * b);
        }
    }
    for (int i = 2047; i >= 0; i--) {
        times(r, r, r);
        if (d[i / 32] >> (i % 32) & 1) {
            times(r, r, base);
        }
    }
    for (int i = 0; i < 256; i++) {
        m[255 - i] = (uint8_t)(r[i / 8] >> (8 * (i % 8)));
    }
}

void o2n_tup_sign(const void *data, size_t n, uint8_t sig[256])
{
    enum { HASH = 32, SALT = 32, MASKED = 256 - HASH - 1 };
    uint8_t t[8 + HASH + SALT] = { 0 }, seed[HASH + 4] = { 0 }, mask[HASH];
    memset(sig, 0, 256);
    o2n_sha256(data, n, t + 8);
    o2n_sha256(t + 8, HASH, t + 8 + HASH); /* any salt does */
    o2n_sha256(t, sizeof(t), sig + MASKED);
    sig[255] = 0xBC;
    sig[MASKED - SALT - 1] = 1;
    memcpy(sig + MASKED - SALT, t + 8 + HASH, SALT);
    memcpy(seed, sig + MASKED, HASH);
    for (int i = 0; i < MASKED; i++) {
        if (i % HASH == 0) {
            seed[HASH + 3] = (uint8_t)(i / HASH);
            o2n_sha256(seed, sizeof(seed), mask);
        }
        sig[i] ^= mask[i % HASH];
    }
    sig[0] &= 0x7f;
    private_power(sig);
}
