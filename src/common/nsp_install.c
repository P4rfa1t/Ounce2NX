/* Installing an NSP (o2n/nsp_install.h). */
#include "o2n/nsp_install.h"
#include "aligned.h"

#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "o2n/codec.h"

#define FILES_MAX 512
#define NAMES_MAX 0x10000u
#define CNMT_MAX 0x8000u /* an update's can be longer: only its end is cut */
#define EXTENDED_MAX (4u << 20)
#define TICKET_MAX 0x4000u
#define PIECE (4u << 20)
#define PIECES 4
#define META_NCA_MAX (16u << 20)

#define TITLE_EXT 0x10  /* the extended header of a title and a DLC */
#define UPDATE_EXT 0x18 /* an update's: title ID, two numbers, 8 bytes of ours */
#define CONTENT_META 0
#define CONTENT_LAST 5 /* later kinds are pieces of updates */

typedef struct {
    uint8_t id[O2N_NSP_ID];
    uint64_t at, size;
    bool nca, meta, tik, cert; /* a ticket's and its certificate's id: the same one */
    bool hashed;
    uint8_t hash[32]; /* the title's list: its whole checksum */
} File;

typedef struct {
    const O2nNspSource *src;
    const O2nNspTarget *to;
    O2nNspProgress progress;
    void *ctx;
    O2nNspEnd *end;
    uint64_t done, total;
    File file[FILES_MAX];
    uint32_t files, titles;
    bool ticketed;
    /* The title: its files in the NSP, the Meta one first. */
    O2nNspKey key;
    uint32_t part[O2N_NSP_CONTENTS];
    bool there[O2N_NSP_CONTENTS]; /* on the console before, and whole */
    bool bad[O2N_NSP_CONTENTS];   /* on the console before, but damaged */
    bool made[O2N_NSP_CONTENTS];  /* by this install */
    uint32_t parts;
    uint8_t *record;
    size_t record_size;
    uint8_t made_for[8]; /* an update: the start of its title's program ID */
} Job;

static uint16_t u16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t u32(const uint8_t *p) { return u16(p) | (uint32_t)u16(p + 2) << 16; }
static uint64_t u64le(const uint8_t *p) { return u32(p) | (uint64_t)u32(p + 4) << 32; }

static bool ends(Job *j, O2nNspKind kind, uint32_t rc, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(j->end->why, sizeof(j->end->why), fmt, ap);
    va_end(ap);
    j->end->kind = kind;
    j->end->rc = rc;
    return false;
}

static bool go(Job *j)
{
    return !j->progress || j->progress(j->ctx, j->done, j->total) ||
           ends(j, O2N_NSP_STOPPED, 0, "stopped");
}

static bool get(Job *j, uint64_t off, void *buf, size_t n)
{
    if (j->src->open(j->src->ctx, off, n) || j->src->read(j->src->ctx, buf, n)) {
        /* A stop makes the source end too. */
        return go(j) && ends(j, O2N_NSP_LINK, 0, "no data at %#llx", (unsigned long long)off);
    }
    return true;
}

/* --- The NSP ------------------------------------------------------------- */

static bool hex_id(const char *s, uint8_t *id)
{
    for (int i = 0; i < 2 * O2N_NSP_ID; i++) {
        char c = s[i];
        int v = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10
                : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (v < 0) {
            return false;
        }
        id[i / 2] = (uint8_t)(i & 1 ? id[i / 2] | v : v << 4);
    }
    return true;
}

