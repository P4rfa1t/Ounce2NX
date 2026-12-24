/* The SD card on the computer (o2n/mtp.h). */
#include "o2n/mtp.h"
#include "aligned.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <sys/statvfs.h>
#endif
#include <time.h>
#include <unistd.h>

#ifndef O_BINARY
#define O_BINARY 0
#endif

#include "o2n/log.h"
#include "o2n/util.h"

#define PATH 2048
#define HEAD 12u          /* a container's header */
#define WIRE (1u << 20)   /* one USB transfer at most */
#define PIECE (2u << 20)  /* one read or write of the card */
#define PIECES 4u
#define STEP_MS 500       /* a wait's length between two looks at stop */
#define QUIET_S 15        /* so long without a byte: the transfer is off */
#define UNKNOWN 0xffffffffu /* a length of 4 GiB and more */
#define ALL 0xffffffffu
#define STORAGE 0x00010001u
#define BUCKETS 0x4000u

enum { COMMAND = 1, DATA = 2, RESPONSE = 3 };
enum { FMT_FILE = 0x3000, FMT_FOLDER = 0x3001 };
enum { T_U16 = 4, T_U32 = 6, T_U64 = 8, T_U128 = 10, T_TEXT = 0xffff };

enum {
    OK = 0x2001, FAILED = 0x2002, NO_SESSION = 0x2003, NO_OPERATION = 0x2005, CUT = 0x2007,
    NO_STORAGE = 0x2008, NO_OBJECT = 0x2009, NO_DEVICE_PROP = 0x200a, CARD_FULL = 0x200c,
    DENIED = 0x200f, PARTLY_DELETED = 0x2012, NO_INFO = 0x2015, NO_PARENT = 0x201a,
    BAD_PARAMETER = 0x201d, SESSION_OPEN = 0x201e, BY_GROUP = 0xa807, BY_DEPTH = 0xa808,
    BAD_VALUE = 0xa803, NO_PROP = 0xa80a,
};

enum {
    GET_DEVICE_INFO = 0x1001, OPEN_SESSION, CLOSE_SESSION, GET_STORAGES, GET_STORAGE_INFO,
    GET_COUNT, GET_HANDLES, GET_INFO, GET_OBJECT, DELETE_OBJECT = 0x100b, SEND_INFO, SEND_OBJECT,
    DEVICE_PROP_DESC = 0x1014, DEVICE_PROP_VALUE, MOVE_OBJECT = 0x1019, GET_PART = 0x101b,
    GET_PART_64 = 0x95c1, SEND_PART, TRUNCATE, BEGIN_EDIT, END_EDIT,
    PROPS_SUPPORTED = 0x9801, PROP_DESC, GET_PROP, SET_PROP, GET_PROP_LIST,
};
static const uint16_t OPERATIONS[] = {
    GET_DEVICE_INFO, OPEN_SESSION, CLOSE_SESSION, GET_STORAGES, GET_STORAGE_INFO, GET_COUNT,
    GET_HANDLES, GET_INFO, GET_OBJECT, DELETE_OBJECT, SEND_INFO, SEND_OBJECT, DEVICE_PROP_DESC,
    DEVICE_PROP_VALUE, MOVE_OBJECT, GET_PART, GET_PART_64, SEND_PART, TRUNCATE, BEGIN_EDIT,
    END_EDIT, PROPS_SUPPORTED, PROP_DESC, GET_PROP, SET_PROP, GET_PROP_LIST,
};

enum {
    P_STORAGE = 0xdc01, P_FORMAT = 0xdc02, P_PROTECTION = 0xdc03, P_SIZE = 0xdc04,
    P_FILE_NAME = 0xdc07, P_MODIFIED = 0xdc09, P_PARENT = 0xdc0b, P_UNIQUE = 0xdc41,
    P_NAME = 0xdc44,
};
static const struct {
    uint16_t code, type;
} PROPS[] = {
    { P_STORAGE, T_U32 }, { P_FORMAT, T_U16 }, { P_PROTECTION, T_U16 }, { P_SIZE, T_U64 },
    { P_FILE_NAME, T_TEXT }, { P_MODIFIED, T_TEXT }, { P_PARENT, T_U32 }, { P_UNIQUE, T_U128 },
    { P_NAME, T_TEXT },
};
#define PROP_COUNT (sizeof(PROPS) / sizeof(PROPS[0]))
#define DEVICE_NAME 0xd402

/* A file or folder the computer has heard of: its handle is its index + 1. */
typedef struct {
    uint32_t parent; /* a handle; 0: the card's top */
    uint32_t next;   /* the next one of its bucket, a handle */
    uint32_t name;   /* in names */
    bool folder, gone;
    uint64_t size;
} Item;

/* Pieces of a file between the USB thread and the card's: both wait most of
   the time, so they work side by side. */
typedef struct {
    pthread_mutex_t lock;
    pthread_cond_t moved;
    uint8_t *piece[PIECES];
    size_t len[PIECES];
    uint32_t filled, taken;
    bool over;   /* nothing more comes */
    bool failed; /* whoever takes them has given up */
    int fd;
    uint64_t left; /* to read from fd */
    int error;     /* errno of the card's side */
} Lane;

typedef struct {
    const O2nMtpPort *port;
    const O2nMtpCard *card;
    const O2nMtpWatch *watch;
    uint8_t *in, *wire; /* WIRE each, on pages of their own */
    Lane lane;
    bool session, gone, stop;

    Item *item;
    uint32_t items, item_room;
    char *names;
    size_t names_len, names_room;
    uint32_t bucket[BUCKETS];

    uint8_t *out; /* an answer's data, with room for its header first */
    size_t out_len, out_room;
    bool no_memory;

    /* The command. */
    uint16_t code;
    uint32_t transaction;
    uint32_t par[5];
    uint32_t pars;
    size_t held; /* bytes of the next command, already in in */

    /* The data that comes with it. */
    size_t at, have;
    uint64_t total, got; /* total UINT64_MAX: until a short packet */
    bool ended;

    uint32_t to_send; /* SendObjectInfo's object, for SendObject */
    bool to_send_big;
    O2nMtpNow now;
} Mtp;

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

static long clock_s(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long)t.tv_sec;
}

static bool stopped(Mtp *m)
{
    m->stop = m->stop || m->watch->stop(m->watch->ctx);
    return m->stop;
}

static void notify_watch(Mtp *m) { m->watch->now(m->watch->ctx, &m->now); }

/* --- The card's files ---------------------------------------------------- */

static uint32_t hash_of(uint32_t parent, const char *name)
{
    uint32_t h = 2166136261u ^ parent;
    for (; *name; name++) {
        char c = *name;
        h = (h ^ (uint8_t)(c >= 'A' && c <= 'Z' ? c + 32 : c)) * 16777619u;
    }
    return h % BUCKETS;
}

