/* A game's file lists and the check of its files (include/o2n/filecheck.h).
   Plain C with stdio, host-tested; on the console the SHA-256 runs on the
   CPU's instructions (codec.c). */
#include "o2n/filecheck.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef _WIN32
#include <io.h>
#include <direct.h>
#define fsync _commit
#endif

#include "o2n/codec.h"
#include "o2n/config.h"
#include "o2n/dlc.h"
#include "o2n/npdm.h"
#include "o2n/nso.h"
#include "o2n/packed.h"
#include "o2n/patch_file.h"
#include "o2n/romfs.h"

/* --- Which files may be listed ------------------------------------------- */

/* Names the console writes or rewrites, the player's own patches and the list
   itself: never listed, in any folder. */
static const char *const NEVER[] = {
    O2N_GAME_INFO_NAME, O2N_SETTINGS_NAME, O2N_PACKED_NAME, "shaders-warm.txt",
    "drawdump.txt",     O2N_RESTART_NAME,  O2N_FILES_NAME,  O2N_FILES_NEXT,
    O2N_PACKED_DLC_OFF_NAME, O2N_PATCH_FILE_NAME,
};

static bool ends_with(const char *s, const char *tail)
{
    size_t n = strlen(s), t = strlen(tail);
    return n >= t && strcmp(s + n - t, tail) == 0;
}

/* Whether rel's first name is `name` and something follows it. */
static bool under(const char *rel, const char *name)
{
    size_t n = strlen(name);
    return strncmp(rel, name, n) == 0 && rel[n] == '/';
}

bool o2n_files_listed(const char *rel, bool top)
{
    if (!rel || !rel[0]) {
        return false;
    }
    const char *slash = strrchr(rel, '/');
    if (top && slash) {
        return false;
    }
    const char *name = slash ? slash + 1 : rel;
    for (size_t k = 0; k < sizeof(NEVER) / sizeof(NEVER[0]); k++) {
        if (strcmp(name, NEVER[k]) == 0) {
            return false;
        }
    }
    if (ends_with(name, ".part") || ends_with(name, ".o2n-part")) {
        return false;
    }
    return !under(rel, "logs") && !under(rel, "modules");
}

/* --- Lists ---------------------------------------------------------------- */