static bool read_list(Job *j)
{
    uint8_t h[16];
    if (j->src->size < sizeof(h)) {
        return ends(j, O2N_NSP_BAD, 0, "only %llu bytes", (unsigned long long)j->src->size);
    }
    if (!get(j, 0, h, sizeof(h))) {
        return false;
    }
    uint32_t n = u32(h + 4), names = u32(h + 8);
    if (memcmp(h, "PFS0", 4) != 0 || n == 0 || n > FILES_MAX || names == 0 || names > NAMES_MAX) {
        return ends(j, O2N_NSP_BAD, 0, "no NSP header");
    }
    uint8_t *t = malloc((size_t)n * 24 + names + 1);
    if (!t) {
        return ends(j, O2N_NSP_CONSOLE, 0, "no memory");
    }
    bool ok = get(j, sizeof(h), t, (size_t)n * 24 + names);
    char *strings = (char *)t + (size_t)n * 24;
    strings[names] = 0;
    uint64_t data = sizeof(h) + (uint64_t)n * 24 + names;
    for (uint32_t i = 0; ok && i < n; i++) {
        const uint8_t *e = t + (size_t)i * 24;
        File *f = &j->file[i];
        uint64_t off = u64le(e);
        f->size = u64le(e + 8);
        uint32_t at = u32(e + 16);
        if (at >= names || data > j->src->size || off > j->src->size - data ||
            f->size > j->src->size - data - off) {
            ok = ends(j, O2N_NSP_BAD, 0, "file %u is past the end", i);
            break;
        }
        f->at = data + off;
        const char *name = strings + at;
        size_t len = strlen(name);
        if (len > 4 && !strcmp(name + len - 4, ".tik")) {
            f->tik = len == 36 && hex_id(name, f->id);
            ok = f->tik || ends(j, O2N_NSP_OTHER, 0, "a ticket that names no ID");
        } else if (len == 37 && !strcmp(name + 32, ".cert")) {
            f->cert = hex_id(name, f->id);
        } else if (len > 4 && !strcmp(name + len - 4, ".ncz")) {
            ok = ends(j, O2N_NSP_OTHER, 0, "it is compressed");
        } else if (len == 36 && !strcmp(name + 32, ".nca")) {
            f->nca = hex_id(name, f->id);
        } else if (len == 41 && !strcmp(name + 32, ".cnmt.nca")) {
            f->nca = f->meta = hex_id(name, f->id);
        }
    }
    j->files = n;
    free(t);
    return ok;
}

/* The .cnmt: what the title is made of. Fills key, part and record. */
static bool read_meta(Job *j, const uint8_t *m, size_t n)
{
    if (n < 0x20) {
        return ends(j, O2N_NSP_BAD, 0, "the title's list is cut short");
    }
    j->key.title_id = j->key.app = u64le(m);
    j->key.version = u32(m + 8);
    j->key.type = m[0xc];
    size_t ext = u16(m + 0xe), count = u16(m + 0x10), more = 0;
    bool title = j->key.type == O2N_NSP_TITLE, update = j->key.type == O2N_NSP_UPDATE;
    bool dlc = j->key.type == O2N_NSP_DLC, dlc_update = j->key.type == O2N_NSP_DLC_UPDATE;
    if (!title && !update && !dlc && !dlc_update) {
        return ends(j, O2N_NSP_OTHER, 0, "a title of the kind %#x", j->key.type);
    }
    if (u16(m + 0x12) != 0 || 0x20 + ext + count * 0x38 > n ||
        ext < (title || dlc ? TITLE_EXT : UPDATE_EXT)) {
        return ends(j, O2N_NSP_BAD, 0, "the title's list is not whole");
    }
    memset(j->made_for, 0, sizeof(j->made_for));
    if (update) {
        j->key.app = u64le(m + 0x20);
        more = u32(m + 0x2c);
        memcpy(j->made_for, m + 0x30, sizeof(j->made_for));
        if (j->key.title_id != j->key.app + O2N_NSP_UPDATE_ID) {
            return ends(j, O2N_NSP_OTHER, 0, "an update with another title's ID");
        }
    } else if (dlc) {
        j->key.app = u64le(m + 0x20);
    } else if (dlc_update) {
        j->key.app = u64le(m + 0x28);
        more = u32(m + 0x34);
    }
    j->end->title_id = j->key.app;
    if (more > EXTENDED_MAX) {
        return ends(j, O2N_NSP_BAD, 0, "a list with %zu bytes at its end", more);
    }
    const File *meta = &j->file[j->part[0]];
    /* The console keeps room for what follows an update's list, and leaves it
       empty: only its own updater reads it. */
    free(j->record);
    uint8_t *r = j->record = calloc(1, 8 + ext + (count + 1) * 0x18 + more);
    if (!r) {
        return ends(j, O2N_NSP_CONSOLE, 0, "no memory");
    }
    r[0] = (uint8_t)ext, r[1] = (uint8_t)(ext >> 8);
    r[6] = m[0x14];
    memcpy(r + 8, m + 0x20, ext);
    uint8_t *info = r + 8 + ext;
    memcpy(info, meta->id, O2N_NSP_ID);
    for (int b = 0; b < 5; b++) {
        info[0x10 + b] = (uint8_t)(meta->size >> (8 * b));
    }
    info[0x16] = CONTENT_META;
    info += 0x18;
    for (size_t i = 0; i < count; i++) {
        const uint8_t *c = m + 0x20 + ext + i * 0x38 + 0x20;
        uint64_t size = u32(c + 0x10) | (uint64_t)c[0x14] << 32;
        if (c[0x16] > CONTENT_LAST) {
            continue;
        }
        uint32_t f = 0;
        while (f < j->files && !(j->file[f].nca && !memcmp(j->file[f].id, c, O2N_NSP_ID))) {
            f++;
        }
        if (f == j->files || j->file[f].size != size || j->file[f].meta) {
            return ends(j, O2N_NSP_BAD, 0, "a file of the title is not in the NSP");
        }
        if (j->parts == O2N_NSP_CONTENTS) {
            return ends(j, O2N_NSP_OTHER, 0, "more than %d files", O2N_NSP_CONTENTS);
        }
        memcpy(j->file[f].hash, c - 0x20, sizeof(j->file[f].hash));
        j->file[f].hashed = true;
        j->part[j->parts++] = f;
        memcpy(info, c, 0x18);
        info += 0x18;
    }
    if (j->parts < 2) {
        return ends(j, O2N_NSP_BAD, 0, "the title has no files");
    }
    r[2] = (uint8_t)j->parts; /* O2N_NSP_CONTENTS fits */
    j->record_size = (size_t)(info - r) + more;
    return true;
}

