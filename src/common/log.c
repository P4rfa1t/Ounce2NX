#include "o2n/log.h"

#include <stdarg.h>
#include <stdbool.h>

#include "o2n/util.h"

#define RING_SLOTS 8192u /* power of two; 8192 * 256 B = 2 MiB */
#define RING_MASK (RING_SLOTS - 1)

typedef struct {
    uint64_t seq; /* index + 1 once committed */
    uint16_t len;
    char text[256 - 8 - 2];
} Slot;

_Static_assert(sizeof(Slot) == 256, "log slot size");

static Slot g_ring[RING_SLOTS];
static uint64_t g_head;
static uint64_t g_tail;
static uint64_t g_dropped;
static int g_level = O2N_LOG_INFO;

static const char *const k_prefix[] = {"E ", "I ", "D ", "T "};

void o2n_log_set_level(int level)
{
    __atomic_store_n(&g_level, level, __ATOMIC_RELAXED);
}

int o2n_log_get_level(void)
{
    return __atomic_load_n(&g_level, __ATOMIC_RELAXED);
}

static void commit(const char *text, size_t len)
{
    uint64_t idx = __atomic_fetch_add(&g_head, 1, __ATOMIC_RELAXED);
    Slot *s = &g_ring[idx & RING_MASK];
    /* Invalidate first so a concurrent reader of a lapped slot sees a change. */
    __atomic_store_n(&s->seq, 0, __ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    if (len > sizeof(s->text)) {
        len = sizeof(s->text);
    }
    o2n_memcpy(s->text, text, len);
    s->len = (uint16_t)len;
    __atomic_store_n(&s->seq, idx + 1, __ATOMIC_RELEASE);
}

void o2n_log_raw(const char *text, size_t len)
{
    commit(text, len);
}

void o2n_log(int level, const char *fmt, ...)
{
    if (level > o2n_log_get_level()) {
        return;
    }
    char line[O2N_LOG_LINE_MAX];
    int lv = level < 0 ? 0 : (level > 3 ? 3 : level);
    size_t pre = o2n_strlcpy(line, k_prefix[lv], sizeof(line));
    va_list ap;
    va_start(ap, fmt);
    int n = o2n_vsnprintf(line + pre, sizeof(line) - pre, fmt, ap);
    va_end(ap);
    size_t len = pre + (n < 0 ? 0 : (size_t)n);
    if (len >= sizeof(line)) {
        len = sizeof(line) - 1;
    }
    commit(line, len);
}

/* Where a piece of at most room bytes of text ends: after the last ", " or
   "; " in its second half, else at room. */
static size_t piece_end(const char *text, size_t len, size_t room)
{
    if (len <= room) {
        return len;
    }
    for (size_t i = room; i > room / 2; i--) {
        if (text[i - 1] == ' ' && (text[i - 2] == ',' || text[i - 2] == ';')) {
            return i;
        }
    }
    return room;
}

void o2n_log_long(int level, const char *fmt, ...)
{
    if (level > o2n_log_get_level()) {
        return;
    }
    char buf[O2N_LOG_LONG_MAX];
    va_list ap;
    va_start(ap, fmt);
    int n = o2n_vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    size_t len = n < 0 ? 0 : (size_t)n;
    if (len >= sizeof(buf)) {
        len = sizeof(buf) - 1;
    }
    /* The tag: the text up to and with the first ": ", if it is short. */
    size_t tag = 0;
    for (size_t i = 0; i + 1 < len && i < 40; i++) {
        if (buf[i] == ':' && buf[i + 1] == ' ') {
            tag = i + 2;
            break;
        }
    }
    int lv = level < 0 ? 0 : (level > 3 ? 3 : level);
    size_t at = 0;
    do {
        char line[O2N_LOG_LINE_MAX];
        size_t pre = o2n_strlcpy(line, k_prefix[lv], sizeof(line));
        if (at) {
            o2n_memcpy(line + pre, buf, tag);
            pre += tag;
            line[pre++] = ' ';
            line[pre++] = ' ';
        }
        size_t take = piece_end(buf + at, len - at, sizeof(line) - 1 - pre);
        o2n_memcpy(line + pre, buf + at, take);
        size_t ll = pre + take;
        while (ll > pre && line[ll - 1] == ' ') {
            ll--;
        }
        commit(line, ll);
        at += take;
        while (at < len && buf[at] == ' ') {
            at++;
        }
    } while (at < len);
}

size_t o2n_log_recent(char *out, size_t cols, size_t n)
{
    if (!n || !cols) {
        return 0;
    }
    uint64_t head = __atomic_load_n(&g_head, __ATOMIC_ACQUIRE);
    uint64_t oldest = head > RING_SLOTS ? head - RING_SLOTS : 0;
    size_t got = 0;
    /* Newest first into the end of out, then moved to the front. */
    for (uint64_t idx = head; idx > oldest && got < n && head - idx < 4 * n + 8; idx--) {
        Slot *s = &g_ring[(idx - 1) & RING_MASK];
        uint64_t seq = __atomic_load_n(&s->seq, __ATOMIC_ACQUIRE);
        if (seq != idx) {
            continue;
        }
        size_t len = s->len;
        if (len > sizeof(s->text)) {
            len = sizeof(s->text);
        }
        if (len > cols - 1) {
            len = cols - 1;
        }
        char *dst = out + (n - 1 - got) * cols;
        o2n_memcpy(dst, s->text, len);
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (__atomic_load_n(&s->seq, __ATOMIC_RELAXED) != seq) {
            continue;
        }
        while (len && (dst[len - 1] == '\n' || dst[len - 1] == '\r')) {
            len--;
        }
        dst[len] = 0;
        got++;
    }
    if (got < n) {
        /* Down to the front; forward copy is safe as dst < src. */
        const char *src = out + (n - got) * cols;
        for (size_t i = 0; i < got * cols; i++) {
            out[i] = src[i];
        }
    }
    return got;
}

size_t o2n_log_drain(O2nLogSink sink, void *ctx, size_t max_lines)
{
    if (!max_lines) {
        return 0;
    }
    uint64_t head = __atomic_load_n(&g_head, __ATOMIC_ACQUIRE);
    if (head - g_tail > RING_SLOTS) {
        uint64_t skip = head - g_tail - RING_SLOTS;
        __atomic_fetch_add(&g_dropped, skip, __ATOMIC_RELAXED);
        g_tail += skip;
    }
    size_t lines = 0;
    char buf[sizeof(((Slot *)0)->text)];
    for (size_t scanned = 0; scanned < max_lines && g_tail != head; scanned++) {
        uint64_t tail = g_tail;
        Slot *s = &g_ring[tail & RING_MASK];
        uint64_t seq = __atomic_load_n(&s->seq, __ATOMIC_ACQUIRE);
        if (seq != tail + 1) {
            if (seq > tail + 1) {
                /* Overwritten by a newer line. */
                __atomic_fetch_add(&g_dropped, 1, __ATOMIC_RELAXED);
                g_tail = tail + 1;
                continue;
            }
            break; /* reserved but not committed yet */
        }
        size_t len = s->len;
        if (len > sizeof(buf)) {
            len = sizeof(buf);
        }
        o2n_memcpy(buf, s->text, len);
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (__atomic_load_n(&s->seq, __ATOMIC_RELAXED) != seq) {
            __atomic_fetch_add(&g_dropped, 1, __ATOMIC_RELAXED);
            g_tail = tail + 1;
            continue;
        }
        g_tail = tail + 1;
        if (sink) {
            sink(ctx, buf, len);
        }
        lines++;
    }
    return lines;
}

uint64_t o2n_log_dropped(void)
{
    return __atomic_load_n(&g_dropped, __ATOMIC_RELAXED);
}
