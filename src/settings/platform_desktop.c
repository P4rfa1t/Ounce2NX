#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <time.h>

#include "install.h"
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
                      unset: not known which titles are installed
     O2N_UI_TITLE_DIR a folder that stands in for a packed title's RomFS
     O2N_UI_CHECK_PAUSE milliseconds the file check waits at each file
     O2N_UI_LANGUAGE  the console's language code (default en-US) */

const char *o2n_ui_root(void)
{
    const char *r = getenv("O2N_SD_ROOT");
    return r && *r ? r : "./sd";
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
static uint32_t d_erase(void *c, uint8_t s, const uint8_t *i) { (void)c, (void)s, (void)i; return 0; }
static uint32_t d_record(void *c, const O2nNspKey *k, const void *d, size_t n)
{
    (void)c, (void)d, (void)n;
    g_installed = k->title_id;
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
                           d_read, d_meta, d_program, d_old, d_unrecord, d_erase, d_record,
                           d_ticket };
    return 0;
}
void o2n_ui_install_close(void) {}

uint32_t o2n_ui_entry_open(uint64_t tid, char *root, size_t rootsz)
{
    return o2n_ui_title_mount(tid, false, root, rootsz);
}
void o2n_ui_entry_close(void) {}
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