/* NULL: never told, deleted, or in a folder that was deleted. */
static Item *item_of(Mtp *m, uint32_t handle)
{
    if (!handle || handle > m->items) {
        return NULL;
    }
    for (uint32_t h = handle; h; h = m->item[h - 1].parent) {
        if (m->item[h - 1].gone) {
            return NULL;
        }
    }
    return &m->item[handle - 1];
}

static const char *name_of(Mtp *m, const Item *i) { return m->names + i->name; }

static bool keep_name(Mtp *m, const char *name, uint32_t *at)
{
    size_t n = strlen(name) + 1;
    if (m->names_len + n > m->names_room) {
        size_t room = (m->names_room + n) * 2 + 4096;
        char *p = room < UINT32_MAX ? realloc(m->names, room) : NULL;
        if (!p) {
            return false;
        }
        m->names = p;
        m->names_room = room;
    }
    memcpy(m->names + m->names_len, name, n);
    *at = (uint32_t)m->names_len;
    m->names_len += n;
    return true;
}

static void hook_in(Mtp *m, uint32_t handle)
{
    Item *i = &m->item[handle - 1];
    uint32_t *b = &m->bucket[hash_of(i->parent, name_of(m, i))];
    i->next = *b;
    *b = handle;
}

static void hook_out(Mtp *m, uint32_t handle)
{
    Item *i = &m->item[handle - 1];
    uint32_t *b = &m->bucket[hash_of(i->parent, name_of(m, i))];
    while (*b && *b != handle) {
        b = &m->item[*b - 1].next;
    }
    if (*b) {
        *b = i->next;
    }
}

static uint32_t find(Mtp *m, uint32_t parent, const char *name)
{
    uint32_t h = m->bucket[hash_of(parent, name)];
    while (h && !(m->item[h - 1].parent == parent && !strcasecmp(name_of(m, &m->item[h - 1]), name))) {
        h = m->item[h - 1].next;
    }
    return h;
}

/* The handle of a file: the one it has, or a new one. 0: no memory. */
static uint32_t known(Mtp *m, uint32_t parent, const char *name, uint64_t size, bool folder)
{
    uint32_t h = find(m, parent, name);
    if (h && m->item[h - 1].folder == folder) {
        m->item[h - 1].size = size;
        return h;
    }
    if (h) {
        hook_out(m, h);
        m->item[h - 1].gone = true;
    }
    if (m->items == m->item_room) {
        uint32_t room = m->item_room * 2 + 256;
        Item *p = realloc(m->item, room * sizeof(Item));
        if (!p) {
            return 0;
        }
        m->item = p;
        m->item_room = room;
    }
    Item *i = &m->item[m->items];
    *i = (Item){ .parent = parent, .folder = folder, .size = size };
    if (!keep_name(m, name, &i->name)) {
        return 0;
    }
    hook_in(m, ++m->items);
    return m->items;
}

static void forget(Mtp *m, uint32_t handle)
{
    hook_out(m, handle);
    m->item[handle - 1].gone = true;
}

static void forget_all(Mtp *m)
{
    m->items = 0;
    m->names_len = 0;
    m->to_send = 0;
    memset(m->bucket, 0, sizeof(m->bucket));
}

/* A file's path; false when it has become too long or a folder above is gone. */
static bool path_of(Mtp *m, uint32_t handle, char out[PATH])
{
    uint32_t up[64];
    int n = 0;
    for (uint32_t h = handle; h; h = m->item[h - 1].parent) {
        if (n == 64 || !item_of(m, h)) {
            return false;
        }
        up[n++] = h;
    }
    size_t at = (size_t)snprintf(out, PATH, "%s", m->card->root);
    if (!n) {
        at += (size_t)snprintf(out + at, PATH - at, "/");
    }
    while (n && at < PATH) {
        at += (size_t)snprintf(out + at, PATH - at, "/%s", name_of(m, &m->item[up[--n] - 1]));
    }
    return at < PATH;
}

static bool child_of(Mtp *m, uint32_t parent, const char *name, char out[PATH])
{
    if (!path_of(m, parent, out)) {
        return false;
    }
    size_t at = strlen(out);
    bool slash = out[at - 1] == '/';
    return at + (size_t)snprintf(out + at, PATH - at, "%s%s", slash ? "" : "/", name) < PATH;
}

static int plain_list(const char *path, O2nMtpEntry each, void *to)
{
    DIR *d = opendir(path);
    if (!d) {
        return -1;
    }
    for (struct dirent *e; (e = readdir(d));) {
        char p[PATH];
        struct stat st;
        if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..") &&
            snprintf(p, sizeof(p), "%s/%s", path, e->d_name) < (int)sizeof(p) && !stat(p, &st)) {
            each(to, e->d_name, S_ISDIR(st.st_mode) ? 0 : (uint64_t)st.st_size,
                 S_ISDIR(st.st_mode));
        }
    }
    closedir(d);
    return 0;
}

static int list(Mtp *m, const char *path, O2nMtpEntry each, void *to)
{
    return (m->card->list ? m->card->list : plain_list)(path, each, to);
}

/* --- An answer's data ---------------------------------------------------- */

static uint8_t *more(Mtp *m, size_t n)
{
    if (m->out_len + n > m->out_room) {
        size_t room = (m->out_len + n) * 2 + 4096;
        uint8_t *p = realloc(m->out, room);
        if (!p) {
            m->no_memory = true;
            return NULL;
        }
        m->out = p;
        m->out_room = room;
    }
    m->out_len += n;
    return m->out + m->out_len - n;
}

static void add(Mtp *m, uint64_t v, size_t bytes)
{
    uint8_t *p = more(m, bytes);
    for (size_t i = 0; p && i < bytes; i++) {
        p[i] = i < 8 ? (uint8_t)(v >> (8 * i)) : 0;
    }
}

/* A text: its length with the final 0, then UTF-16. */
static void add_text(Mtp *m, const char *s)
{
    uint16_t w[256];
    size_t n = 0;
    const uint8_t *p = (const uint8_t *)s;
    while (*p && n < 253) {
        uint32_t c = *p++;
        int follow = c >= 0xf0 ? 3 : c >= 0xe0 ? 2 : c >= 0xc0 ? 1 : 0;
        c &= follow == 3 ? 7 : follow == 2 ? 15 : follow == 1 ? 31 : 127;
        for (; follow && (*p & 0xc0) == 0x80; follow--) {
            c = c << 6 | (*p++ & 63);
        }
        if (c >= 0x10000) {
            w[n++] = (uint16_t)(0xd800 | (c - 0x10000) >> 10);
            c = 0xdc00 | ((c - 0x10000) & 0x3ff);
        }
        w[n++] = (uint16_t)c;
    }
    if (n) {
        w[n++] = 0;
    }
    add(m, n, 1);
    for (size_t i = 0; i < n; i++) {
        add(m, w[i], 2);
    }
}

