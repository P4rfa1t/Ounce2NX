#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <time.h>

#include "install.h"
#include "net.h"
#include "platform.h"
#include "usb.h"

/* The desktop build answers from the environment, so a screenshot script
   can show each state:
     O2N_SD_ROOT      the Ounce2NX folder (default ./sd)
     O2N_UI_APP_TID   a running application's program ID (hex)
     O2N_UI_APP_SELF  "1": that application is this app (title takeover,
                      or a packed title that opened it)
     O2N_UI_ICON      "same", "different" or "none" (no icon can be read):
                      the icon comparison
     O2N_UI_TITLES    a folder with a file <title ID>.jpg for each installed
                      title: its icon, or empty for one without a picture;
                      unset: not known which titles are installed. A folder
                      <title ID> beside it stands in for what the title
                      holds beside its icon (o2n_ui_entry_open)
     O2N_UI_TITLE_DIR a folder that stands in for a packed title's RomFS
     O2N_UI_PARTS  what games' parts are made of now (scripts/o2n_parts.py)
     O2N_UI_CHECK_PAUSE milliseconds the file check waits at each file
     O2N_UI_LANGUAGE  the console's language code (default en-US) */

const char *o2n_ui_root(void)
{
    const char *r = getenv("O2N_SD_ROOT");
    return r && *r ? r : "./sd";
}

const char *o2n_ui_parts(void)
{
    const char *p = getenv("O2N_UI_PARTS");
    return p ? p : "";
}

void o2n_ui_running_app(O2nUiApp *out)
{
    memset(out, 0, sizeof(*out));
    const char *t = getenv("O2N_UI_APP_TID");
    if (t && *t) {
        const char *self = getenv("O2N_UI_APP_SELF");
        out->tid = strtoull(t, NULL, 16);
        out->pid = 0x51;
        out->self = self && strcmp(self, "1") == 0;
    } else {
        out->rc = 0x10f; /* what pm:dmnt says with no application */
    }
}

uint32_t o2n_ui_end_app(uint64_t pid)
{
    (void)pid;
#ifdef _WIN32
    return (uint32_t)_putenv_s("O2N_UI_APP_TID", "");
#else
    unsetenv("O2N_UI_APP_TID");
    return 0;
#endif
}

static FILE *title_file(uint64_t tid)
{
    const char *d = getenv("O2N_UI_TITLES");
    char path[1024];
    int n = snprintf(path, sizeof(path), "%s/%016llX.jpg", d ? d : "", (unsigned long long)tid);
    return d && *d && n > 0 && (size_t)n < sizeof(path) ? fopen(path, "rb") : NULL;
}

static uint64_t g_installed; /* the title an install put there last */

int o2n_ui_title_installed(uint64_t tid)
{
    const char *d = getenv("O2N_UI_TITLES");
    if (!d || !*d) {
        return -1;
    }
    if (tid && tid == g_installed) {
        return 1;
    }
    FILE *f = title_file(tid);
    if (f) {
        fclose(f);
    }
    return f != NULL;
}

size_t o2n_ui_title_icon(uint64_t tid, uint8_t *buf, size_t cap)
{
    FILE *f = title_file(tid);
    size_t n = f ? fread(buf, 1, cap, f) : 0;
    if (f) {
        fclose(f);
    }
    return n;
}

uint32_t o2n_ui_icon_compare(uint64_t tid, O2nUiIcon *out)
{
    (void)tid;
    memset(out, 0, sizeof(*out));
    const char *v = getenv("O2N_UI_ICON");
    if (v && strcmp(v, "none") == 0) {
        return 0;
    }
    out->cache_bytes = 0x4c2a;
    out->storage_bytes = v && strcmp(v, "different") == 0 ? 0x5180 : 0x4c2a;
    out->same = out->cache_bytes == out->storage_bytes;
    return 0;
}

uint32_t o2n_ui_icon_cache_clear(void)
{
    return 0;
}

uint32_t o2n_ui_title_mount(uint64_t tid, bool own, char *root, size_t rootsz)
{
    (void)tid;
    (void)own;
    const char *d = getenv("O2N_UI_TITLE_DIR");
    if (!d || !*d) {
        return 0x7d402; /* fs: no such title */
    }
    int n = snprintf(root, rootsz, "%s/ounce2nx", d);
    if (n < 0 || (size_t)n >= rootsz) {
        return 0x7d402; /* a cut path would name another folder */
    }
    return 0;
}

void o2n_ui_title_unmount(void)
{
}