/* --- Writing ------------------------------------------------------------- */

static bool store(Job *j, uint32_t rc, const char *what)
{
    return rc == 0 || ends(j, O2N_NSP_CONSOLE, rc, "%s", what);
}

/* A file's name is its checksum; one that a tool changed keeps its name, and
   only the title's list has the new checksum. */
static bool same(O2nSha256 *sha, const File *f)
{
    uint8_t d[32];
    o2n_sha256_final(sha, d);
    return !memcmp(d, f->id, O2N_NSP_ID) || (f->hashed && !memcmp(d, f->hash, sizeof(d)));
}

static bool whole(Job *j, O2nSha256 *sha, const File *f)
{
    return same(sha, f) || ends(j, O2N_NSP_BAD, 0, "a file differs from its checksum");
}

/* Whether a file is on the console already, and whole. A damaged one is
   written again: that is what installing the same title again is for. */
static bool look(Job *j, uint32_t i, uint8_t *buf, size_t cap)
{
    const File *f = &j->file[j->part[i]];
    bool has = false;
    if (!store(j, j->to->has(j->to->ctx, f->id, &has), "has")) {
        return false;
    }
    if (!has) {
        return true;
    }
    O2nSha256 sha;
    o2n_sha256_init(&sha);
    for (uint64_t off = 0; off < f->size && !j->bad[i];) {
        size_t n = f->size - off < cap ? (size_t)(f->size - off) : cap;
        if (!go(j)) {
            return false;
        }
        j->bad[i] = j->to->read(j->to->ctx, f->id, off, buf, n) != 0;
        o2n_sha256_update(&sha, buf, n);
        if (j->src->have) {
            j->src->have(j->src->ctx, f->at + off, n);
        }
        off += n;
        j->done += i ? n : 0;
    }
    j->bad[i] = !same(&sha, f) || j->bad[i];
    j->there[i] = !j->bad[i];
    return true;
}

/* What was written becomes the content file. */
static bool commit(Job *j, uint32_t i)
{
    const uint8_t *id = j->file[j->part[i]].id;
    if (j->bad[i]) {
        j->to->erase(j->to->ctx, 0, id); /* it can be gone already */
    }
    j->made[i] = store(j, j->to->commit(j->to->ctx, id), "commit");
    return j->made[i];
}

