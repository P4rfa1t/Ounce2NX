/* The game's debug print, sent to the log, and probes (include/o2n/gamelog.h).
   Game threads: no libnx or newlib state (app/Makefile). The print hook is a
   function call for the game, so only the AAPCS64 callee-saved state must
   survive; a probe's entry (hook_asm.s) keeps every register and the flags. */
#include "o2n/gamelog.h"

#include <switch/kernel/svc.h>

#include "o2n/alloc_probe.h"
#include "o2n/codec.h"
#include "o2n/commit_boot.h"
#include "o2n/mem_wait.h"
#include "o2n/zram.h"
#include "o2n/gate.h"
#include "o2n/gfx.h"
#include "o2n/log.h"
#include "o2n/romfs_io.h"
#include "o2n/util.h"

static uint32_t g_count, g_peeked;
static O2nPeek g_peeks[O2N_PEEK_MAX];
static uint32_t g_npeeks;
static O2nAllocProbe g_alloc_probe;

/* Probes: where, the test (cond_of[i] < 0: none), hits and hits shown. */
static O2nPatch g_probe[O2N_PROBE_SLOTS];
static O2nPeekCond g_cond[O2N_PROBE_SLOTS];
static int8_t g_cond_of[O2N_PROBE_SLOTS];
static uint32_t g_nprobes, g_probe_hits[O2N_PROBE_SLOTS], g_probe_shown[O2N_PROBE_SLOTS];
/* probe_values: the value each probe logs (has_val[i]: one) and the
   values it has seen, under a lock per probe (probes run on any thread). */
static O2nPeek g_val[O2N_PROBE_SLOTS];
static bool g_has_val[O2N_PROBE_SLOTS];
static uint64_t g_seen[O2N_PROBE_SLOTS][O2N_PROBE_VALUES];
static uint32_t g_nseen[O2N_PROBE_SLOTS];
static bool g_seen_lock[O2N_PROBE_SLOTS];
/* The present gate's veneer (O2N_PROBE_SLOTS: none) and its register. */
static uint32_t g_gate_slot = O2N_PROBE_SLOTS, g_gate_reg;
static uint32_t g_load_slot = O2N_PROBE_SLOTS, g_load_reg;
static uint32_t g_steps_slot = O2N_PROBE_SLOTS, g_steps_reg;

uint32_t o2n_game_log_count(void)
{
    return __atomic_load_n(&g_count, __ATOMIC_RELAXED);
}

void o2n_game_log_set_peeks(const O2nPeek *p, uint32_t n)
{
    if (n > O2N_PEEK_MAX) {
        n = O2N_PEEK_MAX;
    }
    o2n_memcpy(g_peeks, p, n * sizeof(*p));
    g_npeeks = n;
}

static bool read_word(void *ctx, uint64_t addr, uint64_t *out)
{
    (void)ctx;
    if (!o2n_gate_readable(addr, 8)) {
        return false;
    }
    const volatile uint8_t *b = (const volatile uint8_t *)(uintptr_t)addr;
    uint64_t v = 0;
    for (int i = 7; i >= 0; i--) {
        v = v << 8 | b[i];
    }
    *out = v;
    return true;
}

/* Logs one peek: up to 0x40 bytes as words; a larger size also as the
   SHA-256 of its readable bytes (up to the first unreadable page). */
static void log_peek(const O2nPeek *p, uint64_t addr)
{
    MemoryInfo mi = {0};
    u32 pi = 0;
    svcQueryMemory(&mi, &pi, addr);
    O2N_INFO("game:   dump %s: 0x%lx (memory state 0x%x, attr 0x%x, perm %u)", p->text,
             (unsigned long)addr, mi.type, mi.attr, mi.perm);
    uint64_t shown = p->size < 0x40 ? p->size : 0x40;
    for (uint64_t o = 0; o < shown; o += 0x20) {
        char line[160];
        size_t len = (size_t)o2n_snprintf(line, sizeof(line), "+0x%02lx:", (unsigned long)o);
        for (uint64_t k = o; k < o + 0x20 && k < shown; k += 8) {
            uint64_t v;
            if (read_word(NULL, addr + k, &v)) {
                len += (size_t)o2n_snprintf(line + len, sizeof(line) - len, " %016lx",
                                            (unsigned long)v);
            } else {
                len += (size_t)o2n_snprintf(line + len, sizeof(line) - len, " ????????????????");
            }
            if (len >= sizeof(line)) {
                break;
            }
        }
        O2N_INFO("game:     %s", line);
    }
    if (p->size <= 0x40) {
        return;
    }
    O2nSha256 c;
    o2n_sha256_init(&c);
    uint64_t done = 0;
    while (done < p->size) {
        uint64_t page_end = ((addr + done) | 0xFFF) + 1;
        uint64_t n = page_end - (addr + done);
        if (n > p->size - done) {
            n = p->size - done;
        }
        if (!o2n_gate_readable(addr + done, n)) {
            break;
        }
        o2n_sha256_update(&c, (const void *)(uintptr_t)(addr + done), n);
        done += n;
    }
    uint8_t h[32];
    o2n_sha256_final(&c, h);
    char hex[65];
    for (int i = 0; i < 32; i++) {
        hex[2 * i] = "0123456789abcdef"[h[i] >> 4];
        hex[2 * i + 1] = "0123456789abcdef"[h[i] & 15];
    }
    hex[64] = 0;
    O2N_INFO("game:     sha256 of 0x%lx readable bytes of 0x%x: %s", (unsigned long)done, p->size,
             hex);
}