/* Reads a text at *at; false when it does not fit in the data or in out. */
static bool get_text(const uint8_t *d, size_t len, size_t *at, char out[O2N_MTP_NAME])
{
    size_t o = 0;
    if (*at >= len) {
        return false;
    }
    size_t n = d[(*at)++];
    if (*at + 2 * n > len) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        uint32_t c = rd16(d + *at + 2 * i);
        if (!c) {
            break;
        }
        if (c >= 0xd800 && c < 0xdc00 && i + 1 < n) {
            c = 0x10000 + ((c & 0x3ff) << 10) + (rd16(d + *at + 2 * ++i) & 0x3ff);
        }
        if (o + 5 > O2N_MTP_NAME) {
            return false;
        }
        if (c < 0x80) {
            out[o++] = (char)c;
        } else {
            int follow = c >= 0x10000 ? 3 : c >= 0x800 ? 2 : 1;
            out[o++] = (char)((follow == 3 ? 0xf0 : follow == 2 ? 0xe0 : 0xc0) | c >> (6 * follow));
            while (follow--) {
                out[o++] = (char)(0x80 | ((c >> (6 * follow)) & 63));
            }
        }
    }
    out[o] = 0;
    *at += 2 * n;
    return true;
}

static bool good_name(const char *s)
{
    return *s && strcmp(s, ".") && strcmp(s, "..") && !strpbrk(s, "/\\:*?\"<>|");
}

/* --- The wire ------------------------------------------------------------ */

static void drop(Mtp *m)
{
    if (m->port->drop) {
        m->port->drop(m->port->pipe.ctx);
    }
}

static bool lost(Mtp *m)
{
    drop(m);
    m->gone = true;
    return false;
}

static unsigned packet(Mtp *m)
{
    unsigned n = m->port->packet ? m->port->packet(m->port->pipe.ctx) : 0;
    return n ? n : 512;
}

static bool send_bytes(Mtp *m, const uint8_t *p, size_t n)
{
    long heard = clock_s();
    while (n) {
        int k = m->port->pipe.write(m->port->pipe.ctx, p, n < WIRE ? n : WIRE, STEP_MS);
        if (k < 0 || (!k && (stopped(m) || clock_s() - heard >= QUIET_S))) {
            return lost(m);
        }
        if (k) {
            heard = clock_s();
        }
        p += k;
        n -= (size_t)k;
    }
    return true;
}

/* A container that fills its last packet is followed by an empty one. */
static bool send_end(Mtp *m, uint64_t sent)
{
    if (sent % packet(m) == 0 && m->port->pipe.write(m->port->pipe.ctx, m->wire, 0, STEP_MS) < 0) {
        return lost(m);
    }
    return true;
}

static void head(Mtp *m, uint8_t *p, uint64_t len, uint16_t kind, uint16_t code)
{
    o2n_wr32(p, len < UNKNOWN ? (uint32_t)len : UNKNOWN);
    p[4] = (uint8_t)kind, p[5] = 0;
    p[6] = (uint8_t)code, p[7] = (uint8_t)(code >> 8);
    o2n_wr32(p + 8, m->transaction);
}

static bool respond(Mtp *m, uint16_t code, uint32_t n, ...)
{
    uint8_t r[HEAD + 5 * 4];
    va_list a;
    va_start(a, n);
    for (uint32_t i = 0; i < n; i++) {
        o2n_wr32(r + HEAD + 4 * i, va_arg(a, uint32_t));
    }
    va_end(a);
    head(m, r, HEAD + 4 * n, RESPONSE, code);
    return send_bytes(m, r, HEAD + 4 * n);
}

static void begin_data(Mtp *m)
{
    m->out_len = 0;
    m->no_memory = false;
    more(m, HEAD);
}

static bool send_data(Mtp *m)
{
    if (m->no_memory) {
        return respond(m, FAILED, 0);
    }
    head(m, m->out, m->out_len, DATA, m->code);
    return send_bytes(m, m->out, m->out_len) && send_end(m, m->out_len) && respond(m, OK, 0);
}

static bool is_command(const uint8_t *p, size_t n)
{
    return n >= HEAD && n <= HEAD + 5 * 4 && o2n_rd32(p) == n && rd16(p + 4) == COMMAND;
}

/* The next transfer of the command's data. False at its end, when it was cut
   off (m->ended stays false), or when the computer went on with another
   command, as it does after a cancel. */
static bool refill(Mtp *m)
{
    long heard = clock_s();
    if (m->ended) {
        return false;
    }
    if (stopped(m)) { /* also while bytes still come */
        drop(m);
        return false;
    }
    for (;;) {
        uint64_t left = m->total == UINT64_MAX ? WIRE : m->total - m->got;
        unsigned size = packet(m);
        size_t ask = left >= WIRE ? WIRE : (size_t)((left + size - 1) / size * size);
        int k = m->port->pipe.read(m->port->pipe.ctx, m->in, ask, STEP_MS);
        bool brief = m->port->ended && m->port->ended(m->port->pipe.ctx);
        if (k < 0) {
            return lost(m);
        }
        size_t tail = k > 0 ? (size_t)k % size : 0;
        if (tail && (uint64_t)k != left && is_command(m->in + k - tail, tail)) {
            memmove(m->in, m->in + k - tail, tail);
            m->held = tail;
            return false;
        }
        if (k > 0) {
            m->at = 0;
            m->have = (size_t)k;
            m->got += (uint64_t)k;
            m->ended = m->total == UINT64_MAX ? brief : m->got >= m->total;
            return true;
        }
        if (m->total == UINT64_MAX && brief) {
            m->ended = true;
            return false;
        }
        if (stopped(m) || clock_s() - heard >= QUIET_S) {
            drop(m);
            return false;
        }
    }
}

/* The header of the command's data. */
static bool begin_receive(Mtp *m)
{
    m->total = HEAD; /* until it is read */
    m->got = 0;
    m->ended = false;
    m->at = m->have = 0;
    if (!refill(m)) {
        return false;
    }
    if (m->have < HEAD || rd16(m->in + 4) != DATA) {
        return false;
    }
    uint32_t len = o2n_rd32(m->in);
    m->total = len == UNKNOWN ? UINT64_MAX : len;
    m->at = HEAD;
    /* The header alone in a packet of its own is not the end. */
    m->ended = m->total == UINT64_MAX
                   ? m->have != HEAD && m->port->ended && m->port->ended(m->port->pipe.ctx)
                   : m->got >= m->total;
    return true;
}