void o2n_ui_check_pause(void)
{
    const char *v = getenv("O2N_UI_CHECK_PAUSE");
    long ms = v ? strtol(v, NULL, 10) : 0;
    if (ms > 0) {
        struct timespec t = {ms / 1000, (ms % 1000) * 1000000L};
        nanosleep(&t, NULL);
    }
}

void o2n_ui_console_language(char out[8])
{
    const char *v = getenv("O2N_UI_LANGUAGE");
    memset(out, 0, 8);
    strncpy(out, v && *v ? v : "en-US", 7);
}

/* Install a title: $O2N_UI_INSTALL is the bytes a second an install takes
   (none: the card has room for nothing), and nothing is kept but that the
   title is installed. The cable shows as connected with $O2N_UI_USB set; the
   paths of NSPs in it, with ':' between them, are what the computer then sends
   as one list, as another program does (o2n/nsp_link.h). */
static uint64_t g_rate;
static uint64_t g_updated[8]; /* titles this run has updated */
static unsigned g_updates;
static bool no_busy(void *c, uint64_t t) { (void)c, (void)t; return false; }
static uint32_t d_room(void *c, uint64_t *n) { (void)c; *n = g_rate ? 1ull << 40 : 0; return 0; }
static uint32_t d_has(void *c, const uint8_t *i, bool *o) { (void)c, (void)i; *o = false; return 0; }
static uint32_t d_begin(void *c, const uint8_t *i, uint64_t n) { (void)c, (void)i, (void)n; return 0; }
static uint8_t g_meta[0x4000];
static size_t g_meta_len;
static uint32_t d_write(void *c, const uint8_t *i, uint64_t off, const void *d, size_t n)
{
    (void)c, (void)i;
    if (off == 0 && n > 4 && !memcmp(d, "META", 4)) { /* a made-up title's content list */
        g_meta_len = n - 4 < sizeof(g_meta) ? n - 4 : sizeof(g_meta);
        memcpy(g_meta, (const uint8_t *)d + 4, g_meta_len);
    } else if (g_rate) {
        usleep((useconds_t)(n * 1000000ull / g_rate));
    }
    return 0;
}
static uint32_t d_id(void *c, const uint8_t *i) { (void)c, (void)i; return 0; }
static void d_discard(void *c, const uint8_t *i) { (void)c, (void)i; }
static uint32_t d_read(void *c, const uint8_t *i, uint64_t off, void *b, size_t n)
{
    (void)c, (void)i, (void)off;
    memset(b, 0, n);
    return 0;
}
static uint32_t d_meta(void *c, const uint8_t *i, uint8_t *b, size_t cap, size_t *got)
{
    (void)c, (void)i;
    *got = g_meta_len < cap ? g_meta_len : cap;
    memcpy(b, g_meta, *got);
    return 0;
}
static uint32_t d_program(void *c, uint64_t t, uint8_t *i, bool *there)
{
    (void)c, (void)t, (void)i;
    *there = true;
    return 0;
}
static uint32_t d_old(void *c, const O2nNspKey *k, O2nNspOld *l, uint32_t cap, uint32_t *n)
{
    (void)c, (void)k, (void)cap;
    memset(l, 0, sizeof(*l));
    l->id[0] = 1;
    l->size = 8200000000ull;
    l->here = g_rate != 0;
    *n = 1;
    return 0;
}
static uint32_t d_unrecord(void *c, const O2nNspKey *k, bool all) { (void)c, (void)k, (void)all; return 0; }
static uint32_t d_named(void *c, uint8_t s, const uint8_t *i, bool *o) { (void)c, (void)s, (void)i; *o = false; return 0; }
static uint32_t d_erase(void *c, uint8_t s, const uint8_t *i) { (void)c, (void)s, (void)i; return 0; }
static uint32_t d_record(void *c, const O2nNspKey *k, const void *d, size_t n)
{
    (void)c, (void)d, (void)n;
    if (k->type == O2N_NSP_UPDATE) {
        g_updated[g_updates++ % 8] = k->app;
    } else {
        g_installed = k->title_id;
    }
    return 0;
}

static uint32_t d_ticket(void *c, const void *t, size_t ts, const void *e, size_t es)
{
    (void)c, (void)t, (void)ts, (void)e, (void)es;
    return 0;
}

uint32_t o2n_ui_install_open(O2nNspTarget *out)
{
    const char *v = getenv("O2N_UI_INSTALL");
    g_rate = v ? strtoull(v, NULL, 0) : 0;
    *out = (O2nNspTarget){ NULL, no_busy, d_room, d_has, d_begin, d_write, d_id, d_discard,
                           d_read, d_meta, d_program, d_old, d_unrecord, d_named, d_erase,
                           d_record, d_ticket };
    return 0;
}
void o2n_ui_install_close(void) {}