static bool peek_is_at(const O2nPeek *p, const char *at)
{
    char want[48];
    o2n_snprintf(want, sizeof(want), "%s+0x%x", p->module, p->offset);
    return o2n_strcmp(want, at) == 0;
}

/* The peeks at `at`, from regs[r - first] for register r (registers outside
   [first, first + nregs) are not known there). near_reads: for a dump larger
   than 0x40 bytes, also the RomFS reads that wrote near it. */
static void show_peeks(const char *at, const uint64_t *regs, uint32_t first, uint32_t nregs,
                       bool near_reads)
{
    for (uint32_t i = 0; i < g_npeeks; i++) {
        const O2nPeek *p = &g_peeks[i];
        if (!peek_is_at(p, at)) {
            continue;
        }
        if (p->reg < first || p->reg >= first + nregs) {
            O2N_INFO("game:   dump %s: x%u is not known here", p->text, p->reg);
            continue;
        }
        uint64_t addr = 0;
        uint32_t failed = 0;
        if (!o2n_peek_eval(p, regs[p->reg - first], read_word, NULL, &addr, &failed)) {
            O2N_INFO("game:   dump %s: load %u failed", p->text, failed + 1);
            continue;
        }
        log_peek(p, addr);
        if (near_reads && p->size > 0x40) {
            o2n_romfs_io_log_recent(addr > 0x400000 ? addr - 0x400000 : 0, addr + 0x400000, 24,
                                    8);
        }
    }
}

static void run_peeks(const char *from, const uint64_t *cs)
{
    bool any = false;
    for (uint32_t i = 0; i < g_npeeks && !any; i++) {
        any = peek_is_at(&g_peeks[i], from);
    }
    if (!any) {
        return;
    }
    uint32_t n = __atomic_add_fetch(&g_peeked, 1, __ATOMIC_RELAXED);
    if (n > O2N_GAME_LOG_PEEKED) {
        return;
    }
    /* For a large dump (a buffer), which RomFS reads wrote near it: the
       first two such messages. */
    show_peeks(from, cs, 19, 10, n <= 2);
}

void o2n_probe_set(const O2nPatch *p, uint32_t n, const O2nPeekCond *c, uint32_t nc)
{
    if (n > O2N_PROBE_SLOTS) {
        n = O2N_PROBE_SLOTS;
    }
    for (uint32_t i = 0; i < n; i++) {
        o2n_memcpy(&g_probe[i], &p[i], sizeof(p[i]));
        g_cond_of[i] = -1;
        for (uint32_t k = 0; k < nc && k < O2N_PROBE_MAX; k++) {
            if (o2n_strcmp(c[k].at.module, p[i].module) == 0 && c[k].at.offset == p[i].offset) {
                o2n_memcpy(&g_cond[i], &c[k], sizeof(c[k]));
                g_cond_of[i] = (int8_t)k;
            }
        }
    }
    __atomic_store_n(&g_nprobes, n, __ATOMIC_RELEASE);
}

void o2n_probe_set_values(const O2nPeek *v, uint32_t nv)
{
    uint32_t n = __atomic_load_n(&g_nprobes, __ATOMIC_ACQUIRE);
    for (uint32_t i = 0; i < n; i++) {
        for (uint32_t k = 0; k < nv && k < O2N_PROBE_MAX; k++) {
            if (o2n_strcmp(v[k].module, g_probe[i].module) == 0 && v[k].offset == g_probe[i].offset) {
                o2n_memcpy(&g_val[i], &v[k], sizeof(v[k]));
                __atomic_store_n(&g_has_val[i], true, __ATOMIC_RELEASE);
            }
        }
    }
}