/* Up to n bytes of it; fewer only at its end. */
static size_t receive(Mtp *m, uint8_t *to, size_t n)
{
    size_t done = 0;
    while (done < n) {
        if (m->at == m->have && !refill(m)) {
            break;
        }
        size_t k = m->have - m->at < n - done ? m->have - m->at : n - done;
        if (to) {
            memcpy(to + done, m->in + m->at, k);
        }
        m->at += k;
        done += k;
    }
    return done;
}

/* The whole of it, when it is small: the length, or -1. */
static int receive_small(Mtp *m, uint8_t *to, size_t room)
{
    if (!begin_receive(m)) {
        return -1;
    }
    size_t n = receive(m, to, room);
    if (n == room) {
        while (receive(m, NULL, WIRE) == WIRE) {
        }
    }
    return m->ended ? (int)n : -1;
}

/* --- Between USB and the card -------------------------------------------- */

static uint8_t *lane_room(Lane *l) /* NULL: given up */
{
    pthread_mutex_lock(&l->lock);
    while (!l->failed && l->filled - l->taken == PIECES) {
        pthread_cond_wait(&l->moved, &l->lock);
    }
    uint8_t *p = l->failed ? NULL : l->piece[l->filled % PIECES];
    pthread_mutex_unlock(&l->lock);
    return p;
}

static void lane_put(Lane *l, size_t n, bool over)
{
    pthread_mutex_lock(&l->lock);
    if (n) {
        l->len[l->filled++ % PIECES] = n;
    }
    l->over = l->over || over;
    pthread_cond_broadcast(&l->moved);
    pthread_mutex_unlock(&l->lock);
}

static uint8_t *lane_next(Lane *l, size_t *n) /* NULL: all taken */
{
    pthread_mutex_lock(&l->lock);
    while (l->filled == l->taken && !l->over) {
        pthread_cond_wait(&l->moved, &l->lock);
    }
    uint32_t k = l->taken % PIECES;
    uint8_t *p = l->filled == l->taken ? NULL : l->piece[k];
    *n = l->len[k];
    pthread_mutex_unlock(&l->lock);
    return p;
}

static void lane_taken(Lane *l, bool failed)
{
    pthread_mutex_lock(&l->lock);
    l->taken++;
    l->failed = l->failed || failed;
    pthread_cond_broadcast(&l->moved);
    pthread_mutex_unlock(&l->lock);
}

static void lane_start(Lane *l, int fd, uint64_t left)
{
    l->filled = l->taken = 0;
    l->over = l->failed = false;
    l->fd = fd;
    l->left = left;
    l->error = 0;
}

static bool write_all(int fd, const uint8_t *p, size_t n, int *error)
{
    while (n) {
        ssize_t k = write(fd, p, n);
        if (k <= 0) {
            *error = k ? errno : ENOSPC;
            return false;
        }
        p += k;
        n -= (size_t)k;
    }
    return true;
}

static void *card_writes(void *arg)
{
    Lane *l = arg;
    size_t n;
    for (uint8_t *p; (p = lane_next(l, &n));) {
        bool ok = l->failed || write_all(l->fd, p, n, &l->error);
        lane_taken(l, !ok);
    }
    return NULL;
}

static void *card_reads(void *arg)
{
    Lane *l = arg;
    uint8_t *p;
    while (l->left && (p = lane_room(l))) {
        size_t want = l->left < PIECE ? (size_t)l->left : PIECE, n = 0;
        while (n < want) {
            ssize_t k = read(l->fd, p + n, want - n);
            if (k <= 0) {
                l->error = k ? errno : EIO;
                break;
            }
            n += (size_t)k;
        }
        l->left -= n;
        lane_put(l, n, n < want);
        if (n < want) {
            return NULL;
        }
    }
    lane_put(l, 0, true);
    return NULL;
}

/* The command's data into the open file. Returns the response. */
static uint16_t to_card(Mtp *m, int fd, uint64_t *size)
{
    Lane *l = &m->lane;
    pthread_t t;
    bool thread = false;
    *size = 0;
    lane_start(l, fd, 0);
    for (;;) {
        uint8_t *p = lane_room(l);
        /* After an error the rest is still read, or the computer would take
           the answer for something else. */
        size_t n = receive(m, p, PIECE);
        bool last = n < PIECE || (m->ended && m->at == m->have);
        if (!thread && !last) {
            thread = pthread_create(&t, NULL, card_writes, l) == 0;
        }
        *size += n;
        m->now.done = *size;
        notify_watch(m);
        if (p) {
            lane_put(l, n, last);
            if (!thread && n) {
                lane_taken(l, !write_all(fd, p, n, &l->error));
            }
        }
        if (last) {
            break;
        }
    }
    lane_put(l, 0, true);
    if (thread) {
        pthread_join(t, NULL);
    }
    return !m->ended ? CUT : !l->failed ? OK : l->error == ENOSPC ? CARD_FULL : FAILED;
}

/* size bytes of the open file as the command's data, and the response. */
static bool from_card(Mtp *m, int fd, uint64_t size, bool part)
{
    Lane *l = &m->lane;
    pthread_t t;
    size_t at = HEAD, n;
    uint64_t sent = 0;
    bool ok = true, thread = false;
    lane_start(l, fd, size);
    head(m, m->wire, HEAD + size, DATA, m->code);
    if (size > PIECE) {
        thread = pthread_create(&t, NULL, card_reads, l) == 0;
        if (!thread) {
            l->over = true;
            l->error = ENOMEM;
        }
    } else {
        card_reads(l);
    }
    for (uint8_t *p; (p = lane_next(l, &n)); lane_taken(l, !ok)) {
        for (size_t o = 0; ok && o < n;) {
            size_t k = n - o < WIRE - at ? n - o : WIRE - at;
            memcpy(m->wire + at, p + o, k);
            at += k;
            o += k;
            if (at == WIRE) {
                ok = send_bytes(m, m->wire, at);
                at = 0;
            }
            sent += k;
        }
        m->now.done = sent;
        notify_watch(m);
        if (ok && stopped(m)) {
            ok = lost(m);
        }
        if (!ok) {
            lane_taken(l, true);
            break;
        }
    }
    if (thread) {
        pthread_join(t, NULL);
    }
    ok = ok && (!at || send_bytes(m, m->wire, at)) && send_end(m, HEAD + sent);
    if (!ok) {
        return false;
    }
    if (sent != size) {
        O2N_INFO("mtp: %s: %s after %llu of %llu bytes", m->now.name, strerror(l->error),
                 (unsigned long long)sent, (unsigned long long)size);
        return respond(m, CUT, 0);
    }
    return part ? respond(m, OK, 1, (uint32_t)size) : respond(m, OK, 0);
}