static int hexval(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

/* A path: relative, no empty, "." or ".." name, no control characters,
   at most max bytes. */
static bool rel_ok(const char *p, size_t n, size_t max)
{
    if (n == 0 || n > max || p[0] == '/') {
        return false;
    }
    size_t start = 0;
    for (size_t i = 0; i <= n; i++) {
        if (i < n && ((unsigned char)p[i] < 0x20 || p[i] == 0x7f)) {
            return false;
        }
        if (i == n || p[i] == '/') {
            size_t len = i - start;
            if (len == 0 || (len == 1 && p[start] == '.') ||
                (len == 2 && p[start] == '.' && p[start + 1] == '.')) {
                return false;
            }
            start = i + 1;
        }
    }
    return true;
}

static int by_path(const void *a, const void *b)
{
    const O2nFilesEntry *x = *(const O2nFilesEntry *const *)a;
    const O2nFilesEntry *y = *(const O2nFilesEntry *const *)b;
    return strcmp(x->path, y->path);
}

/* Parses text (len bytes, malloc'd, one byte of room after it), which the
   list takes over. */
static int parse_owned(char *text, size_t len, O2nFilesList *out, char *err, size_t errsz)
{
    memset(out, 0, sizeof(*out));
    out->text = text;
    size_t hl = strlen(O2N_FILES_HEADER);
    if (len < hl + 1 || memcmp(text, O2N_FILES_HEADER, hl) != 0 || text[hl] != '\n') {
        snprintf(err, errsz, "it does not start with its header line");
        return -1;
    }
    if (text[len - 1] != '\n') {
        snprintf(err, errsz, "its last line is cut short");
        return -1;
    }
    text[len] = 0;
    uint32_t lines = 0;
    for (size_t i = hl + 1; i < len; i++) {
        lines += text[i] == '\n';
    }
    out->entry = calloc(lines ? lines : 1, sizeof(*out->entry));
    if (!out->entry) {
        snprintf(err, errsz, "not enough memory for its %u lines", lines);
        return -2;
    }
    char *p = text + hl + 1;
    uint32_t line = 1;
    while (p < text + len) {
        line++;
        char *end = memchr(p, '\n', (size_t)(text + len - p));
        size_t n = (size_t)(end - p);
        *end = 0;
        O2nFilesEntry *e = &out->entry[out->count];
        bool hex = n >= 64;
        for (int k = 0; hex && k < 32; k++) {
            int hi = hexval(p[2 * k]), lo = hexval(p[2 * k + 1]);
            hex = hi >= 0 && lo >= 0;
            e->sha256[k] = hex ? (uint8_t)(hi << 4 | lo) : 0;
        }
        if (!hex || n < 65 || p[64] != ' ') {
            snprintf(err, errsz, "line %u does not start with a SHA-256 in lowercase hex", line);
            return -1;
        }
        char *s = p + 65, *digits = s;
        uint64_t size = 0;
        bool over = false;
        for (; *s >= '0' && *s <= '9'; s++) {
            uint64_t d = (uint64_t)(*s - '0');
            over |= size > (UINT64_MAX - d) / 10;
            size = size * 10 + d;
        }
        if (s == digits || over || *s != ' ') {
            snprintf(err, errsz, "line %u has no size in bytes after its SHA-256", line);
            return -1;
        }
        e->size = size;
        e->path = s + 1;
        if (!rel_ok(e->path, (size_t)(end - e->path), O2N_FILES_REL_MAX)) {
            snprintf(err, errsz, "line %u has a path that is not allowed", line);
            return -1;
        }
        if (out->count && strcmp(out->entry[out->count - 1].path, e->path) >= 0) {
            out->unsorted = true;
        }
        out->count++;
        p = end + 1;
    }
    /* A path twice: next to each other once sorted. */
    if (out->count > 1) {
        const O2nFilesEntry **v = malloc(sizeof(*v) * out->count);
        if (!v) {
            snprintf(err, errsz, "not enough memory for its %u lines", out->count);
            return -2;
        }
        for (uint32_t k = 0; k < out->count; k++) {
            v[k] = &out->entry[k];
        }
        if (out->unsorted) {
            qsort(v, out->count, sizeof(*v), by_path);
        }
        for (uint32_t k = 1; k < out->count; k++) {
            if (strcmp(v[k - 1]->path, v[k]->path) == 0) {
                snprintf(err, errsz, "a path is there twice: %.80s", v[k]->path);
                free(v);
                return -1;
            }
        }
        free(v);
    }
    return 0;
}

int o2n_files_parse(const char *text, size_t len, O2nFilesList *out, char *err, size_t errsz)
{
    memset(out, 0, sizeof(*out));
    if (len > O2N_FILES_LIST_MAX) {
        snprintf(err, errsz, "it is larger than %u MiB", O2N_FILES_LIST_MAX >> 20);
        return -1;
    }
    char *copy = malloc(len + 1);
    if (!copy) {
        snprintf(err, errsz, "not enough memory for it");
        return -2;
    }
    memcpy(copy, text, len);
    int rc = parse_owned(copy, len, out, err, errsz);
    if (rc != 0) {
        o2n_files_free(out);
    }
    return rc;
}

void o2n_files_free(O2nFilesList *l)
{
    free(l->entry);
    free(l->text);
    memset(l, 0, sizeof(*l));
}

/* --- The check: its state ------------------------------------------------- */

typedef struct {
    char dir[sizeof(((O2nFilesUnit *)0)->dir)];
    bool top;
    int list; /* 1 read, 0 none, -1 refused or unreadable */
    O2nFilesList l;
} Unit;

typedef struct {
    const O2nFilesCheck *c;
    O2nFilesResult *r;
    bool title; /* c->files is a packed title's */
    uint8_t *buf;
    size_t bufsz;
    uint64_t done, item_end;
    bool stop;
    const char *path; /* the file being read, for the progress */
    Unit *u;
    uint32_t nu;
} Ctx;

static bool check_progress(Ctx *x)
{
    if (!x->stop && x->c->progress &&
        !x->c->progress(x->c->ctx, x->done, x->r->bytes_total, x->path ? x->path : "")) {
        x->stop = true;
        x->r->cancelled = true;
    }
    return !x->stop;
}

/* An item of `planned` bytes begins: done reaches its end when it ends,
   however much of it was read. */
static void begin(Ctx *x, const char *path, uint64_t planned)
{
    x->path = path;
    x->item_end = x->done + planned;
    check_progress(x);
}

static void end_item(Ctx *x)
{
    if (x->done < x->item_end) {
        x->done = x->item_end;
    }
}

static bool same_problem(const O2nFilesProblem *p, const char *path, bool title)
{
    return p->title == title && strcmp(p->path, path) == 0;
}

/* A problem with this file was found already (one of those kept). */
static bool reported(const Ctx *x, const char *path, bool title)
{
    for (uint32_t k = 0; k < x->r->count; k++) {
        if (same_problem(&x->r->problem[k], path, title)) {
            return true;
        }
    }
    return false;
}

static void add(Ctx *x, uint8_t kind, bool listed, bool title, const char *path, uint64_t size,
                uint64_t expect, const char *why)
{
    O2nFilesResult *r = x->r;
    if (r->count == O2N_FILES_PROBLEM_MAX) {
        r->more++;
        return;
    }
    O2nFilesProblem *p = &r->problem[r->count++];
    memset(p, 0, sizeof(*p));
    snprintf(p->path, sizeof(p->path), "%s", path);
    p->kind = kind;
    p->listed = listed;
    p->title = title;
    p->size = size;
    p->expect = expect;
    snprintf(p->why, sizeof(p->why), "%s", why ? why : "");
}

bool o2n_files_damaged(const O2nFilesProblem *p)
{
    return p->listed && !p->title && (p->kind == O2N_FILES_SIZE || p->kind == O2N_FILES_DIFFERS);
}

/* rel inside unit dir: "base/exefs/main", or rel for the game folder. */
static void unit_path(char *out, size_t size, const char *dir, const char *rel)
{
    snprintf(out, size, "%s%s%s", dir, dir[0] ? "/" : "", rel);
}

static bool full_path(char *out, size_t size, const char *root, const char *rel)
{
    int n = snprintf(out, size, "%s/%s", root, rel);
    return n > 0 && (size_t)n < size;
}

static bool is_dir(const char *p)
{
    struct stat st;
    return stat(p, &st) == 0 && S_ISDIR(st.st_mode);
}

/* The size of a regular file, or false. */
static bool file_size(const char *p, uint64_t *size)
{
    struct stat st;
    if (stat(p, &st) != 0 || !S_ISREG(st.st_mode)) {
        return false;
    }
    *size = (uint64_t)st.st_size;
    return true;
}

static FILE *open_read(const char *p)
{
    FILE *f = fopen(p, "rb");
    if (f) {
        /* Reads go to the buffer of the check: no second copy. */
        setvbuf(f, NULL, _IONBF, 0);
    }
    return f;
}

/* Reads n bytes into dst. False on a short read or a stop (x->stop). */
static bool read_part(Ctx *x, FILE *f, uint8_t *dst, size_t n)
{
    size_t got = fread(dst, 1, n, f);
    x->r->bytes_read += got;
    x->done += got;
    if (x->done > x->item_end) {
        x->done = x->item_end;
    }
    if (got != n) {
        return false;
    }
    return check_progress(x);
}

/* The SHA-256 of a file's first `size` bytes. 0, -1 when it cannot be read
   (or is shorter), 1 when stopped. */
static int hash_file(Ctx *x, const char *full, uint64_t size, uint8_t out[32])
{
    FILE *f = open_read(full);
    if (!f) {
        return -1;
    }
    O2nSha256 h;
    o2n_sha256_init(&h);
    uint64_t left = size;
    while (left) {
        size_t n = left < x->bufsz ? (size_t)left : x->bufsz;
        if (!read_part(x, f, x->buf, n)) {
            fclose(f);
            return x->stop ? 1 : -1;
        }
        o2n_sha256_update(&h, x->buf, n);
        left -= n;
    }
    fclose(f);
    o2n_sha256_final(&h, out);
    return 0;
}

/* --- Listed files --------------------------------------------------------- */

static void check_entry(Ctx *x, const Unit *u, const O2nFilesEntry *e)
{
    char rel[O2N_FILES_PATH_MAX], full[O2N_PATH_MAX + O2N_FILES_PATH_MAX];
    unit_path(rel, sizeof(rel), u->dir, e->path);
    begin(x, rel, e->size);
    if (x->stop) {
        return;
    }
    uint64_t size = 0;
    if (!full_path(full, sizeof(full), x->c->files, rel) || !file_size(full, &size)) {
        add(x, O2N_FILES_MISSING, true, x->title, rel, 0, e->size, NULL);
    } else if (size != e->size) {
        add(x, O2N_FILES_SIZE, true, x->title, rel, size, e->size, NULL);
    } else {
        uint8_t got[32];
        int rc = hash_file(x, full, size, got);
        if (rc == 1) {
            return;
        }
        if (rc < 0) {
            add(x, O2N_FILES_UNREADABLE, true, x->title, rel, size, e->size,
                "a read failed");
        } else {
            x->r->files_hashed++;
            if (memcmp(got, e->sha256, 32) != 0) {
                add(x, O2N_FILES_DIFFERS, true, x->title, rel, size, e->size, NULL);
            }
        }
    }
    end_item(x);
}

/* --- ExeFS modules: the SHA-256 of each segment in the NSO header --------- */

/* The stored bytes of a compressed segment, read in pieces. */
typedef struct {
    Ctx *x;
    FILE *f;
    uint64_t left; /* stored bytes not read yet */
    uint8_t *in;
    size_t cap, pos, len;
    bool failed; /* a read failed or the check stopped */
} Src;

static bool src_fill(Src *s)
{
    if (s->left == 0) {
        return false;
    }
    size_t n = s->left < s->cap ? (size_t)s->left : s->cap;
    if (!read_part(s->x, s->f, s->in, n)) {
        s->failed = true;
        return false;
    }
    s->left -= n;
    s->pos = 0;
    s->len = n;
    return true;
}

static inline int src_byte(Src *s)
{
    if (s->pos == s->len && !src_fill(s)) {
        return -1;
    }
    return s->in[s->pos++];
}

static inline bool src_end(const Src *s)
{
    return s->pos == s->len && s->left == 0;
}

/* What a segment decodes to, hashed in turns of a ring that holds the last
   ring-size bytes (an LZ4 match reaches back at most 64 KiB). */
typedef struct {
    Ctx *x;
    uint8_t *ring;
    size_t mask;
    uint64_t pos, limit;
    O2nSha256 h;
} Sink;

static inline bool sink_byte(Sink *o, uint8_t b)
{
    if (o->pos >= o->limit) {
        return false;
    }
    o->ring[o->pos & o->mask] = b;
    if ((++o->pos & o->mask) == 0) {
        o2n_sha256_update(&o->h, o->ring, o->mask + 1);
        check_progress(o->x); /* long runs of matches read nothing: a chance to stop */
    }
    return !o->x->stop;
}

/* 0: decoded to exactly the segment's size; -1 the stored bytes are not
   one LZ4 block of that size; -2 a read failed or the check stopped. The
   decoder is codec.c's o2n_lz4_decompress, a byte at a time. */
static int lz4_stream(Src *s, Sink *o)
{
#define NEXT(v)                                                                                    \
    do {                                                                                           \
        int b_ = src_byte(s);                                                                      \
        if (b_ < 0) {                                                                              \
            return s->failed ? -2 : -1;                                                            \
        }                                                                                          \
        (v) = (unsigned)b_;                                                                        \
    } while (0)
    while (!src_end(s)) {
        unsigned token, b;
        NEXT(token);
        uint64_t lit = token >> 4;
        if (lit == 15) {
            do {
                NEXT(b);
                lit += b;
            } while (b == 255);
        }
        for (uint64_t i = 0; i < lit; i++) {
            NEXT(b);
            if (!sink_byte(o, (uint8_t)b)) {
                return o->x->stop ? -2 : -1;
            }
        }
        if (src_end(s)) {
            break; /* the last sequence has literals only */
        }
        unsigned lo, hi;
        NEXT(lo);
        NEXT(hi);
        uint64_t off = lo | hi << 8;
        if (off == 0 || off > o->pos) {
            return -1;
        }
        uint64_t mlen = token & 15;
        if (mlen == 15) {
            do {
                NEXT(b);
                mlen += b;
            } while (b == 255);
        }
        mlen += 4;
        for (uint64_t i = 0; i < mlen; i++) {
            if (!sink_byte(o, o->ring[(o->pos - off) & o->mask])) {
                return o->x->stop ? -2 : -1;
            }
        }
    }
#undef NEXT
    if (s->failed) {
        return -2;
    }
    return o->pos == o->limit ? 0 : -1;
}

/* 0 the segment matches its hash, 1 it does not, -1 it cannot be decoded,
   -2 a read failed, -3 stopped. */
static int nso_segment(Ctx *x, FILE *f, const O2nNsoSegment *seg)
{
    if (fseek(f, (long)seg->file_off, SEEK_SET) != 0) {
        return -2;
    }
    uint8_t got[32];
    if (!seg->compressed) {
        O2nSha256 h;
        o2n_sha256_init(&h);
        uint64_t left = seg->size;
        while (left) {
            size_t n = left < x->bufsz ? (size_t)left : x->bufsz;
            if (!read_part(x, f, x->buf, n)) {
                return x->stop ? -3 : -2;
            }
            o2n_sha256_update(&h, x->buf, n);
            left -= n;
        }
        o2n_sha256_final(&h, got);
    } else {
        /* The buffer: the largest power of two up to half of it is the
           ring (at least 64 KiB), the rest takes the stored bytes. */
        size_t ring = 64u << 10;
        while (ring * 2 <= x->bufsz / 2) {
            ring *= 2;
        }
        Src s = {x, f, seg->file_size, x->buf + ring, x->bufsz - ring, 0, 0, false};
        Sink o;
        o.x = x;
        o.ring = x->buf;
        o.mask = ring - 1;
        o.pos = 0;
        o.limit = seg->size;
        o2n_sha256_init(&o.h);
        int rc = lz4_stream(&s, &o);
        if (rc != 0) {
            return x->stop ? -3 : rc;
        }
        if (o.pos & o.mask) {
            o2n_sha256_update(&o.h, o.ring, (size_t)(o.pos & o.mask));
        }
        o2n_sha256_final(&o.h, got);
    }
    return memcmp(got, seg->hash, 32) != 0;
}

static const char *const SEGMENT[3] = {"code", "read-only data", "data"};

/* One ExeFS module (rel from the game's folder). */
static void check_nso(Ctx *x, const char *full, const char *rel, uint64_t size)
{
    begin(x, rel, size);
    if (x->stop) {
        return;
    }
    FILE *f = open_read(full);
    uint8_t hdr[O2N_NSO_HEADER_SIZE];
    if (!f || !read_part(x, f, hdr, sizeof(hdr))) {
        if (f) {
            fclose(f);
        }
        if (!x->stop) {
            if (size < sizeof(hdr)) {
                add(x, O2N_FILES_BAD, false, x->title, rel, size, 0,
                    "too short for a code module");
            } else {
                add(x, O2N_FILES_UNREADABLE, false, x->title, rel, size, 0, "a read failed");
            }
            end_item(x);
        }
        return;
    }
    O2nNsoHeader h;
    char err[128];
    if (o2n_nso_parse(hdr, sizeof(hdr), size, &h, err, sizeof(err)) != 0) {
        fclose(f);
        add(x, O2N_FILES_BAD, false, x->title, rel, size, 0, "not a code module");
        end_item(x);
        return;
    }
    for (int k = 0; k < 3 && !x->stop; k++) {
        if (!h.seg[k].hashed) {
            continue;
        }
        int rc = nso_segment(x, f, &h.seg[k]);
        if (rc == -3) {
            break;
        }
        if (rc != 0) {
            char why[96] = "";
            if (rc == 1) {
                snprintf(why, sizeof(why), "its %s differs from the checksum inside it",
                         SEGMENT[k]);
            } else if (rc == -1) {
                snprintf(why, sizeof(why), "its %s cannot be unpacked", SEGMENT[k]);
            }
            add(x, rc == -2 ? O2N_FILES_UNREADABLE : O2N_FILES_BAD, false, x->title, rel, size,
                0, rc == -2 ? "a read failed" : why);
            break;
        }
    }
    fclose(f);
    if (!x->stop) {
        end_item(x);
    }
}

/* The ExeFS's main.npdm, read whole (it is small). */
static void check_npdm(Ctx *x, const char *full, const char *rel, uint64_t size)
{
    begin(x, rel, size);
    if (x->stop) {
        return;
    }
    if (size > x->bufsz) {
        add(x, O2N_FILES_BAD, false, x->title, rel, size, 0, "too large for program settings");
        end_item(x);
        return;
    }
    FILE *f = open_read(full);
    bool ok = f && read_part(x, f, x->buf, (size_t)size);
    if (f) {
        fclose(f);
    }
    if (x->stop) {
        return;
    }
    O2nNpdm n;
    char err[128];
    if (!ok) {
        add(x, O2N_FILES_UNREADABLE, false, x->title, rel, size, 0, "a read failed");
    } else if (o2n_npdm_parse(x->buf, (size_t)size, &n, err, sizeof(err)) != 0) {
        add(x, O2N_FILES_BAD, false, x->title, rel, size, 0, "not valid program settings");
    }
    end_item(x);
}

/* The ExeFS modules the runtime loads (dump.c), and their main.npdm. */
static const char *const MODULES[] = {"rtld",    "main",    "subsdk0", "subsdk1", "subsdk2",
                                      "subsdk3", "subsdk4", "subsdk5", "subsdk6", "subsdk7",
                                      "subsdk8", "subsdk9", "sdk"};

/* Calls fn for each file of unit u's ExeFS the structure check reads. */
static void exefs_files(Ctx *x, const Unit *u,
                        void (*fn)(Ctx *x, const char *full, const char *rel, uint64_t size,
                                   bool npdm, void *arg),
                        void *arg)
{
    char rel[O2N_FILES_PATH_MAX], full[O2N_PATH_MAX + O2N_FILES_PATH_MAX];
    unit_path(rel, sizeof(rel), u->dir, "exefs");
    if (!full_path(full, sizeof(full), x->c->files, rel) || !is_dir(full)) {
        return;
    }
    for (size_t k = 0; k <= sizeof(MODULES) / sizeof(MODULES[0]); k++) {
        bool npdm = k == sizeof(MODULES) / sizeof(MODULES[0]);
        char name[32];
        snprintf(name, sizeof(name), "exefs/%s", npdm ? "main.npdm" : MODULES[k]);
        unit_path(rel, sizeof(rel), u->dir, name);
        uint64_t size = 0;
        if (full_path(full, sizeof(full), x->c->files, rel) && file_size(full, &size)) {
            fn(x, full, rel, size, npdm, arg);
        } else if (npdm) {
            /* A main without its main.npdm cannot start. */
            char main[O2N_FILES_PATH_MAX], mfull[O2N_PATH_MAX + O2N_FILES_PATH_MAX];
            unit_path(main, sizeof(main), u->dir, "exefs/main");
            if (full_path(mfull, sizeof(mfull), x->c->files, main) && file_size(mfull, &size)) {
                fn(x, NULL, rel, 0, true, arg);
            }
        }
    }
}

static void plan_exefs(Ctx *x, const char *full, const char *rel, uint64_t size, bool npdm,
                       void *arg)
{
    (void)full;
    (void)rel;
    (void)npdm;
    (void)arg;
    x->r->bytes_total += size;
}

static void run_exefs(Ctx *x, const char *full, const char *rel, uint64_t size, bool npdm,
                      void *arg)
{
    (void)arg;
    if (x->stop) {
        return;
    }
    if (reported(x, rel, x->title)) {
        /* Its list found it missing or damaged already. */
        x->done += size;
        return;
    }
    if (!full) {
        add(x, O2N_FILES_MISSING, false, x->title, rel, 0, 0, NULL);
        return;
    }
    if (npdm) {
        check_npdm(x, full, rel, size);
    } else {
        check_nso(x, full, rel, size);
    }
}

/* --- Packed RomFS: the index and its parts --------------------------------- */

static bool pack_index(Ctx *x, const Unit *u, char *rel, char *full, size_t fullsz,
                       uint64_t *size)
{
    unit_path(rel, O2N_FILES_PATH_MAX, u->dir, "romfs" O2N_ROMFS_PACK_SUFFIX);
    if (!full_path(full, fullsz, x->c->files, rel) || !is_dir(full)) {
        return false;
    }
    unit_path(rel, O2N_FILES_PATH_MAX, u->dir,
              "romfs" O2N_ROMFS_PACK_SUFFIX "/" O2N_ROMFS_PACK_INDEX);
    *size = 0;
    if (full_path(full, fullsz, x->c->files, rel)) {
        file_size(full, size);
    }
    return true;
}

static void check_pack(Ctx *x, const Unit *u)
{
    char rel[O2N_FILES_PATH_MAX], full[O2N_PATH_MAX + O2N_FILES_PATH_MAX];
    uint64_t size = 0;
    if (!pack_index(x, u, rel, full, sizeof(full), &size) || x->stop) {
        return;
    }
    if (reported(x, rel, x->title)) {
        /* Its list found it missing or damaged already. */
        x->done += size;
        return;
    }
    if (!file_size(full, &size)) {
        add(x, O2N_FILES_MISSING, false, x->title, rel, 0, 0, NULL);
        return;
    }
    begin(x, rel, size);
    if (x->stop) {
        return;
    }
    /* The index is read whole: the runtime does so too. */
    uint8_t *d = size <= O2N_FILES_LIST_MAX * 4ull ? malloc(size ? (size_t)size : 1) : NULL;
    if (!d) {
        add(x, size > O2N_FILES_LIST_MAX * 4ull ? O2N_FILES_BAD : O2N_FILES_NOT_CHECKED, false,
            x->title, rel, size, 0,
            size > O2N_FILES_LIST_MAX * 4ull ? "too large for an index" : "not enough memory");
        end_item(x);
        return;
    }
    FILE *f = open_read(full);
    bool ok = f != NULL;
    for (uint64_t at = 0; ok && at < size;) {
        size_t n = size - at < x->bufsz ? (size_t)(size - at) : x->bufsz;
        ok = read_part(x, f, d + at, n);
        at += n;
    }
    if (f) {
        fclose(f);
    }
    if (x->stop) {
        free(d);
        return;
    }
    if (!ok) {
        add(x, O2N_FILES_UNREADABLE, false, x->title, rel, size, 0, "a read failed");
        free(d);
        end_item(x);
        return;
    }
    O2nRomfsPackIndex ix;
    O2nRomfsPackItem it;
    char err[160];
    int rc = o2n_romfs_pack_open(d, (size_t)size, &ix, err, sizeof(err));
    while (rc == 0 && (rc = o2n_romfs_pack_next(d, (size_t)size, &ix, &it, err, sizeof(err))) == 1) {
        rc = 0;
    }
    free(d);
    end_item(x);
    if (rc != 0) {
        add(x, O2N_FILES_BAD, false, x->title, rel, size, 0, "the game data's index is damaged");
        return;
    }
    for (uint32_t k = 0; k < ix.parts; k++) {
        char name[48];
        snprintf(name, sizeof(name), "romfs" O2N_ROMFS_PACK_SUFFIX "/%u", k);
        unit_path(rel, sizeof(rel), u->dir, name);
        uint64_t have = 0;
        if (reported(x, rel, x->title)) {
            continue;
        }
        if (!full_path(full, sizeof(full), x->c->files, rel) || !file_size(full, &have)) {
            add(x, O2N_FILES_MISSING, false, x->title, rel, 0, ix.sizes[k], NULL);
        } else if (have != ix.sizes[k]) {
            add(x, O2N_FILES_SIZE, false, x->title, rel, have, ix.sizes[k], NULL);
        }
    }
}

/* --- game.ini and packed.ini ---------------------------------------------- */

static void check_game_ini(Ctx *x, const char *dir, bool title)
{
    char full[O2N_PATH_MAX + 32];
    uint64_t size = 0;
    if (!full_path(full, sizeof(full), dir, O2N_GAME_INFO_NAME) || !file_size(full, &size)) {
        add(x, O2N_FILES_MISSING, false, title, O2N_GAME_INFO_NAME, 0, 0, NULL);
        return;
    }
    O2nGameInfo *gi = malloc(sizeof(*gi));
    if (!gi) {
        add(x, O2N_FILES_NOT_CHECKED, false, title, O2N_GAME_INFO_NAME, size, 0,
            "not enough memory");
        return;
    }
    if (!o2n_game_info_load(gi, full)) {
        add(x, O2N_FILES_BAD, false, title, O2N_GAME_INFO_NAME, size, 0, "it has no title ID");
    }
    free(gi);
}

/* A packed.ini: read into *pk, or the problem added. */
static bool read_packed(Ctx *x, const char *full, bool title, O2nPacked *pk)
{
    uint64_t size = 0;
    if (!file_size(full, &size)) {
        add(x, O2N_FILES_MISSING, false, title, O2N_PACKED_NAME, 0, 0, NULL);
        return false;
    }
    if (!o2n_packed_read(full, pk)) {
        add(x, O2N_FILES_BAD, false, title, O2N_PACKED_NAME, size, 0, "it cannot be read");
        return false;
    }
    return true;
}

static void check_packed(Ctx *x)
{
    const O2nFilesCheck *c = x->c;
    char full[O2N_PATH_MAX + 32];
    check_game_ini(x, c->card, false);
    O2nPacked card, title;
    bool have = full_path(full, sizeof(full), c->card, O2N_PACKED_NAME) &&
                read_packed(x, full, false, &card);
    if (!c->files) {
        return;
    }
    check_game_ini(x, c->files, true);
    if (c->title_packed && read_packed(x, c->title_packed, true, &title) && have &&
        strcmp(card.stamp, title.stamp) != 0) {
        uint64_t size = 0;
        file_size(full, &size);
        add(x, O2N_FILES_BAD, false, false, O2N_PACKED_NAME, size, 0,
            "it is from another installation of the title");
    }
}

/* --- The folders ---------------------------------------------------------- */

/* "", ".off" or ".off-<2..99>": a version folder's park suffix. */
static bool park_ok(const char *s)
{
    if (!*s) {
        return true;
    }
    if (strncmp(s, ".off", 4) != 0) {
        return false;
    }
    s += 4;
    if (!*s) {
        return true;
    }
    if (*s++ != '-' || *s < '1' || *s > '9') {
        return false;
    }
    unsigned n = 0;
    for (; *s >= '0' && *s <= '9'; s++) {
        n = n * 10 + (unsigned)(*s - '0');
        if (n > 99) {
            return false;
        }
    }
    return !*s && n >= 2;
}

static bool update_name(const char *s)
{
    const char *d = s;
    while (*s >= '0' && *s <= '9') {
        s++;
    }
    return s > d && s - d <= 10 && park_ok(s);
}

static bool dlc_name(const char *s)
{
    char id[17];
    uint64_t v;
    if (strlen(s) < 16) {
        return false;
    }
    memcpy(id, s, 16);
    id[16] = 0;
    return o2n_dlc_parse_name(id, &v) && (!s[16] || strcmp(s + 16, ".off") == 0);
}

static int by_name(const void *a, const void *b)
{
    return strcmp(((const Unit *)a)->dir, ((const Unit *)b)->dir);
}

/* Adds the folders under sub (NULL: the game folder itself) whose names
   pass `ok`, sorted. */
static void find_units(Ctx *x, const char *sub, bool (*ok)(const char *))
{
    char dir[O2N_PATH_MAX];
    if (sub) {
        if (!full_path(dir, sizeof(dir), x->c->files, sub)) {
            return;
        }
    } else {
        snprintf(dir, sizeof(dir), "%s", x->c->files);
    }
    DIR *d = opendir(dir);
    if (!d) {
        return;
    }
    uint32_t first = x->nu;
    struct dirent *e;
    while ((e = readdir(d)) != NULL && x->nu < O2N_FILES_UNIT_MAX) {
        char full[O2N_PATH_MAX + 64];
        Unit *u = &x->u[x->nu];
        int n = snprintf(u->dir, sizeof(u->dir), "%s%s%s", sub ? sub : "", sub ? "/" : "",
                         e->d_name);
        if (n <= 0 || (size_t)n >= sizeof(u->dir) || !ok(e->d_name) ||
            !full_path(full, sizeof(full), x->c->files, u->dir) || !is_dir(full)) {
            continue;
        }
        x->nu++;
    }
    closedir(d);
    qsort(x->u + first, x->nu - first, sizeof(Unit), by_name);
}

static bool base_name(const char *s)
{
    return strncmp(s, "base", 4) == 0 && park_ok(s + 4);
}

/* Reads unit u's list. */
static void load_list(Ctx *x, Unit *u)
{
    char rel[O2N_FILES_PATH_MAX], full[O2N_PATH_MAX + O2N_FILES_PATH_MAX], why[96] = "";
    unit_path(rel, sizeof(rel), u->dir, O2N_FILES_NAME);
    uint64_t size = 0;
    if (!full_path(full, sizeof(full), x->c->files, rel) || !file_size(full, &size)) {
        u->list = 0;
        return;
    }
    u->list = -1;
    if (size > O2N_FILES_LIST_MAX) {
        add(x, O2N_FILES_LIST_BAD, false, x->title, rel, size, 0, "it is too large");
        return;
    }
    char *text = malloc((size_t)size + 1);
    if (!text) {
        add(x, O2N_FILES_NOT_CHECKED, false, x->title, rel, size, 0, "not enough memory");
        return;
    }
    FILE *f = fopen(full, "rb");
    bool ok = f && fread(text, 1, (size_t)size, f) == size;
    if (f) {
        fclose(f);
    }
    if (!ok) {
        free(text);
        add(x, O2N_FILES_UNREADABLE, false, x->title, rel, size, 0, "a read failed");
        return;
    }
    x->r->bytes_read += size;
    int rc = parse_owned(text, (size_t)size, &u->l, why, sizeof(why));
    if (rc != 0) {
        o2n_files_free(&u->l);
        add(x, rc == -2 ? O2N_FILES_NOT_CHECKED : O2N_FILES_LIST_BAD, false, x->title, rel, size,
            0, why);
        return;
    }
    u->list = 1;
}

static int by_str(const void *a, const void *b)
{
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

/* A walk over a listed folder for the files its list does not name. One
   path buffer for the whole walk; each level appends its name and cuts it
   off again. */
typedef struct {
    Ctx *x;
    bool top;
    const char **names; /* the list's paths, sorted */
    uint32_t n;
    uint32_t count;
    uint32_t seen; /* names read, for the progress (and its Cancel) */
    char full[O2N_PATH_MAX + O2N_FILES_PATH_MAX];
    char rel[O2N_FILES_PATH_MAX];
} Walk;

static void walk(Walk *w, size_t fn, size_t rn, int depth)
{
    DIR *d = opendir(w->full);
    if (!d) {
        return;
    }
    struct dirent *e;
    while (!w->x->stop && (e = readdir(d)) != NULL) {
        const char *name = e->d_name;
        size_t len = strlen(name);
        if (!strcmp(name, ".") || !strcmp(name, "..") || fn + 1 + len >= sizeof(w->full) ||
            rn + 1 + len >= sizeof(w->rel)) {
            continue;
        }
        /* A folder of many files takes a while: Cancel is heard here too. */
        if (++w->seen % 64 == 0 && !check_progress(w->x)) {
            break;
        }
        w->full[fn] = '/';
        memcpy(w->full + fn + 1, name, len + 1);
        size_t r2 = rn ? rn + 1 + len : len;
        if (rn) {
            w->rel[rn] = '/';
        }
        memcpy(w->rel + (rn ? rn + 1 : 0), name, len + 1);
        struct stat st;
#ifdef _WIN32
        if (stat(w->full, &st) == 0) {
#else
        if (lstat(w->full, &st) == 0) {
#endif
            if (S_ISDIR(st.st_mode)) {
                /* The game folder's list names its plain files only. */
                if (!w->top && depth < 32) {
                    walk(w, fn + 1 + len, r2, depth + 1);
                }
            } else if (S_ISREG(st.st_mode) && o2n_files_listed(w->rel, w->top)) {
                const char *key = w->rel;
                if (!w->n || !bsearch(&key, w->names, w->n, sizeof(*w->names), by_str)) {
                    w->count++;
                }
            }
        }
        w->full[fn] = 0;
        w->rel[rn] = 0;
    }
    closedir(d);
}

/* Unit k's files that its list does not name. */
static void count_unlisted(Ctx *x, const Unit *u, uint32_t k)
{
    Walk *w = calloc(1, sizeof(*w));
    const char **names = malloc(sizeof(*names) * (u->l.count ? u->l.count : 1));
    if (!w || !names) {
        free(w);
        free(names);
        return;
    }
    for (uint32_t i = 0; i < u->l.count; i++) {
        names[i] = u->l.entry[i].path;
    }
    qsort(names, u->l.count, sizeof(*names), by_str);
    w->x = x;
    w->top = u->top;
    w->names = names;
    w->n = u->l.count;
    bool ok = u->top ? (size_t)snprintf(w->full, sizeof(w->full), "%s", x->c->files) <
                           sizeof(w->full)
                     : full_path(w->full, sizeof(w->full), x->c->files, u->dir);
    if (ok) {
        x->path = NULL; /* the last item's name is gone; the walk reads none */
        walk(w, strlen(w->full), 0, 0);
        x->r->unit[k].unlisted = w->count;
        x->r->unlisted += w->count;
    }
    free(names);
    free(w);
}

static void check_units(Ctx *x)
{
    O2nFilesResult *r = x->r;
    x->nu = 0;
    memset(&x->u[0], 0, sizeof(Unit));
    x->u[0].top = true;
    x->nu = 1;
    find_units(x, NULL, base_name);
    find_units(x, "updates", update_name);
    find_units(x, O2N_DLC_DIR, dlc_name);

    /* The plan: what each folder's list names, the ExeFS files and the
       RomFS indexes. */
    for (uint32_t k = 0; k < x->nu; k++) {
        Unit *u = &x->u[k];
        load_list(x, u);
        snprintf(r->unit[k].dir, sizeof(r->unit[k].dir), "%s", u->dir);
        r->unit[k].listed = u->list == 1;
        r->listed_units += u->list == 1;
        r->unsorted_lists += u->list == 1 && u->l.unsorted;
        for (uint32_t i = 0; u->list == 1 && i < u->l.count; i++) {
            if (o2n_files_listed(u->l.entry[i].path, u->top)) {
                r->bytes_total += u->l.entry[i].size;
            }
        }
        exefs_files(x, u, plan_exefs, NULL);
        char rel[O2N_FILES_PATH_MAX], full[O2N_PATH_MAX + O2N_FILES_PATH_MAX];
        uint64_t size = 0;
        if (pack_index(x, u, rel, full, sizeof(full), &size)) {
            r->bytes_total += size;
        }
    }
    r->units = x->nu;

    for (uint32_t k = 0; k < x->nu && !x->stop; k++) {
        Unit *u = &x->u[k];
        for (uint32_t i = 0; u->list == 1 && i < u->l.count && !x->stop; i++) {
            if (o2n_files_listed(u->l.entry[i].path, u->top)) {
                check_entry(x, u, &u->l.entry[i]);
            } else {
                r->skipped++;
            }
        }
        exefs_files(x, u, run_exefs, NULL);
        if (!x->stop) {
            check_pack(x, u);
        }
        if (u->list == 1 && !x->stop) {
            count_unlisted(x, u, k);
        }
    }
    for (uint32_t k = 0; k < x->nu; k++) {
        o2n_files_free(&x->u[k].l);
    }
}

int o2n_files_check(const O2nFilesCheck *c, O2nFilesResult *r, char *err, size_t errsz)
{
    memset(r, 0, sizeof(*r));
    Ctx x = {0};
    x.c = c;
    x.r = r;
    x.title = c->files && c->card;
    x.bufsz = c->chunk ? c->chunk : O2N_FILES_CHUNK;
    if (x.bufsz < (128u << 10)) {
        x.bufsz = 128u << 10;
    }
    x.buf = malloc(x.bufsz);
    x.u = calloc(O2N_FILES_UNIT_MAX, sizeof(Unit));
    if (!x.buf || !x.u) {
        free(x.buf);
        free(x.u);
        snprintf(err, errsz, "not enough memory to check the files");
        return -1;
    }
    if (c->card) {
        check_packed(&x);
    }
    if (c->files) {
        if (!c->card) {
            check_game_ini(&x, c->files, false);
        }
        check_units(&x);
    }
    x.path = NULL;
    if (!x.stop) {
        x.done = r->bytes_total;
        check_progress(&x);
    }
    free(x.buf);
    free(x.u);
    return 0;
}

int o2n_files_remove_damaged(const char *files, const O2nFilesResult *r, uint32_t *removed,
                             char *err, size_t errsz)
{
    *removed = 0;
    err[0] = 0;
    int rc = 0;
    for (uint32_t k = 0; k < r->count; k++) {
        const O2nFilesProblem *p = &r->problem[k];
        if (!o2n_files_damaged(p)) {
            continue;
        }
        char full[O2N_PATH_MAX + O2N_FILES_PATH_MAX];
        uint64_t size = 0;
        if (!rel_ok(p->path, strlen(p->path), sizeof(p->path) - 1) ||
            !full_path(full, sizeof(full), files, p->path)) {
            if (!rc) {
                snprintf(err, errsz, "%.80s: not a path in the game's folder", p->path);
            }
            rc = -1;
            continue;
        }
        if (!file_size(full, &size) || size != p->size) {
            if (!rc) {
                snprintf(err, errsz, "%.80s changed since the check", p->path);
            }
            rc = -1;
            continue;
        }
        if (remove(full) != 0) {
            if (!rc) {
                snprintf(err, errsz, "%.80s: %s", p->path, strerror(errno));
            }
            rc = -1;
            continue;
        }
        (*removed)++;
    }
    return rc;
}

/* --- Lists after a removal ------------------------------------------------ */

static int drop_list(const char *list, char *err, size_t errsz)
{
    if (remove(list) != 0 && errno != ENOENT) {
        snprintf(err, errsz, "%s: %s", list, strerror(errno));
        return -1;
    }
    return 0;
}

/* The name between s and the next '/' (none: 0). */
static bool first_name(const char *s, char *out, size_t size)
{
    const char *slash = strchr(s, '/');
    if (!slash || (size_t)(slash - s) >= size) {
        return false;
    }
    memcpy(out, s, (size_t)(slash - s));
    out[slash - s] = 0;
    return true;
}

/* Writes l without the lines at or under rel to next, then puts it in
   list's place (the card's file system does not rename over a file). */
static bool rewrite(const O2nFilesList *l, const char *rel, const char *list, const char *next)
{
    size_t rn = strlen(rel);
    FILE *f = fopen(next, "wb");
    if (!f) {
        return false;
    }
    bool ok = fprintf(f, "%s\n", O2N_FILES_HEADER) > 0;
    for (uint32_t k = 0; ok && k < l->count; k++) {
        const O2nFilesEntry *e = &l->entry[k];
        if (strncmp(e->path, rel, rn) == 0 && (!e->path[rn] || e->path[rn] == '/')) {
            continue;
        }
        char hex[65];
        for (int i = 0; i < 32; i++) {
            snprintf(hex + 2 * i, 3, "%02x", e->sha256[i]);
        }
        ok = fprintf(f, "%s %llu %s\n", hex, (unsigned long long)e->size, e->path) > 0;
    }
    ok = ok && fflush(f) == 0 && fsync(fileno(f)) == 0;
    ok = fclose(f) == 0 && ok;
    if (ok) {
        remove(list);
        ok = rename(next, list) == 0;
    }
    if (!ok) {
        remove(next);
    }
    return ok;
}

int o2n_files_forget(const char *game, const char *path, bool dir, char *err, size_t errsz)
{
    size_t gn = strlen(game);
    if (strncmp(path, game, gn) != 0 || path[gn] != '/' || !path[gn + 1]) {
        return 0;
    }
    /* The folder whose list could name it, and its path from there. */
    const char *rel = path + gn + 1;
    char unit[64] = "", a[32], b[32];
    bool top = false;
    if (!strchr(rel, '/')) {
        if (dir) {
            return 0; /* the game folder's list names plain files only */
        }
        top = true;
    } else if (first_name(rel, a, sizeof(a)) && base_name(a)) {
        snprintf(unit, sizeof(unit), "%s", a);
        rel += strlen(a) + 1;
    } else if (first_name(rel, a, sizeof(a)) &&
               (strcmp(a, "updates") == 0 || strcmp(a, O2N_DLC_DIR) == 0)) {
        const char *in = rel + strlen(a) + 1;
        if (!first_name(in, b, sizeof(b))) {
            return 0; /* a version or DLC folder whole, or not one */
        }
        if (!(strcmp(a, "updates") == 0 ? update_name(b) : dlc_name(b))) {
            return 0;
        }
        snprintf(unit, sizeof(unit), "%s/%s", a, b);
        rel = in + strlen(b) + 1;
    } else {
        return 0; /* inside another folder of the game folder: logs/, modules/ */
    }
    if (!*rel || strlen(rel) > O2N_FILES_REL_MAX) {
        return 0;
    }
    char probe[O2N_FILES_REL_MAX + 3];
    snprintf(probe, sizeof(probe), "%s%s", rel, dir ? "/x" : "");
    if (!o2n_files_listed(probe, top)) {
        return 0;
    }

    char list[O2N_PATH_MAX + 96], next[O2N_PATH_MAX + 96];
    int n1 = snprintf(list, sizeof(list), "%s/%s%s%s", game, unit, unit[0] ? "/" : "",
                      O2N_FILES_NAME);
    int n2 = snprintf(next, sizeof(next), "%s/%s%s%s", game, unit, unit[0] ? "/" : "",
                      O2N_FILES_NEXT);
    if (n1 <= 0 || (size_t)n1 >= sizeof(list) || n2 <= 0 || (size_t)n2 >= sizeof(next)) {
        return 0;
    }
    uint64_t size = 0;
    if (!file_size(list, &size)) {
        return 0; /* no list */
    }
    char *text = size <= O2N_FILES_LIST_MAX ? malloc((size_t)size + 1) : NULL;
    FILE *f = text ? fopen(list, "rb") : NULL;
    bool read = f && fread(text, 1, (size_t)size, f) == size;
    if (f) {
        fclose(f);
    }
    O2nFilesList l;
    char why[96];
    if (!read) {
        free(text);
        return drop_list(list, err, errsz);
    }
    if (parse_owned(text, (size_t)size, &l, why, sizeof(why)) != 0) {
        o2n_files_free(&l);
        return drop_list(list, err, errsz);
    }
    size_t rn = strlen(rel);
    uint32_t gone = 0;
    for (uint32_t k = 0; k < l.count; k++) {
        const char *p = l.entry[k].path;
        gone += strncmp(p, rel, rn) == 0 && (!p[rn] || p[rn] == '/');
    }
    bool ok = !gone || (gone < l.count && rewrite(&l, rel, list, next));
    o2n_files_free(&l);
    return ok ? 0 : drop_list(list, err, errsz);
}