/* The Meta file: small, and needed to know the rest. */
static bool put_meta(Job *j)
{
    const File *f = &j->file[j->part[0]];
    if (f->size == 0 || f->size > META_NCA_MAX) {
        return ends(j, O2N_NSP_BAD, 0, "the title's list has %llu bytes",
                    (unsigned long long)f->size);
    }
    uint8_t *b = malloc((size_t)f->size);
    if (!b) {
        return ends(j, O2N_NSP_CONSOLE, 0, "no memory");
    }
    if (!look(j, 0, b, (size_t)f->size) || j->there[0]) {
        free(b);
        return j->there[0];
    }
    O2nSha256 sha;
    o2n_sha256_init(&sha);
    bool ok = get(j, f->at, b, (size_t)f->size);
    if (ok) {
        o2n_sha256_update(&sha, b, (size_t)f->size);
        ok = whole(j, &sha, f) && store(j, j->to->begin(j->to->ctx, f->id, f->size), "begin");
    }
    if (ok) {
        ok = store(j, j->to->write(j->to->ctx, f->id, 0, b, (size_t)f->size), "write") &&
             commit(j, 0);
        if (!ok) {
            j->to->discard(j->to->ctx, f->id);
        }
    }
    free(b);
    return ok;
}

/* The tickets, all that the NSP has. */
static bool put_tickets(Job *j)
{
    uint8_t *b = malloc(2 * TICKET_MAX);
    bool ok = b || ends(j, O2N_NSP_CONSOLE, 0, "no memory");
    for (uint32_t i = 0; ok && i < j->files; i++) {
        const File *t = &j->file[i], *c = NULL;
        if (!t->tik) {
            continue;
        }
        for (uint32_t k = 0; k < j->files; k++) {
            if (j->file[k].cert && !memcmp(j->file[k].id, t->id, O2N_NSP_ID)) {
                c = &j->file[k];
            }
        }
        for (uint32_t k = 0; !c && k < j->files; k++) {
            c = j->file[k].cert ? &j->file[k] : NULL; /* the same for most tickets */
        }
        if (!c || !t->size || !c->size || t->size > TICKET_MAX || c->size > TICKET_MAX) {
            ok = ends(j, O2N_NSP_BAD, 0, "a ticket without its certificate");
            break;
        }
        ok = get(j, t->at, b, (size_t)t->size) &&
             get(j, c->at, b + TICKET_MAX, (size_t)c->size) &&
             store(j, j->to->ticket(j->to->ctx, b, (size_t)t->size, b + TICKET_MAX,
                                    (size_t)c->size), "ticket");
    }
    free(b);
    j->ticketed = ok;
    return ok;
}

/* The files' data: read on a thread of its own while the last piece is
   written, as both wait most of the time. */
typedef struct {
    Job *j;
    pthread_mutex_t lock;
    pthread_cond_t moved;
    uint8_t *piece[PIECES];
    size_t len[PIECES];
    uint32_t filled, taken; /* pieces so far */
    bool stop, broken;
} Pipe;

static void *fill(void *arg)
{
    Pipe *p = arg;
    Job *j = p->j;
    for (uint32_t i = 1; i < j->parts; i++) {
        const File *f = &j->file[j->part[i]];
        if (j->there[i]) {
            continue;
        }
        bool bad = f->size && j->src->open(j->src->ctx, f->at, f->size);
        for (uint64_t off = 0; off < f->size; off += PIECE) {
            size_t n = f->size - off < PIECE ? (size_t)(f->size - off) : PIECE;
            pthread_mutex_lock(&p->lock);
            while (!p->stop && p->filled - p->taken == PIECES) {
                pthread_cond_wait(&p->moved, &p->lock);
            }
            bool stop = p->stop;
            uint32_t k = p->filled % PIECES;
            pthread_mutex_unlock(&p->lock);
            if (stop) {
                return NULL;
            }
            bad = bad || j->src->read(j->src->ctx, p->piece[k], n);
            pthread_mutex_lock(&p->lock);
            p->len[k] = n;
            p->broken = bad;
            p->filled += !bad;
            pthread_cond_broadcast(&p->moved);
            pthread_mutex_unlock(&p->lock);
            if (bad) {
                return NULL;
            }
        }
    }
    return NULL;
}

/* The next piece, waiting for it. */
static bool take(Pipe *p, uint8_t **data, size_t *n)
{
    pthread_mutex_lock(&p->lock);
    while (p->filled == p->taken && !p->broken) {
        pthread_cond_wait(&p->moved, &p->lock);
    }
    bool ok = p->filled != p->taken;
    *data = p->piece[p->taken % PIECES];
    *n = p->len[p->taken % PIECES];
    pthread_mutex_unlock(&p->lock);
    return ok;
}