/* A probe_values hit: logs the value when this probe has not seen it. */
static void probe_value(uint32_t index, const uint64_t *regs, uint32_t hit)
{
    const O2nPeek *v = &g_val[index];
    uint64_t val = 0;
    uint32_t failed = 0;
    bool ok = o2n_peek_eval(v, regs[v->reg], read_word, NULL, &val, &failed);
    if (!ok) {
        val = ~0ull; /* one entry for every failed load */
    }
    while (__atomic_test_and_set(&g_seen_lock[index], __ATOMIC_ACQUIRE)) {
    }
    uint32_t n = g_nseen[index];
    bool fresh = true;
    for (uint32_t i = 0; i < n && i < O2N_PROBE_VALUES && fresh; i++) {
        fresh = g_seen[index][i] != val;
    }
    if (fresh) {
        if (n < O2N_PROBE_VALUES) {
            g_seen[index][n] = val;
        }
        g_nseen[index] = n + 1;
    }
    __atomic_clear(&g_seen_lock[index], __ATOMIC_RELEASE);
    if (!fresh || n > O2N_PROBE_VALUES) {
        return;
    }
    const O2nPatch *p = &g_probe[index];
    char at[48];
    o2n_snprintf(at, sizeof(at), "%s+0x%x", p->module, p->offset);
    if (n == O2N_PROBE_VALUES) {
        O2N_INFO("probe %s (%s): more than %u values; later new ones are not logged", at,
                 p->note[0] ? p->note : "no note", O2N_PROBE_VALUES);
        return;
    }
    char d[48], lr[48];
    if (ok) {
        o2n_gate_describe(val, d, sizeof(d));
    } else {
        o2n_snprintf(d, sizeof(d), "unreadable (load %u)", failed + 1);
    }
    o2n_gate_describe(regs[30], lr, sizeof(lr));
    uint64_t t;
    __asm__ volatile("mrs %0, cntpct_el0" : "=r"(t));
    O2N_INFO("probe %s (%s): value %u: %s = %s, hit %u, uptime %lu ms, lr %s", at,
             p->note[0] ? p->note : "no note", n + 1, v->text, d, hit,
             (unsigned long)(t / 19200u), lr);
}

void o2n_probe_set_gate(uint32_t slot, uint32_t reg)
{
    g_gate_reg = reg <= 15 ? reg : 0;
    __atomic_store_n(&g_gate_slot, slot, __ATOMIC_RELEASE);
}

void o2n_probe_set_load(uint32_t slot, uint32_t reg)
{
    g_load_reg = reg <= 15 ? reg : 0;
    __atomic_store_n(&g_load_slot, slot, __ATOMIC_RELEASE);
}

void o2n_probe_set_steps(uint32_t slot, uint32_t reg)
{
    g_steps_reg = reg <= 15 ? reg : 0;
    __atomic_store_n(&g_steps_slot, slot, __ATOMIC_RELEASE);
}

uint32_t o2n_probe_hits(uint32_t *out, uint32_t max)
{
    uint32_t n = __atomic_load_n(&g_nprobes, __ATOMIC_ACQUIRE);
    if (n > max) {
        n = max;
    }
    for (uint32_t i = 0; i < n; i++) {
        out[i] = __atomic_load_n(&g_probe_shown[i], __ATOMIC_RELAXED);
    }
    return n;
}

void o2n_probe_name(uint32_t i, char *out, size_t size)
{
    if (i >= O2N_PROBE_SLOTS) {
        o2n_snprintf(out, size, "probe %u", i);
        return;
    }
    const O2nPatch *p = &g_probe[i];
    if (p->note[0]) {
        o2n_snprintf(out, size, "%s", p->note);
    } else {
        o2n_snprintf(out, size, "%s+0x%x", p->module, p->offset);
    }
}

static uint32_t g_record_slot = O2N_PROBE_SLOTS, g_record_missed, g_record_nulls;
static O2nRecordTrace g_record;

void o2n_probe_set_records(uint32_t first, const O2nRecordTrace *trace)
{
    g_record_slot = first;
    g_record = *trace;
}

/* Ordinary game-thread context only. The exception reporter never runs a
   probe. Query first, then use the tested load fix-up for an intervening hole. */
static bool record_read(uint64_t addr, void *out, uint32_t bytes)
{
    return addr >= 0x10000 && !(addr & 7) && bytes <= UINT64_MAX - addr &&
           o2n_commit_safe_reads() && o2n_gate_readable(addr, bytes) &&
           !o2n_safe_copy(out, (const void *)(uintptr_t)addr, bytes);
}