static void show(Mtp *m, const Item *i, bool to_card, uint64_t total)
{
    snprintf(m->now.name, sizeof(m->now.name), "%s", name_of(m, i));
    m->now.to_card = to_card;
    m->now.done = 0;
    m->now.total = total;
    notify_watch(m);
}

static void shown(Mtp *m, bool whole)
{
    m->now.name[0] = 0;
    m->now.files += whole;
    notify_watch(m);
}

/* --- The commands -------------------------------------------------------- */

static bool device_info(Mtp *m)
{
    begin_data(m);
    add(m, 100, 2);
    add(m, 6, 4); /* MTP's own extension */
    add(m, 100, 2);
    add_text(m, "microsoft.com: 1.0; android.com: 1.0;");
    add(m, 0, 2);
    add(m, sizeof(OPERATIONS) / 2, 4);
    for (size_t i = 0; i < sizeof(OPERATIONS) / 2; i++) {
        add(m, OPERATIONS[i], 2);
    }
    add(m, 0, 4); /* events */
    add(m, 1, 4);
    add(m, DEVICE_NAME, 2);
    add(m, 0, 4); /* what it can take pictures as */
    add(m, 2, 4);
    add(m, FMT_FILE, 2);
    add(m, FMT_FOLDER, 2);
    add_text(m, "Nintendo");
    add_text(m, O2N_LINK_NAME);
    add_text(m, "1.0");
    add_text(m, O2N_LINK_NAME);
    return send_data(m);
}

static bool storage_info(Mtp *m)
{
    char p[PATH];
    if (m->par[0] != STORAGE) {
        return respond(m, NO_STORAGE, 0);
    }
    path_of(m, 0, p);
#ifdef _WIN32
    ULARGE_INTEGER capacity = {0}, available = {0};
    GetDiskFreeSpaceExA(p, &available, &capacity, NULL);
    uint64_t total = capacity.QuadPart, space = available.QuadPart;
#else
    struct statvfs v = {0};
    statvfs(p, &v);
    uint64_t unit = v.f_frsize ? v.f_frsize : v.f_bsize;
    uint64_t total = (uint64_t)v.f_blocks * unit, space = (uint64_t)v.f_bavail * unit;
#endif
    begin_data(m);
    add(m, 4, 2); /* removable memory */
    add(m, 2, 2); /* folders */
    add(m, 0, 2); /* read and write */
    add(m, total, 8);
    add(m, space, 8);
    add(m, UNKNOWN, 4);
    add_text(m, m->card->label);
    add_text(m, "");
    return send_data(m);
}

typedef struct {
    Mtp *m;
    uint32_t parent;
    uint32_t *found;
    uint32_t n, room;
    bool no_memory;
} Listing;

static void found(void *to, const char *name, uint64_t size, bool folder)
{
    Listing *l = to;
    uint32_t h = known(l->m, l->parent, name, size, folder);
    if (h && l->n == l->room) {
        uint32_t room = l->room * 2 + 256;
        uint32_t *p = realloc(l->found, room * sizeof(uint32_t));
        if (p) {
            l->found = p;
            l->room = room;
        } else {
            h = 0;
        }
    }
    if (h) {
        l->found[l->n++] = h;
    } else {
        l->no_memory = true;
    }
}

/* What is in a folder (0: the top), or with deep in all below it too. */
static uint16_t look(Mtp *m, uint32_t folder, bool deep, Listing *l)
{
    char p[PATH];
    *l = (Listing){ .m = m, .parent = folder };
    if (folder && (!item_of(m, folder) || !m->item[folder - 1].folder)) {
        return item_of(m, folder) ? NO_PARENT : NO_OBJECT;
    }
    if (!path_of(m, folder, p) || list(m, p, found, l)) {
        return NO_OBJECT;
    }
    for (uint32_t i = 0; deep && i < l->n && !stopped(m); i++) {
        if (m->item[l->found[i] - 1].folder && path_of(m, l->found[i], p)) {
            l->parent = l->found[i];
            list(m, p, found, l);
        }
    }
    return l->no_memory ? FAILED : OK;
}

static bool handles(Mtp *m)
{
    Listing l;
    if (m->par[0] != STORAGE && m->par[0] != ALL) {
        return respond(m, NO_STORAGE, 0);
    }
    uint16_t rc = look(m, m->par[2] == ALL ? 0 : m->par[2], m->par[2] == 0, &l);
    uint32_t n = 0;
    begin_data(m);
    add(m, 0, 4);
    for (uint32_t i = 0; i < l.n; i++) {
        bool folder = m->item[l.found[i] - 1].folder;
        if (!m->par[1] || m->par[1] == ALL || m->par[1] == (folder ? FMT_FOLDER : FMT_FILE)) {
            add(m, l.found[i], 4);
            n++;
        }
    }
    free(l.found);
    if (rc != OK) {
        return respond(m, rc, 0);
    }
    if (m->code == GET_COUNT) {
        return respond(m, OK, 1, n);
    }
    if (!m->no_memory) {
        o2n_wr32(m->out + HEAD, n);
    }
    return send_data(m);
}