static void give_back(Pipe *p)
{
    pthread_mutex_lock(&p->lock);
    p->taken++;
    pthread_cond_broadcast(&p->moved);
    pthread_mutex_unlock(&p->lock);
}

static bool put_file(Job *j, Pipe *p, uint32_t i)
{
    const File *f = &j->file[j->part[i]];
    const O2nNspTarget *to = j->to;
    O2nSha256 sha;
    o2n_sha256_init(&sha);
    if (!store(j, to->begin(to->ctx, f->id, f->size), "begin")) {
        return false;
    }
    bool ok = true;
    for (uint64_t off = 0; ok && off < f->size;) {
        uint8_t *d;
        size_t n;
        if (!take(p, &d, &n)) {
            ok = go(j) && ends(j, O2N_NSP_LINK, 0, "no data at %#llx",
                               (unsigned long long)(f->at + off));
            break;
        }
        o2n_sha256_update(&sha, d, n);
        ok = store(j, to->write(to->ctx, f->id, off, d, n), "write");
        give_back(p);
        off += n;
        j->done += n;
        ok = ok && go(j);
    }
    ok = ok && whole(j, &sha, f) && commit(j, i);
    if (!ok) {
        to->discard(to->ctx, f->id);
    }
    return ok;
}

static bool put_files(Job *j)
{
    Pipe p = { .j = j };
    pthread_t t;
    bool ok = true;
    for (int i = 0; i < PIECES; i++) {
        /* Whole pages: the USB service takes no others. */
        ok = (p.piece[i] = o2n_aligned_alloc(0x1000, PIECE)) != NULL && ok;
    }
    pthread_mutex_init(&p.lock, NULL);
    pthread_cond_init(&p.moved, NULL);
    if (!ok || pthread_create(&t, NULL, fill, &p) != 0) {
        ok = ends(j, O2N_NSP_CONSOLE, 0, "no memory");
    } else {
        for (uint32_t i = 1; ok && i < j->parts; i++) {
            ok = j->there[i] || put_file(j, &p, i);
        }
        pthread_mutex_lock(&p.lock);
        p.stop = true;
        pthread_cond_broadcast(&p.moved);
        pthread_mutex_unlock(&p.lock);
        pthread_join(t, NULL);
    }
    pthread_cond_destroy(&p.moved);
    pthread_mutex_destroy(&p.lock);
    for (int i = 0; i < PIECES; i++) {
        o2n_aligned_free(p.piece[i]);
    }
    return ok;
}

/* --- The title before ---------------------------------------------------- */

/* A file the new title has on the console: it stays. */
static bool in_new(const Job *j, const uint8_t *id)
{
    for (uint32_t i = 0; i < j->parts; i++) {
        if ((j->there[i] || j->made[i]) && !memcmp(j->file[j->part[i]].id, id, O2N_NSP_ID)) {
            return true;
        }
    }
    return false;
}

/* Whether another title has the file too. Without an answer it counts as
   such. */
static bool shared(Job *j, const O2nNspOld *o)
{
    bool is = true;
    return j->to->named(j->to->ctx, o->storage, o->id, &is) != 0 || is;
}

/* Erases the old files, or only those no record names. The old title's record
   is gone before its files go. What does not go stays for the next install,
   which finds it again. */
static void sweep(Job *j, O2nNspOld *old, uint32_t n, bool strays)
{
    for (uint32_t i = 0; i < n; i++) {
        O2nNspOld *o = &old[i];
        if (o->size && (o->stray || !strays) && !(o->here && in_new(j, o->id)) &&
            !shared(j, o) && j->to->erase(j->to->ctx, o->storage, o->id) == 0) {
            j->end->freed += o->size;
            o->size = 0;
        }
    }
}