static void record_first(const uint64_t *r)
{
    uint64_t dest = r[g_record.dest], pair[2];
    if (r[g_record.index] || !record_read(dest, pair, sizeof(pair)) ||
        !o2n_gb_try_reclaim(&g_o2n_phys_owner)) {
        __atomic_add_fetch(&g_record_missed, 1, __ATOMIC_RELAXED);
        return;
    }
    bool saved = o2n_zram_watch(&g_o2n_zram, dest, r[g_record.source], pair);
    o2n_phys_released();
    if (!saved) {
        __atomic_add_fetch(&g_record_missed, 1, __ATOMIC_RELAXED);
    }
}

static void record_fields(const char *label, uint64_t addr)
{
    uint64_t pair[2];
    if (record_read(addr, pair, sizeof(pair))) {
        O2N_INFO("record_trace %s=%lx pointers=%lx/%lx", label, (unsigned long)addr,
                 (unsigned long)pair[0], (unsigned long)pair[1]);
    } else {
        O2N_INFO("record_trace %s=%lx unreadable", label, (unsigned long)addr);
    }
}

static void record_null(const uint64_t *r)
{
    if (r[g_record.object] || __atomic_add_fetch(&g_record_nulls, 1, __ATOMIC_RELAXED) >
                               O2N_PROBE_SHOWN) {
        return;
    }
    O2nRecordView v = o2n_record_view(&g_record, r, record_read);
    O2N_INFO("record_trace null: root=%lx data=%lx offset=%lx bytes=%lx valid=%u missed=%u",
             (unsigned long)v.root, (unsigned long)v.data, (unsigned long)r[g_record.cursor],
             (unsigned long)r[g_record.bytes], (unsigned)v.valid,
             __atomic_load_n(&g_record_missed, __ATOMIC_RELAXED));
    if (!v.valid) {
        return;
    }
    O2N_INFO("record_trace block=%lx node=%lu container=%lx index=%u count=%u header=%u "
             "external=%lx num=%u capacity=%u consistent=%u",
             (unsigned long)(v.current & ~(O2N_GB_CHUNK - 1)), (unsigned long)v.node,
             (unsigned long)v.container, v.index, v.count, (unsigned)v.header,
             (unsigned long)v.external, v.num, v.capacity, (unsigned)v.consistent);
    record_fields("current", v.current);
    if (v.index) {
        record_fields("previous", v.current - g_record.stride);
    }
    if (v.index + 1 < v.count) {
        record_fields("next", v.current + g_record.stride);
    }
    uint8_t history[4] = {0};
    unsigned n = o2n_gb_history(v.current, history, 4);
    O2N_INFO("record_trace newest-first n=%u events=%u/%u/%u/%u", n, history[0], history[1],
             history[2], history[3]);
    if (!o2n_gb_try_reclaim(&g_o2n_phys_owner)) {
        O2N_INFO("record_trace history busy");
        return;
    }
    O2nRecordWatch watch;
    bool found = o2n_zram_watch_get(&g_o2n_zram, v.data, &watch);
    o2n_phys_released();
    if (!found) {
        O2N_INFO("record_trace no retained first publication");
        return;
    }
    O2N_INFO("record_trace first=%lx source=%lx serial=%lu seq=%u/%u valid=%x",
             (unsigned long)watch.addr, (unsigned long)watch.source, (unsigned long)watch.serial,
             watch.save_id, watch.restore_id, watch.valid);
    static const char *const names[] = {"put", "save", "decode", "copy", "resume"};
    for (unsigned i = 0; i < O2N_WATCH_STAGES; i++) {
        if (watch.valid & (1u << i)) {
            O2N_INFO("record_trace first %s=%lx/%lx", names[i], (unsigned long)watch.pair[i][0],
                     (unsigned long)watch.pair[i][1]);
        }
    }
}

/* Single-use slots keep observations distinct even when the game reuses a handle.
   Only the initiating thread binds/closes it. Map observers never follow it. */
typedef struct {
    uint64_t tid, handle, resource;
} ProbeScope;

static ProbeScope g_scope[64];
static uint32_t g_active_scopes, g_work_count;

/* Frame keys also distinguish nested work on the same thread. Only the
   owning thread reads resource after claiming the slot. No dynamic storage. */
static struct {
    uint64_t fp, resource, tid;
} g_work[64];