uint32_t o2n_ui_entry_open(uint64_t tid, char *root, size_t rootsz)
{
    const char *d = getenv("O2N_UI_TITLES");
    char path[1024];
    int n = snprintf(path, sizeof(path), "%s/%016llX", d ? d : "", (unsigned long long)tid);
    for (int i = 0; i < 8; i++) {
        if (tid && g_updated[i] == tid) {
            n = snprintf(path, sizeof(path), "%s/updated", d ? d : "");
        }
    }
    if (d && *d && n > 0 && (size_t)n < sizeof(path) && access(path, F_OK) == 0) {
        n = snprintf(root, rootsz, "%s/ounce2nx", path);
        return n < 0 || (size_t)n >= rootsz ? 0x7d402 : 0; /* fs: no such title */
    }
    return o2n_ui_title_mount(tid, false, root, rootsz);
}
void o2n_ui_entry_close(void) {}

/* Updates of titles, made before: $O2N_UI_TITLE_UPDATE/<title ID>.nsp. */
static struct {
    FILE *f;
} g_up;
static int up_open(void *c, uint64_t off, uint64_t len)
{
    (void)c, (void)len;
    return fseek(g_up.f, (long)off, SEEK_SET);
}
static int up_read(void *c, void *b, size_t n)
{
    (void)c;
    return fread(b, 1, n, g_up.f) == n ? 0 : -1;
}
O2nTupEnd o2n_ui_title_update(uint64_t tid, bool patches, const O2nKeyset *keys, const char *app,
                              bool (*go)(void *, uint64_t, uint64_t), void *ctx,
                              O2nNspSource *nsp, char *why, size_t whysz)
{
    (void)patches, (void)keys, (void)app;
    const char *d = getenv("O2N_UI_TITLE_UPDATE");
    char path[1024];
    struct stat st;
    o2n_ui_title_update_close();
    for (int i = 0; i < 20; i++) {
        usleep(g_rate ? 40000 : 0);
        if (!go(ctx, (uint64_t)i, 20)) {
            snprintf(why, whysz, "stopped");
            return O2N_TUP_STOPPED;
        }
    }
    snprintf(path, sizeof(path), "%s/%016llx.nsp", d ? d : "", (unsigned long long)tid);
    g_up.f = fopen(path, "rb");
    if (!g_up.f || fstat(fileno(g_up.f), &st) != 0) {
        snprintf(why, whysz, "no %s", path);
        return O2N_TUP_DAMAGED;
    }
    *nsp = (O2nNspSource){ NULL, "update.nsp", (uint64_t)st.st_size, up_open, up_read, NULL,
                           true };
    return O2N_TUP_OK;
}
void o2n_ui_title_update_close(void)
{
    if (g_up.f) {
        fclose(g_up.f);
    }
    memset(&g_up, 0, sizeof(g_up));
}

void o2n_ui_stay_awake(bool on) { (void)on; }
static struct {
    uint8_t out[4096], in[4096]; /* to the console, and its request so far */
    size_t len, sent, got;
    FILE *nsp;
    uint64_t left; /* of the NSP, to send after out */
} g_pc;
static int pc_read(void *c, void *b, size_t n, unsigned ms)
{
    (void)c;
    size_t k = 0;
    if (g_pc.sent < g_pc.len) {
        k = n < g_pc.len - g_pc.sent ? n : g_pc.len - g_pc.sent;
        memcpy(b, g_pc.out + g_pc.sent, k);
        g_pc.sent += k;
    } else if (g_pc.left) {
        k = fread(b, 1, n < g_pc.left ? n : g_pc.left, g_pc.nsp);
        g_pc.left -= k;
    } else {
        usleep(ms * 1000);
    }
    return (int)k;
}
static int pc_write(void *c, const void *b, size_t n, unsigned ms)
{
    (void)c, (void)ms;
    uint64_t range[3]; /* the size, the offset and the length of the path after them */
    if (!g_pc.len || g_pc.got + n >= sizeof(g_pc.in)) {
        return -1;
    }
    memcpy(g_pc.in + g_pc.got, b, n);
    g_pc.got += n;
    memcpy(range, g_pc.in + 32, sizeof(range));
    if (g_pc.in[8] != 1) { /* the list is done */
        g_pc.got = 0;
    } else if (g_pc.got >= 64 && g_pc.got == 64 + range[2]) {
        g_pc.in[g_pc.got] = 0;
        if (g_pc.nsp) {
            fclose(g_pc.nsp);
        }
        g_pc.nsp = fopen((const char *)g_pc.in + 64, "rb");
        if (!g_pc.nsp || fseek(g_pc.nsp, (long)range[1], SEEK_SET)) {
            return -1;
        }
        memset(g_pc.out, 0, 32);
        memcpy(g_pc.out, "TUC0", 4);
        g_pc.len = 32;
        g_pc.sent = g_pc.got = 0;
        g_pc.left = range[0];
    }
    return (int)n;
}
bool o2n_ui_usb_open(O2nUsbKind kind, O2nMtpPort *out)
{
    const char *v = getenv("O2N_UI_USB");
    memset(&g_pc, 0, sizeof(g_pc));
    if (kind == O2N_USB_INSTALL && v && strchr(v, '/')) {
        uint32_t n = (uint32_t)snprintf((char *)g_pc.out + 16, sizeof(g_pc.out) - 16, "%s", v);
        for (char *s = (char *)g_pc.out + 16; (s = strchr(s, ':')) != NULL;) {
            *s = '\n';
        }
        memcpy(g_pc.out, "TUL0", 4);
        memcpy(g_pc.out + 4, &n, 4);
        g_pc.len = 16 + n;
    }
    *out = (O2nMtpPort){ { NULL, pc_read, pc_write }, NULL, NULL, NULL };
    return true;
}
void o2n_ui_usb_close(void) {}
bool o2n_ui_usb_connected(void) { return getenv("O2N_UI_USB") != NULL; }
void o2n_ui_address(char out[16]) { snprintf(out, 16, "192.168.1.20"); }
void o2n_ui_card(O2nMtpCard *out) { *out = (O2nMtpCard){ o2n_ui_root(), "SD card", NULL, NULL }; }