/* Whether an update is for the title that is installed. */
static bool fits(Job *j)
{
    static const uint8_t any[sizeof(j->made_for)]; /* not one of ours */
    uint8_t id[O2N_NSP_ID] = { 0 };
    bool there = false;
    if (!memcmp(j->made_for, any, sizeof(any))) {
        return true; /* its title can be on a cartridge */
    }
    if (!store(j, j->to->program(j->to->ctx, j->key.app, id, &there), "program")) {
        return false;
    }
    if (!there) {
        return ends(j, O2N_NSP_ALONE, 0, "its title is not installed");
    }
    return !memcmp(j->made_for, id, sizeof(any)) ||
           ends(j, O2N_NSP_APART, 0, "an update of another build of the title");
}

static bool read_title(Job *j)
{
    const O2nNspTarget *to = j->to;
    uint8_t *meta = malloc(CNMT_MAX);
    size_t got = 0;
    bool ok = meta || ends(j, O2N_NSP_CONSOLE, 0, "no memory");
    ok = ok && put_meta(j) &&
         store(j, to->meta(to->ctx, j->file[j->part[0]].id, meta, CNMT_MAX, &got), "meta") &&
         read_meta(j, meta, got);
    free(meta);
    return ok;
}

/* One of the NSP's titles: the one of its Meta file. */
static bool install_title(Job *j, O2nNspOld *old, uint32_t file)
{
    const O2nNspTarget *to = j->to;
    memset(j->there, 0, sizeof(j->there));
    memset(j->bad, 0, sizeof(j->bad));
    memset(j->made, 0, sizeof(j->made));
    j->part[0] = file;
    j->parts = 1;
    if (!read_title(j)) {
        return false;
    }
    if (to->busy(to->ctx, j->end->title_id)) {
        return ends(j, O2N_NSP_RUNS, 0, "the title runs");
    }
    if (j->key.type == O2N_NSP_UPDATE && !fits(j)) {
        return false;
    }
    uint64_t need = O2N_NSP_ROOM, room = 0, back = 0;
    uint8_t *buf = o2n_aligned_alloc(0x1000, PIECE);
    bool ok = buf || ends(j, O2N_NSP_CONSOLE, 0, "no memory");
    for (uint32_t i = 1; j->titles == 1 && i < j->parts; i++) {
        j->total += j->file[j->part[i]].size;
    }
    for (uint32_t i = 1; ok && i < j->parts; i++) {
        uint64_t before = j->done;
        ok = look(j, i, buf, PIECE);
        j->done = j->there[i] ? j->done : before;
        need += j->there[i] ? 0 : j->file[j->part[i]].size;
    }
    o2n_aligned_free(buf);
    if (!ok || (!j->ticketed && !put_tickets(j))) {
        return false;
    }
    uint32_t n = 0;
    if (!store(j, to->old(to->ctx, &j->key, old, O2N_NSP_OLD_MAX, &n), "old")) {
        return false;
    }
    sweep(j, old, n, true);
    if (!store(j, to->room(to->ctx, &room), "room")) {
        return false;
    }
    for (uint32_t i = 0; !j->src->from_old && i < n; i++) {
        back += old[i].here && !in_new(j, old[i].id) ? old[i].size : 0;
    }
    if (room < need) {
        if (room + back < need) {
            j->end->need = need;
            j->end->room = room + back;
            return ends(j, O2N_NSP_FULL, 0, "needs %llu bytes, %llu are free",
                        (unsigned long long)need, (unsigned long long)room);
        }
        if (!go(j) || !store(j, to->unrecord(to->ctx, &j->key, true), "unrecord")) {
            return false;
        }
        j->end->old_gone = true;
        sweep(j, old, n, false);
    }
    if (!put_files(j) ||
        !store(j, to->record(to->ctx, &j->key, j->record, j->record_size), "record")) {
        return false;
    }
    /* From here on the new title is the installed one. */
    j->end->old_gone = false;
    if (to->unrecord(to->ctx, &j->key, false) == 0) {
        sweep(j, old, n, false);
    }
    return true;
}

/* After an install that ended early: no record names what it wrote. */
static void undo(Job *j)
{
    const O2nNspTarget *to = j->to;
    for (uint32_t i = 0; i < j->parts; i++) {
        /* One that took a damaged one's place is the older title's. */
        if (j->made[i] && (!j->bad[i] || j->end->old_gone)) {
            bool has = false;
            if (to->has(to->ctx, j->file[j->part[i]].id, &has) == 0 && has) {
                to->erase(to->ctx, 0, j->file[j->part[i]].id);
            }
        }
    }
}