static void scope_worker(bool enter, uint64_t tid, const uint64_t *r, bool init)
{
    uint64_t fp = r[29], resource = r[19];
    if (!fp || !resource) {
        return;
    }
    if (enter && !__atomic_load_n(&g_active_scopes, __ATOMIC_ACQUIRE)) {
        return;
    }
    for (unsigned i = 0; i < 64; i++) {
        uint64_t expected = enter ? 0 : fp;
        if (__atomic_load_n(&g_work[i].fp, __ATOMIC_RELAXED) == expected &&
            __atomic_compare_exchange_n(&g_work[i].fp, &expected, enter ? UINT64_MAX : 0, false,
                                        __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
            if (enter) {
                __atomic_store_n(&g_work[i].resource, resource, __ATOMIC_RELEASE);
                __atomic_store_n(&g_work[i].tid, tid, __ATOMIC_RELEASE);
                __atomic_store_n(&g_work[i].fp, fp, __ATOMIC_RELEASE);
                __atomic_add_fetch(&g_work_count, 1, __ATOMIC_RELEASE);
            } else {
                __atomic_sub_fetch(&g_work_count, 1, __ATOMIC_RELEASE);
            }
            break;
        }
    }
    for (unsigned i = 0; i < 64; i++) {
        if (__atomic_load_n(&g_scope[i].tid, __ATOMIC_ACQUIRE) &&
            __atomic_load_n(&g_scope[i].resource, __ATOMIC_ACQUIRE) == resource) {
            if (init && enter) {
                uint64_t pair[2];
                char target[48] = "unknown";
                if (r[8] <= UINT64_MAX - 0x60 && record_read(r[8] + 0x50, pair, sizeof(pair))) {
                    o2n_gate_describe(pair[1], target, sizeof(target));
                }
                O2N_INFO("diag init-call id=%u tid=%lu object=%lx vtable=%lx target=%s",
                         i + 1, (unsigned long)tid, (unsigned long)r[20], (unsigned long)r[8], target);
            } else if (init) {
                O2N_INFO("diag init-return id=%u tid=%lu object=%lx result=%x state=%u",
                         i + 1, (unsigned long)tid, (unsigned long)r[20], (unsigned)r[0],
                         (unsigned)r[9]);
            }
            O2N_INFO("diag worker id=%u tid=%lu enter=%u resource=%lx fp=%lx", i + 1,
                     (unsigned long)tid, (unsigned)enter, (unsigned long)resource, (unsigned long)fp);
        }
    }
}

static uint32_t scope_hit(const char *label, uint64_t tid, const uint64_t *r, uint32_t *hits)
{
    if (!tid) {
        return 0;
    }
    if (!o2n_strncmp(label, "begin21", 8)) {
        uint32_t id = __atomic_add_fetch(hits, 1, __ATOMIC_RELAXED);
        if (!id || id > 64) {
            return 0;
        }
        char path[96];
        uint64_t a = r[21];
        bool ok = a >= 0x10000 && a <= UINT64_MAX - sizeof(path) && o2n_commit_safe_reads() &&
                  o2n_gate_readable(a, sizeof(path)) &&
                  !o2n_safe_copy(path, (const void *)(uintptr_t)a, sizeof(path));
        if (ok) {
            path[sizeof(path) - 1] = 0;
            for (unsigned i = 0; path[i]; i++) {
                if ((unsigned char)path[i] < 32 || (unsigned char)path[i] > 126) {
                    path[i] = '?';
                }
            }
        }
        __atomic_store_n(&g_scope[id - 1].tid, tid, __ATOMIC_RELEASE);
        __atomic_add_fetch(&g_active_scopes, 1, __ATOMIC_RELEASE);
        O2N_INFO("diag request id=%u tid=%lu path=%s", id, (unsigned long)tid, ok ? path : "<unreadable>");
        return id;
    }
    for (unsigned i = 0; i < 64; i++) {
        ProbeScope *s = &g_scope[i];
        if (__atomic_load_n(&s->tid, __ATOMIC_ACQUIRE) != tid) {
            continue;
        }
        uint64_t h = __atomic_load_n(&s->handle, __ATOMIC_ACQUIRE);
        if (!o2n_strncmp(label, "bind21", 7)) {
            if (h || !r[21]) {
                return 0;
            }
            __atomic_store_n(&s->handle, r[21], __ATOMIC_RELEASE);
        } else if (!o2n_strncmp(label, "end21", 6)) {
            if (h && h != r[21]) {
                return 0;
            }
            __atomic_store_n(&s->tid, 0, __ATOMIC_RELEASE);
            __atomic_sub_fetch(&g_active_scopes, 1, __ATOMIC_RELEASE);
        } else {
            if (!h || h != r[19]) {
                return 0;
            }
            uint64_t w[4];
            if (record_read(h, w, sizeof(w))) {
                if (!o2n_strncmp(label, "watch19-dispatch", 17) && w[1]) {
                    __atomic_store_n(&s->resource, w[1], __ATOMIC_RELEASE);
                }
                if (!o2n_strncmp(label, "watch19-decide", 15)) {
                    uint64_t data[4];
                    bool ok = record_read(w[1], data, sizeof(data));
                    O2N_INFO("diag decision id=%u resource=%lx state=%u flags_valid=%u flags=%x",
                             i + 1, (unsigned long)w[1], (unsigned)r[9], (unsigned)ok,
                             ok ? (unsigned)(data[1] >> 32) : 0u);
                }
                O2N_INFO("diag words id=%u site=%s handle=%lx data=%lx,%lx,%lx,%lx", i + 1,
                         label, (unsigned long)h, (unsigned long)w[0], (unsigned long)w[1],
                         (unsigned long)w[2], (unsigned long)w[3]);
            }
        }
        __atomic_add_fetch(hits, 1, __ATOMIC_RELAXED);
        return i + 1;
    }
    return 0;
}

void o2n_probe_map(uint64_t tid, uint64_t fp, uint64_t addr, uint64_t bytes, uint32_t rc)
{
    if (!__atomic_load_n(&g_active_scopes, __ATOMIC_ACQUIRE)) {
        return;
    }
    /* The same thread cannot leave its synchronous call until this SVC
       returns. A frame walk can miss it when the compiler omits x29. */
    for (unsigned k = 0; tid && k < 64; k++) {
        uint64_t active = __atomic_load_n(&g_work[k].fp, __ATOMIC_ACQUIRE);
        if (active && active != UINT64_MAX &&
            __atomic_load_n(&g_work[k].tid, __ATOMIC_ACQUIRE) == tid) {
            uint64_t resource = __atomic_load_n(&g_work[k].resource, __ATOMIC_ACQUIRE);
            O2N_INFO("diag map-active tid=%lu addr=%lx rc=%x resource=%lx fp=%lx",
                     (unsigned long)tid, (unsigned long)addr, rc, (unsigned long)resource,
                     (unsigned long)active);
        }
    }
    unsigned depth = 0, matches = 0;
    while (depth < 12) {
        uint64_t words[12];
        if (!record_read(fp, words, sizeof(words)) || words[0] <= fp ||
            words[0] - fp > (1u << 20) || (words[0] & 7)) {
            break;
        }
        for (unsigned k = 0; k < 64; k++) {
            if (__atomic_load_n(&g_work[k].fp, __ATOMIC_ACQUIRE) == fp) {
                uint64_t resource = __atomic_load_n(&g_work[k].resource, __ATOMIC_ACQUIRE);
                O2N_INFO("diag map-worker tid=%lu addr=%lx rc=%x resource=%lx fp=%lx depth=%u",
                         (unsigned long)tid, (unsigned long)addr, rc, (unsigned long)resource,
                         (unsigned long)fp, depth);
                break;
            }
        }
        for (unsigned i = 0; i < 64; i++) {
            uint64_t owner = __atomic_load_n(&g_scope[i].tid, __ATOMIC_ACQUIRE);
            if (!owner) {
                continue;
            }
            uint64_t h = __atomic_load_n(&g_scope[i].handle, __ATOMIC_ACQUIRE);
            uint64_t resource = __atomic_load_n(&g_scope[i].resource, __ATOMIC_ACQUIRE);
            for (unsigned j = 2; h && j < 12 && fp + j * 8 < words[0]; j++) {
                if (resource && words[j] == resource) {
                    O2N_INFO("diag resource-match id=%u tid=%lu addr=%lx resource=%lx depth=%u",
                             i + 1, (unsigned long)tid, (unsigned long)addr,
                             (unsigned long)resource, depth);
                    matches++;
                }
                if (words[j] == h) {
                    O2N_INFO("diag stack-match id=%u owner=%lu tid=%lu addr=%lx handle=%lx depth=%u",
                             i + 1, (unsigned long)owner, (unsigned long)tid, (unsigned long)addr,
                             (unsigned long)h, depth);
                    matches++;
                    break;
                }
            }
        }
        depth++;
        fp = words[0];
    }
    O2N_INFO("diag map-scan tid=%lu addr=%lx bytes=%lu rc=%x depth=%u matches=%u",
             (unsigned long)tid, (unsigned long)addr, (unsigned long)bytes, rc, depth, matches);
}

void o2n_probe_frame(uint32_t index, uint64_t *regs)
{
    if (index >= __atomic_load_n(&g_nprobes, __ATOMIC_ACQUIRE)) {
        return;
    }
    if (index == g_record_slot) {
        record_first(regs);
        return;
    }
    if (index == g_record_slot + 1) {
        record_null(regs);
        return;
    }
    if (index == __atomic_load_n(&g_gate_slot, __ATOMIC_ACQUIRE)) {
        /* The veneer puts the registers back from regs before the game's
           instruction runs, so this sets what it stores. */
        o2n_nvn_present_gate(&regs[g_gate_reg]);
        return;
    }
    if (index == __atomic_load_n(&g_load_slot, __ATOMIC_ACQUIRE)) {
        o2n_nvn_scene_gpu_time(&regs[g_load_reg]);
        return;
    }
    if (index == __atomic_load_n(&g_steps_slot, __ATOMIC_ACQUIRE)) {
        o2n_nvn_frame_steps(&regs[g_steps_reg]);
        return;
    }
    const O2nPatch *p = &g_probe[index];
    bool diag = !o2n_strncmp(p->note, "diag:", 5);
    const char *label = diag ? p->note + 38 : "";
    bool init = diag && (!o2n_strncmp(label, "init19-in", 10) || !o2n_strncmp(label, "init19-out", 11));
    if (init || (diag && (!o2n_strncmp(label, "work19-in", 10) ||
                          !o2n_strncmp(label, "work19-out", 11)))) {
        bool enter = label[7] == 'i';
        if (g_o2n_gfx.diagnostics &&
            __atomic_load_n(enter ? &g_active_scopes : &g_work_count, __ATOMIC_ACQUIRE)) {
            __atomic_add_fetch(&g_probe_hits[index], 1, __ATOMIC_RELAXED);
            uint64_t tid = 0;
            o2n_gate_own_priority(&tid);
            scope_worker(enter, tid, regs, init);
        }
        return;
    }
    bool scoped = diag && (!o2n_strncmp(label, "begin21", 8) || !o2n_strncmp(label, "bind21", 7) ||
                           !o2n_strncmp(label, "watch19-", 8) || !o2n_strncmp(label, "end21", 6));
    if (scoped && o2n_strncmp(label, "begin21", 8) &&
        !__atomic_load_n(&g_active_scopes, __ATOMIC_ACQUIRE)) {
        return;
    }
    uint32_t hit = scoped ? 0 : __atomic_add_fetch(&g_probe_hits[index], 1, __ATOMIC_RELAXED);
    if (diag) {
        if (!g_o2n_gfx.diagnostics || hit > 256) {
            return;
        }
        char caller[48];
        uint64_t tid = 0;
        o2n_gate_own_priority(&tid);
        if (scoped) {
            hit = scope_hit(label, tid, regs, &g_probe_hits[index]);
            if (!hit) {
                return;
            }
        }
        o2n_gate_describe(regs[30], caller, sizeof(caller));
        O2N_INFO("diag %s hit=%u tid=%lu frame=%u lr=%s x0=%lx x8=%lx x9=%lx x10=%lx "
                 "x19=%lx x20=%lx x21=%lx x24=%lx",
                 p->note + 38, hit, (unsigned long)tid,
                 __atomic_load_n(&g_o2n_gfx.game_frames, __ATOMIC_RELAXED), caller,
                 (unsigned long)regs[0], (unsigned long)regs[8], (unsigned long)regs[9],
                 (unsigned long)regs[10], (unsigned long)regs[19], (unsigned long)regs[20],
                 (unsigned long)regs[21], (unsigned long)regs[24]);
        return;
    }
    if (g_cond_of[index] >= 0) {
        const O2nPeekCond *c = &g_cond[index];
        bool yes = false;
        if (!o2n_peek_cond_eval(c, regs[c->at.reg], read_word, NULL, &yes) || !yes) {
            return;
        }
    }
    if (__atomic_load_n(&g_has_val[index], __ATOMIC_ACQUIRE)) {
        __atomic_add_fetch(&g_probe_shown[index], 1, __ATOMIC_RELAXED);
        probe_value(index, regs, hit);
        return;
    }
    uint32_t shown = __atomic_add_fetch(&g_probe_shown[index], 1, __ATOMIC_RELAXED);
    if (shown > O2N_PROBE_SHOWN) {
        return;
    }
    char at[48], lr[48];
    o2n_snprintf(at, sizeof(at), "%s+0x%x", p->module, p->offset);
    o2n_gate_describe(regs[30], lr, sizeof(lr));
    O2N_INFO("probe %s (%s): hit %u%s%s, lr %s", at, p->note[0] ? p->note : "no note", hit,
             g_cond_of[index] >= 0 ? ", where " : "",
             g_cond_of[index] >= 0 ? g_cond[index].text : "", lr);
    for (uint32_t r = 0; r < 32; r += 4) {
        static const char *const k_name[] = {"x0",  "x4",  "x8",  "x12", "x16",
                                             "x20", "x24", "x28"};
        if (r == 28) {
            O2N_INFO("probe   x28 %016lx x29 %016lx x30 %016lx sp %016lx",
                     (unsigned long)regs[28], (unsigned long)regs[29], (unsigned long)regs[30],
                     (unsigned long)regs[31]);
        } else {
            O2N_INFO("probe   %s.. %016lx %016lx %016lx %016lx", k_name[r / 4],
                     (unsigned long)regs[r], (unsigned long)regs[r + 1],
                     (unsigned long)regs[r + 2], (unsigned long)regs[r + 3]);
        }
    }
    show_peeks(at, regs, 0, 32, shown == 1);
    if (g_o2n_gfx.diagnostics && g_cond_of[index] >= 0) {
        o2n_gate_log_backtrace(O2N_LOG_INFO, regs[29]);
    }
}

/* AAPCS64 va_list as GCC lays it out. */
typedef struct {
    void *stack;
    void *gr_top;
    void *vr_top;
    int gr_offs;
    int vr_offs;
} RawVaList;
_Static_assert(sizeof(RawVaList) == sizeof(__builtin_va_list), "AAPCS64 va_list");

void o2n_game_log_allocator_tick(uint64_t now_ms, bool force)
{
    static uint64_t last_ms, last_revision;
    O2nAllocProbeSnapshot s;
    if ((!force && now_ms - last_ms < 1000) ||
        !o2n_alloc_probe_snapshot(&g_alloc_probe, last_revision, &s)) {
        return;
    }
    last_ms = now_ms;
    last_revision = s.revision;
    O2N_INFO("allocator 0x%lx%s: capacity=%lu B (%lu MiB) live=%lu B peak=%lu B "
             "min-free=%lu B min-largest=%lu B",
             (unsigned long)s.id, s.active ? "" : " finalized", (unsigned long)s.capacity,
             (unsigned long)(s.capacity >> 20), (unsigned long)s.live, (unsigned long)s.peak,
             (unsigned long)s.min_free, (unsigned long)s.min_largest);
    O2N_INFO("allocator 0x%lx: allocs=%lu frees=%lu failures=%lu largest-request=%lu B",
             (unsigned long)s.id, (unsigned long)s.allocs, (unsigned long)s.frees,
             (unsigned long)s.failures, (unsigned long)s.max_request);
}

void o2n_game_log_frame(const char *fmt, const uint64_t *gp, const uint64_t *cs, uint64_t lr,
                        uint64_t sp)
{
    /* The structured cave call borrows the game_log veneer, not its format
       string parser or printf quota. No game pointer is dereferenced. */
    if (!fmt && gp[0] == O2N_ALLOC_PROBE_TAG && lr >= g_o2n_gate.cave_start &&
        lr < g_o2n_gate.cave_end) {
        uint64_t event = gp[1], id = gp[2], request = gp[3], largest = gp[6];
        if (o2n_alloc_probe_record(&g_alloc_probe, event, id, request, gp[4], gp[5], largest) &&
            event == O2N_ALLOC_PROBE_FAIL) {
            O2N_INFO("allocator 0x%lx: NULL request=%lu B total-free=%lu B largest=%lu B "
                     "shortfall-vs-largest=%lu B",
                     (unsigned long)id, (unsigned long)request, (unsigned long)gp[5],
                     (unsigned long)largest,
                     (unsigned long)o2n_alloc_probe_shortfall(request, largest));
        }
        return;
    }
    uint32_t n = __atomic_add_fetch(&g_count, 1, __ATOMIC_RELAXED);
    if (n > O2N_GAME_LOG_LINES) {
        if (n == O2N_GAME_LOG_LINES + 1) {
            O2N_INFO("game: more than %u messages; later ones are not logged",
                     O2N_GAME_LOG_LINES);
        }
        return;
    }
    char from[48];
    o2n_gate_describe(lr, from, sizeof(from));
    if (!fmt || !o2n_gate_readable((uint64_t)(uintptr_t)fmt, 1)) {
        O2N_INFO("game: (unreadable format %p) (from %s)", (const void *)fmt, from);
        return;
    }
    /* x1..x7 are at gp[0..6], the stack arguments at the caller's sp. FP
       arguments are not passed on: the formatter has no FP conversions. */
    RawVaList raw = {(void *)(uintptr_t)sp, (void *)(gp + 7), (void *)(uintptr_t)sp, -56, 0};
    __builtin_va_list ap;
    o2n_memcpy(&ap, &raw, sizeof(raw));
    char msg[400];
    o2n_vsnprintf(msg, sizeof(msg), fmt, ap);
    size_t len = o2n_strlen(msg);
    while (len && (msg[len - 1] == '\n' || msg[len - 1] == '\r')) {
        msg[--len] = 0;
    }
    O2N_INFO("game: %s (from %s)", msg, from);
    if (g_npeeks) {
        run_peeks(from, cs);
    }
}