/* GitHub is the folder $O2N_UI_NET: latest.json is its answer about the
   newest release, Ounce2NX.nro the release's file. Without the folder there
   is no network; without a file in it GitHub answers 404. $O2N_UI_NET_RATE:
   bytes a second. */
static struct {
    FILE *f;
    char head[160];
    size_t len, sent;
} g_web;

static int w_open(O2nNet *net, const char *host)
{
    const char *d = getenv("O2N_UI_NET");
    char path[1024];
    (void)net;
    if (!d || !*d) {
        return -O2N_UP_OFFLINE;
    }
    struct stat st = { 0 };
    snprintf(path, sizeof(path), "%s/%s", d,
             strcmp(host, "api.github.com") ? "Ounce2NX.nro" : "latest.json");
    g_web.f = fopen(path, "rb");
    if (g_web.f) {
        fstat(fileno(g_web.f), &st);
    }
    g_web.len = (size_t)snprintf(g_web.head, sizeof(g_web.head),
                                 "HTTP/1.1 %s\r\nContent-Length: %lld\r\n\r\n",
                                 g_web.f ? "200 OK" : "404 Not Found", (long long)st.st_size);
    g_web.sent = 0;
    return 0;
}
static int w_read(O2nNet *net, void *b, size_t n)
{
    const char *rate = getenv("O2N_UI_NET_RATE");
    if (g_web.sent < g_web.len) {
        size_t k = g_web.len - g_web.sent;
        k = n < k ? n : k;
        memcpy(b, g_web.head + g_web.sent, k);
        g_web.sent += k;
        const char *way = getenv("O2N_UI_NET_DELAY");
        usleep(way ? (useconds_t)strtoul(way, NULL, 0) * 1000 : 0); /* the way there */
        return (int)k;
    }
    if (rate) {
        n = n < 4096 ? n : 4096;
        usleep((useconds_t)(n * 1000000ull / strtoull(rate, NULL, 0)));
    }
    return !o2n_net_go(net) ? -O2N_UP_STOPPED : g_web.f ? (int)fread(b, 1, n, g_web.f) : 0;
}
static int w_write(O2nNet *net, const void *b, size_t n)
{
    (void)net, (void)b, (void)n;
    return 0;
}
static void w_close(O2nNet *net)
{
    (void)net;
    if (g_web.f) {
        fclose(g_web.f);
    }
    g_web.f = NULL;
}
void o2n_ui_net(O2nNet *net)
{
    net->open = w_open;
    net->read = w_read;
    net->write = w_write;
    net->close = w_close;
}
void o2n_ui_net_cancel(void) {}
const char *o2n_ui_home(void)
{
    static char path[1024];
    snprintf(path, sizeof(path), "%s/Ounce2NX.nro", o2n_ui_root());
    return path;
}
bool o2n_ui_can_restart(void) { return getenv("O2N_UI_NO_RESTART") == NULL; }
void o2n_ui_restart(void) { fprintf(stderr, "restart: %s\n", o2n_ui_home()); }