/* All titles of the NSP, one after the other: a game, its update and its DLC
   can be in one file. */
static bool install(Job *j, O2nNspOld *old)
{
    if (!read_list(j)) {
        return false;
    }
    uint64_t all = 0;
    for (uint32_t i = 0; i < j->files; i++) {
        j->titles += j->file[i].meta;
        all += j->file[i].nca && !j->file[i].meta ? j->file[i].size : 0;
    }
    if (!j->titles) {
        return ends(j, O2N_NSP_BAD, 0, "no title in it");
    }
    j->total = j->titles > 1 ? all : 0;
    for (uint32_t i = 0; i < j->files; i++) {
        if (j->file[i].meta && !install_title(j, old, i)) {
            undo(j);
            return false;
        }
    }
    return true;
}

O2nNspKind o2n_nsp_install(const O2nNspSource *src, const O2nNspTarget *to, O2nNspProgress progress,
                           void *ctx, O2nNspEnd *end)
{
    memset(end, 0, sizeof(*end));
    Job *j = calloc(1, sizeof(*j));
    O2nNspOld *old = calloc(O2N_NSP_OLD_MAX, sizeof(*old));
    if (!j || !old) {
        free(j);
        free(old);
        end->kind = O2N_NSP_CONSOLE;
        return end->kind;
    }
    j->src = src, j->to = to, j->progress = progress, j->ctx = ctx, j->end = end;
    install(j, old);
    free(j->record);
    free(old);
    free(j);
    return end->kind;
}

/* --- Words ---------------------------------------------------------------- */

static void gib(char out[24], uint64_t b)
{
    double v = (double)b / (1u << 30);
    snprintf(out, 24, v < 10 ? "%.1f GiB" : "%.0f GiB", v);
}

void o2n_nsp_words(const O2nNspEnd *end, char *what, size_t whatsz, char *todo, size_t todosz)
{
    const char *gone = end->old_gone ? "The old version is already removed. Install again." : "";
    char a[24];
    snprintf(todo, todosz, "%s", gone);
    switch (end->kind) {
    case O2N_NSP_OK:
        snprintf(what, whatsz, "Installed");
        if (end->freed) {
            gib(a, end->freed);
            snprintf(todo, todosz, "Old version removed (%s)", a);
        }
        break;
    case O2N_NSP_STOPPED:
        snprintf(what, whatsz, "Install stopped");
        break;
    case O2N_NSP_LINK:
        snprintf(what, whatsz, "The connection was lost");
        if (!gone[0]) {
            snprintf(todo, todosz, "Check the cable or the network, then install again.");
        }
        break;
    case O2N_NSP_BAD:
        snprintf(what, whatsz, "The NSP is damaged");
        snprintf(todo, todosz, "%s", gone[0] ? gone : "Copy or build it again.");
        break;
    case O2N_NSP_OTHER:
        snprintf(what, whatsz, "This kind of NSP can't be installed here");
        break;
    case O2N_NSP_FULL:
        snprintf(what, whatsz, "Not enough space on the SD card");
        gib(a, end->need > end->room ? end->need - end->room : 0);
        snprintf(todo, todosz, "Free %s more.", a);
        break;
    case O2N_NSP_RUNS:
        snprintf(what, whatsz, "The game is running");
        snprintf(todo, todosz, "Close it, then install again.");
        break;
    case O2N_NSP_CONSOLE:
        snprintf(what, whatsz, "The console refused the install (0x%x)", (unsigned)end->rc);
        break;
    case O2N_NSP_ALONE:
        snprintf(what, whatsz, "The game is not installed");
        snprintf(todo, todosz, "Install the full title first.");
        break;
    case O2N_NSP_APART:
        snprintf(what, whatsz, "This update is for another build of the game");
        snprintf(todo, todosz, "Install the full title.");
        break;
    }
}

void o2n_nsp_title(const char *file, char *out, size_t outsz)
{
    const char *base = strrchr(file, '/');
    snprintf(out, outsz, "%s", base ? base + 1 : file);
    size_t n = strlen(out);
    if (n > 4 && !strcasecmp(out + n - 4, ".nsp")) {
        out[n - 4] = 0;
    }
}