static void add_time(Mtp *m, uint32_t handle)
{
    char p[PATH], t[20] = "";
    struct stat st;
    struct tm tm;
    if (path_of(m, handle, p) && !stat(p, &st) && st.st_mtime > 0) {
        time_t at = st.st_mtime;
#ifdef _WIN32
        if (localtime_s(&tm, &at) == 0) {
#else
        if (localtime_r(&at, &tm)) {
#endif
            strftime(t, sizeof(t), "%Y%m%dT%H%M%S", &tm);
        }
    }
    add_text(m, t);
}

static bool info(Mtp *m)
{
    const Item *i = item_of(m, m->par[0]);
    if (!i) {
        return respond(m, NO_OBJECT, 0);
    }
    begin_data(m);
    add(m, STORAGE, 4);
    add(m, i->folder ? FMT_FOLDER : FMT_FILE, 2);
    add(m, 0, 2);
    add(m, i->size < UNKNOWN ? i->size : UNKNOWN, 4);
    add(m, 0, 2 + 4 + 4 + 4 + 4 + 4 + 4); /* no small picture */
    add(m, i->parent, 4);
    add(m, i->folder, 2);
    add(m, 0, 4 + 4);
    add_text(m, name_of(m, i));
    add_text(m, "");
    add_time(m, m->par[0]);
    add_text(m, "");
    return send_data(m);
}

static bool get(Mtp *m, uint64_t from, uint64_t max, bool part)
{
    char p[PATH];
    struct stat st;
    const Item *i = item_of(m, m->par[0]);
    int fd = i && !i->folder && path_of(m, m->par[0], p) ? open(p, O_RDONLY | O_BINARY) : -1;
    if (fd < 0) {
        return respond(m, NO_OBJECT, 0);
    }
    if (fstat(fd, &st) || from > (uint64_t)st.st_size ||
        (from && lseek(fd, (off_t)from, SEEK_SET) < 0)) {
        close(fd);
        return respond(m, BAD_PARAMETER, 0);
    }
    uint64_t left = (uint64_t)st.st_size - from, n = left < max ? left : max;
    show(m, i, false, n);
    bool ok = from_card(m, fd, n, part);
    close(fd);
    shown(m, ok && !part);
    return ok;
}

/* A folder with all in it. What cannot go stays, and so do its folders. */
typedef struct {
    Mtp *m;
    const char *path;
    char *names;
    size_t len, room;
    bool failed;
} Gone;

static void to_go(void *to, const char *name, uint64_t size, bool folder)
{
    Gone *g = to;
    size_t n = strlen(name) + 2;
    (void)size;
    if (g->len + n > g->room) {
        char *p = realloc(g->names, (g->len + n) * 2 + 1024);
        if (!p) {
            g->failed = true;
            return;
        }
        g->names = p;
        g->room = (g->len + n) * 2 + 1024;
    }
    g->names[g->len] = folder ? 'd' : 'f';
    memcpy(g->names + g->len + 1, name, n - 1);
    g->len += n;
}

static bool delete_all(Mtp *m, const char *path, int depth)
{
    Gone g = { .m = m, .path = path };
    bool ok = depth < 64 && !list(m, path, to_go, &g) && !g.failed;
    char *p = ok ? malloc(PATH) : NULL;
    ok = ok && p;
    for (size_t at = 0; p && at < g.len; at += strlen(g.names + at) + 1) {
        bool fits = snprintf(p, PATH, "%s/%s", path, g.names + at + 1) < PATH;
        ok = fits && (g.names[at] == 'd' ? delete_all(m, p, depth + 1) : !unlink(p)) && ok;
    }
    free(p);
    free(g.names);
    return ok && !rmdir(path);
}

static bool delete_object(Mtp *m)
{
    char p[PATH];
    const Item *i = item_of(m, m->par[0]);
    if (m->par[0] == ALL) {
        return respond(m, DENIED, 0); /* the whole card */
    }
    if (!i || !path_of(m, m->par[0], p)) {
        return respond(m, NO_OBJECT, 0);
    }
    bool folder = i->folder;
    if (folder ? !delete_all(m, p, 0) : unlink(p) != 0) {
        return respond(m, folder ? PARTLY_DELETED : DENIED, 0);
    }
    forget(m, m->par[0]);
    return respond(m, OK, 0);
}

static int make_file(Mtp *m, const char *path, bool big)
{
    if (m->card->create) {
        return m->card->create(path, big);
    }
    int fd = open(path, O_WRONLY | O_BINARY | O_CREAT | O_TRUNC, 0666);
    return fd < 0 ? -1 : close(fd);
}

static bool send_info(Mtp *m)
{
    uint8_t d[1024];
    char name[O2N_MTP_NAME], p[PATH];
    size_t at = 52;
    int n = receive_small(m, d, sizeof(d));
    m->to_send = 0;
    if (n < 0) {
        return m->gone ? false : m->held || respond(m, CUT, 0);
    }
    if (m->par[0] && m->par[0] != STORAGE) {
        return respond(m, NO_STORAGE, 0);
    }
    uint32_t parent = m->par[1] == ALL ? 0 : m->par[1];
    if (parent && (!item_of(m, parent) || !m->item[parent - 1].folder)) {
        return respond(m, NO_PARENT, 0);
    }
    if ((size_t)n < at || !get_text(d, (size_t)n, &at, name) || !good_name(name) ||
        !child_of(m, parent, name, p)) {
        return respond(m, BAD_PARAMETER, 0);
    }
    bool folder = rd16(d + 4) == FMT_FOLDER;
    uint32_t size = o2n_rd32(d + 8);
    if (folder) {
        struct stat st;
#ifdef _WIN32
        int rc = mkdir(p);
#else
        int rc = mkdir(p, 0777);
#endif
        if (rc && (stat(p, &st) || !S_ISDIR(st.st_mode))) {
            return respond(m, DENIED, 0);
        }
    } else if (make_file(m, p, size == UNKNOWN)) {
        return respond(m, errno == ENOSPC ? CARD_FULL : DENIED, 0);
    }
    uint32_t h = known(m, parent, name, 0, folder);
    if (!h) {
        return respond(m, FAILED, 0);
    }
    m->to_send = folder ? 0 : h;
    m->to_send_big = size == UNKNOWN;
    return respond(m, OK, 3, STORAGE, parent ? parent : ALL, h);
}

static bool send_object(Mtp *m)
{
    char p[PATH];
    uint64_t size = 0;
    uint32_t h = m->to_send;
    bool begun = begin_receive(m);
    m->to_send = 0;
    if (!begun) {
        return m->gone ? false : m->held || respond(m, CUT, 0);
    }
    Item *i = item_of(m, h);
    int fd = i && path_of(m, h, p) ? open(p, O_WRONLY | O_BINARY | O_TRUNC) : -1;
    if (fd < 0) {
        while (receive(m, NULL, WIRE) == WIRE) {
        }
        return m->gone ? false : m->held || respond(m, h ? DENIED : NO_INFO, 0);
    }
    uint64_t total = m->total == UINT64_MAX ? 0 : m->total - HEAD;
    show(m, i, true, total);
    /* Its room at once: quicker than bit by bit. */
    bool fits = !total || !ftruncate(fd, (off_t)total) || errno != ENOSPC;
    uint16_t rc = to_card(m, fd, &size);
    if (rc == OK && !fits && size > total) {
        rc = CARD_FULL;
    }
    if (rc == OK && ftruncate(fd, (off_t)size)) {
        rc = FAILED;
    }
    if (close(fd) && rc == OK) {
        rc = FAILED;
    }
    i = &m->item[h - 1];
    i->size = size;
    if (rc != OK) {
        O2N_INFO("mtp: %s: not written (%x)", p, rc);
        unlink(p); /* half a file helps nobody */
        forget(m, h);
    }
    shown(m, rc == OK);
    return m->gone ? false : m->held || respond(m, rc, 0);
}

static bool send_part(Mtp *m)
{
    char p[PATH];
    uint64_t size = 0, from = m->par[1] | (uint64_t)m->par[2] << 32;
    bool begun = begin_receive(m);
    if (!begun) {
        return m->gone ? false : m->held || respond(m, CUT, 0);
    }
    Item *i = item_of(m, m->par[0]);
    int fd = i && !i->folder && path_of(m, m->par[0], p) ? open(p, O_WRONLY | O_BINARY) : -1;
    if (fd < 0 || lseek(fd, (off_t)from, SEEK_SET) < 0) {
        while (receive(m, NULL, WIRE) == WIRE) {
        }
        if (fd >= 0) {
            close(fd);
        }
        return m->gone ? false : m->held || respond(m, i ? DENIED : NO_OBJECT, 0);
    }
    show(m, i, true, m->total == UINT64_MAX ? 0 : m->total - HEAD);
    uint16_t rc = to_card(m, fd, &size);
    if (close(fd) && rc == OK) {
        rc = FAILED;
    }
    if (rc == OK && from + size > i->size) {
        i->size = from + size;
    }
    shown(m, false);
    return m->gone ? false : m->held || respond(m, rc, 1, (uint32_t)size);
}

static bool set_length(Mtp *m)
{
    char p[PATH];
    uint64_t size = m->par[1] | (uint64_t)m->par[2] << 32;
    Item *i = item_of(m, m->par[0]);
    if (!i || i->folder || !path_of(m, m->par[0], p)) {
        return respond(m, NO_OBJECT, 0);
    }
    int fd = open(p, O_WRONLY | O_BINARY);
    bool ok = fd >= 0 && !ftruncate(fd, (off_t)size);
    if (fd >= 0 && close(fd)) {
        ok = false;
    }
    if (ok) {
        i->size = size;
    }
    return respond(m, ok ? OK : DENIED, 0);
}

/* Gives a file another name or folder. */
static uint16_t rename_to(Mtp *m, uint32_t handle, uint32_t parent, const char *name)
{
    char from[PATH], to[PATH];
    struct stat st;
    Item *i = item_of(m, handle);
    if (!i || !path_of(m, handle, from)) {
        return NO_OBJECT;
    }
    if (!child_of(m, parent, name, to)) {
        return BAD_VALUE;
    }
    if (strcasecmp(from, to) && !stat(to, &st)) {
        return DENIED;
    }
    for (uint32_t h = parent; h; h = m->item[h - 1].parent) {
        if (h == handle) {
            return NO_PARENT; /* into itself */
        }
    }
    uint32_t at;
    if (!keep_name(m, name, &at)) {
        return FAILED;
    }
    if (rename(from, to)) {
        return DENIED;
    }
    uint32_t old = find(m, parent, name);
    if (old && old != handle) {
        forget(m, old);
    }
    hook_out(m, handle);
    i = &m->item[handle - 1];
    i->parent = parent;
    i->name = at;
    hook_in(m, handle);
    return OK;
}

static bool move_object(Mtp *m)
{
    char name[PATH];
    const Item *i = item_of(m, m->par[0]);
    uint32_t parent = m->par[2] == ALL ? 0 : m->par[2];
    if (!i) {
        return respond(m, NO_OBJECT, 0);
    }
    if (m->par[1] != STORAGE) {
        return respond(m, NO_STORAGE, 0);
    }
    if (parent && (!item_of(m, parent) || !m->item[parent - 1].folder)) {
        return respond(m, NO_PARENT, 0);
    }
    snprintf(name, sizeof(name), "%s", name_of(m, i));
    return respond(m, rename_to(m, m->par[0], parent, name), 0);
}

/* --- Properties ---------------------------------------------------------- */

static size_t prop_index(uint32_t code)
{
    size_t i = 0;
    while (i < PROP_COUNT && PROPS[i].code != code) {
        i++;
    }
    return i;
}

static void add_value(Mtp *m, uint32_t handle, uint16_t code)
{
    const Item *i = &m->item[handle - 1];
    switch (code) {
    case P_STORAGE: add(m, STORAGE, 4); break;
    case P_FORMAT: add(m, i->folder ? FMT_FOLDER : FMT_FILE, 2); break;
    case P_PROTECTION: add(m, 0, 2); break;
    case P_SIZE: add(m, i->size, 8); break;
    case P_PARENT: add(m, i->parent, 4); break;
    case P_UNIQUE: add(m, handle, 16); break;
    case P_MODIFIED: add_time(m, handle); break;
    default: add_text(m, name_of(m, i)); break;
    }
}

static bool props_supported(Mtp *m)
{
    begin_data(m);
    add(m, PROP_COUNT, 4);
    for (size_t i = 0; i < PROP_COUNT; i++) {
        add(m, PROPS[i].code, 2);
    }
    return send_data(m);
}

static bool prop_desc(Mtp *m)
{
    size_t i = prop_index(m->par[0]);
    if (i == PROP_COUNT) {
        return respond(m, NO_PROP, 0);
    }
    uint16_t type = PROPS[i].type;
    begin_data(m);
    add(m, PROPS[i].code, 2);
    add(m, type, 2);
    add(m, PROPS[i].code == P_FILE_NAME, 1); /* can be set */
    add(m, 0, type == T_TEXT ? 1 : type == T_U16 ? 2 : type == T_U32 ? 4 : type == T_U64 ? 8 : 16);
    add(m, 0, 4);
    add(m, PROPS[i].code == P_MODIFIED ? 3 : 0, 1); /* a date */
    return send_data(m);
}

static bool get_prop(Mtp *m)
{
    if (!item_of(m, m->par[0])) {
        return respond(m, NO_OBJECT, 0);
    }
    if (prop_index(m->par[1]) == PROP_COUNT) {
        return respond(m, NO_PROP, 0);
    }
    begin_data(m);
    add_value(m, m->par[0], (uint16_t)m->par[1]);
    return send_data(m);
}

static bool set_prop(Mtp *m)
{
    uint8_t d[1024];
    char name[O2N_MTP_NAME];
    size_t at = 0;
    int n = receive_small(m, d, sizeof(d));
    if (n < 0) {
        return m->gone ? false : m->held || respond(m, CUT, 0);
    }
    const Item *i = item_of(m, m->par[0]);
    if (!i) {
        return respond(m, NO_OBJECT, 0);
    }
    if (m->par[1] != P_FILE_NAME) {
        return respond(m, prop_index(m->par[1]) == PROP_COUNT ? NO_PROP : DENIED, 0);
    }
    if (!get_text(d, (size_t)n, &at, name) || !good_name(name)) {
        return respond(m, BAD_VALUE, 0);
    }
    return respond(m, rename_to(m, m->par[0], i->parent, name), 0);
}

static uint32_t add_props(Mtp *m, uint32_t handle)
{
    uint32_t n = 0;
    for (size_t i = 0; i < PROP_COUNT; i++) {
        if (m->par[2] == ALL || m->par[2] == PROPS[i].code) {
            add(m, handle, 4);
            add(m, PROPS[i].code, 2);
            add(m, PROPS[i].type, 2);
            add_value(m, handle, PROPS[i].code);
            n++;
        }
    }
    return n;
}

static bool prop_list(Mtp *m)
{
    uint32_t handle = m->par[0], depth = m->par[4], n = 0;
    if (m->par[2] == 0) {
        return respond(m, m->par[3] ? BY_GROUP : BAD_PARAMETER, 0);
    }
    if (m->par[2] != ALL && prop_index(m->par[2]) == PROP_COUNT) {
        return respond(m, NO_PROP, 0);
    }
    bool deep = handle == ALL || (handle == 0 && depth == ALL);
    if (!deep && depth > 1) {
        return respond(m, BY_DEPTH, 0);
    }
    begin_data(m);
    add(m, 0, 4);
    if (!deep && handle) {
        if (!item_of(m, handle)) {
            return respond(m, NO_OBJECT, 0);
        }
        n += add_props(m, handle);
    }
    if (deep || !handle || depth == 1) {
        Listing l;
        uint16_t rc = look(m, deep ? 0 : handle, deep, &l);
        for (uint32_t i = 0; rc == OK && i < l.n; i++) {
            n += add_props(m, l.found[i]);
        }
        free(l.found);
        if (rc != OK && rc != NO_PARENT) {
            return respond(m, rc, 0);
        }
    }
    if (!m->no_memory) {
        o2n_wr32(m->out + HEAD, n);
    }
    return send_data(m);
}

static bool device_prop(Mtp *m)
{
    if (m->par[0] != DEVICE_NAME) {
        return respond(m, NO_DEVICE_PROP, 0);
    }
    begin_data(m);
    if (m->code == DEVICE_PROP_DESC) {
        add(m, DEVICE_NAME, 2);
        add(m, T_TEXT, 2);
        add(m, 0, 1);
        add_text(m, O2N_LINK_NAME);
    }
    add_text(m, O2N_LINK_NAME);
    if (m->code == DEVICE_PROP_DESC) {
        add(m, 0, 1);
    }
    return send_data(m);
}

/* --- The loop ------------------------------------------------------------ */

static bool answer(Mtp *m)
{
    if (m->code == GET_DEVICE_INFO) {
        return device_info(m);
    }
    if (m->code == OPEN_SESSION) {
        if (m->session) {
            return respond(m, SESSION_OPEN, 1, 1);
        }
        m->session = m->par[0] != 0;
        forget_all(m);
        return respond(m, m->session ? OK : BAD_PARAMETER, 0);
    }
    if (!m->session) {
        return respond(m, NO_SESSION, 0);
    }
    switch (m->code) {
    case CLOSE_SESSION: m->session = false; return respond(m, OK, 0);
    case GET_STORAGES:
        begin_data(m);
        add(m, 1, 4);
        add(m, STORAGE, 4);
        return send_data(m);
    case GET_STORAGE_INFO: return storage_info(m);
    case GET_COUNT:
    case GET_HANDLES: return handles(m);
    case GET_INFO: return info(m);
    case GET_OBJECT: return get(m, 0, UINT64_MAX, false);
    case GET_PART: return get(m, m->par[1], m->par[2], true);
    case GET_PART_64: return get(m, m->par[1] | (uint64_t)m->par[2] << 32, m->par[3], true);
    case DELETE_OBJECT: return delete_object(m);
    case SEND_INFO: return send_info(m);
    case SEND_OBJECT: return send_object(m);
    case SEND_PART: return send_part(m);
    case TRUNCATE: return set_length(m);
    case BEGIN_EDIT:
    case END_EDIT: return respond(m, item_of(m, m->par[0]) ? OK : NO_OBJECT, 0);
    case MOVE_OBJECT: return move_object(m);
    case PROPS_SUPPORTED: return props_supported(m);
    case PROP_DESC: return prop_desc(m);
    case GET_PROP: return get_prop(m);
    case SET_PROP: return set_prop(m);
    case GET_PROP_LIST: return prop_list(m);
    case DEVICE_PROP_DESC:
    case DEVICE_PROP_VALUE: return device_prop(m);
    default: return respond(m, NO_OPERATION, 0);
    }
}

static void serve(Mtp *m)
{
    while (!stopped(m)) {
        int k = (int)m->held;
        m->held = 0;
        if (!k) {
            k = m->port->pipe.read(m->port->pipe.ctx, m->in, packet(m), STEP_MS);
        }
        if (k < 0) {
            m->session = false; /* the cable, or the computer let go */
            continue;
        }
        if (!is_command(m->in, (size_t)k)) {
            continue; /* what is left of a transfer that was cut off */
        }
        m->code = rd16(m->in + 6);
        m->transaction = o2n_rd32(m->in + 8);
        m->pars = ((uint32_t)k - HEAD) / 4;
        for (uint32_t i = 0; i < 5; i++) {
            m->par[i] = i < m->pars ? o2n_rd32(m->in + HEAD + 4 * i) : 0;
        }
        m->gone = false;
        if (!answer(m)) {
            m->session = false;
            shown(m, false);
        }
    }
}

int o2n_mtp_serve(const O2nMtpPort *port, const O2nMtpCard *card, const O2nMtpWatch *watch)
{
    Mtp *m = calloc(1, sizeof(*m));
    if (!m) {
        return -1;
    }
    m->port = port;
    m->card = card;
    m->watch = watch;
    m->in = o2n_aligned_alloc(0x1000, WIRE);
    m->wire = o2n_aligned_alloc(0x1000, WIRE);
    bool ok = m->in && m->wire;
    for (uint32_t i = 0; i < PIECES; i++) {
        m->lane.piece[i] = o2n_aligned_alloc(0x1000, PIECE);
        ok = ok && m->lane.piece[i];
    }
    pthread_mutex_init(&m->lane.lock, NULL);
    pthread_cond_init(&m->lane.moved, NULL);
    if (ok) {
        serve(m);
        drop(m); /* a read still under way goes into m->in */
    }
    pthread_cond_destroy(&m->lane.moved);
    pthread_mutex_destroy(&m->lane.lock);
    for (uint32_t i = 0; i < PIECES; i++) {
        o2n_aligned_free(m->lane.piece[i]);
    }
    o2n_aligned_free(m->in);
    o2n_aligned_free(m->wire);
    free(m->out);
    free(m->item);
    free(m->names);
    free(m);
    return ok ? 0 : -1;
}
