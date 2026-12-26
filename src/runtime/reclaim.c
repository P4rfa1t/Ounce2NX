/* Memory reclaim: gives back all-zero pages of the game's heap when the
   process runs short. See o2n/reclaim.h. Runtime threads only. */

#include "o2n/zram.h"

/* A prescan reads at most this many chunks (1 GiB at 64 KiB); the next one
   goes on from there. */
#define RECLAIM_SCAN_CHUNKS 16384

/* Pressure keeps region sampling eager, but only a failed allocation
   needs to discard yield history and bypass the rotating 64 MiB window.
   Preserve the existing 32 MiB limit on time-sliced scans. */
static uint32_t own_scan_budget(O2nZeroFeedback *feedback, bool timed, bool pressure,
                                bool failed, uint64_t *query_limit)
{
    if (!feedback || !query_limit) {
        return 0;
    }
    uint32_t full = timed ? 512 : RECLAIM_SCAN_CHUNKS;
    bool limited = pressure && !failed;
    if (limited && full > 1024) {
        full = 1024;
    }
    uint32_t chunks = o2n_zero_budget(feedback, full, failed);
    *query_limit = limited || feedback->misses >= 2 ? chunks / 4 : UINT64_MAX;
    return chunks;
}

static bool reclaim_skipped(const uint64_t *bits, size_t words, uint64_t chunk)
{
    return !bits || chunk / 64 >= words || ((bits[chunk / 64] >> (chunk % 64)) & 1);
}

#ifndef O2N_RECLAIM_BUDGET_TEST
#include <switch.h>

#include <malloc.h>
#include <stdio.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "o2n/blockkeep.h"
#include "o2n/commit.h"
#include "o2n/mem_wait.h"
#include "o2n/util.h"
#include "o2n/commit_boot.h"
#include "o2n/gate.h"
#include "o2n/cardwhen.h"
#include "o2n/rpace.h"
#include "o2n/reclaim_burst.h"
#include "o2n/packpolicy.h"
#include "o2n/log.h"
#include "o2n/boot.h"
#include "o2n/gfx.h"
#include "o2n/giveback.h"
#include "o2n/loader.h"
#include "o2n/reclaim.h"

/* A pass runs when less than this is free in the process. The NVN service
   keeps 128 MiB free for the game's own heap when it maps GPU memory
   (GPU_MAP_HEADROOM), so this leaves room for GPU memory on top. */
#define RECLAIM_BELOW (512ull << 20)
/* At most this much per pass, and passes at least this far apart (ns). */
#define RECLAIM_MAX_PASS (512ull << 20)
#define RECLAIM_EVERY_NS (2000ull * 1000000ull)
#define RECLAIM_NOW_EVERY_NS (250ull * 1000000ull)
/* Runs shorter than this many pages are left: each run the kernel unmaps
   splits its memory blocks, which come from the title's system resource. */
#define RECLAIM_MIN_PAGES 4
/* Stop when the system resource has less than this left. */
#define RECLAIM_RESOURCE_SPARE (8ull << 20)
/* The game is paused at most this long at a time (ns), and runs at least
   this long between two pauses of a pass. A background pass (the supervisor's,
   with more than RECLAIM_URGENT free) uses the short pause and the long gap,
   so a frame sees at most one pause: with 8 ms pauses 2 ms apart a pass of
   four to six pauses fell into one frame, which then took 104-190 ms
   (a pass every ~60 frames). */
#define RECLAIM_PAUSE_NS (8ull * 1000000ull)
#define RECLAIM_GAP_NS (2ull * 1000000ull)
#define RECLAIM_BG_PAUSE_NS (4ull * 1000000ull)
#define RECLAIM_BG_GAP_NS (25ull * 1000000ull)
/* Below this free, the supervisor's pass uses the longer pause budget. */
#define RECLAIM_URGENT (256ull << 20)
/* A pass for a failed map wants at least this much on top. */
#define RECLAIM_OOM_WANT (128ull << 20)
/* The short spacing below RECLAIM_URGENT only after a pass that gave back
   at least this much. */
#define RECLAIM_NOW_WORTH (32ull << 20)
#define RECLAIM_GPU_WAIT_NS 150000000ull
#define RECLAIM_GPU_POLL_NS 5000000ull
/* Low-priority prescans run below the game's threads
   (its main thread runs at 44), on any of the application's cores: the
   supervisor (priority 24, core 0, the core the game pins its main thread
   to) read up to 1 GiB while the game waited for that core. */
#define RECLAIM_SCAN_PRIORITY 0x3B
#define RECLAIM_SCAN_CORES 0x7
#define RECLAIM_MAX_RUNS 16384

typedef struct {
    uint64_t addr, size;
} Run;

static Run g_runs[RECLAIM_MAX_RUNS];
static uint32_t g_nruns;
static uint64_t g_run_bytes;
static uint64_t *g_skip;    /* one bit per chunk: in a pool or named by an SVC in flight */
static size_t g_skip_words;
static uint64_t g_cursor; /* chunk index the next prescan starts at */
static uint32_t g_busy, g_generation;
static bool g_pressure;
static uint64_t g_urgent_below;
static bool g_pass_failed; /* consumed pressure request, protected by g_busy */
static uint64_t g_ahead_runs, g_ahead_bytes, g_ahead_ticks;
static uint64_t g_pool_hint, g_pool_until, g_pool_margin, g_pool_passes;
static O2nGpuDemand g_gpu_demand;
static uint32_t g_burst_busy;
static bool g_proactive; /* protected by g_busy */

static bool proactive_interrupted(void)
{
    return g_proactive && (__atomic_load_n(&g_o2n_commit.oom_want, __ATOMIC_ACQUIRE) ||
                           __atomic_load_n(&g_burst_busy, __ATOMIC_ACQUIRE) ||
                           o2n_card_pending(g_o2n_zram.card) || o2n_restore_lock_wanted());
}

void o2n_gpu_forecast(uint64_t bytes)
{
    o2n_gpu_demand_add(&g_gpu_demand, armGetSystemTick(), bytes);
    uint64_t hint = o2n_pool_margin(bytes);
    if (hint) {
        uint64_t old = __atomic_load_n(&g_pool_hint, __ATOMIC_RELAXED);
        if (old < hint) {
            __atomic_compare_exchange_n(&g_pool_hint, &old, hint, false,
                                        __ATOMIC_RELEASE, __ATOMIC_RELAXED);
        }
    }
}
static uint64_t g_scan_until; /* owned by g_busy, absolute prescan deadline */

static bool expired(uint64_t until)
{
    return until && armGetSystemTick() >= until;
}

uint32_t o2n_reclaim_generation(void)
{
    return __atomic_load_n(&g_generation, __ATOMIC_ACQUIRE);
}

static void progress(void)
{
    __atomic_add_fetch(&g_generation, 1, __ATOMIC_RELEASE);
}
/* Lock order for nested users: physical owner -> pause (try only).
   Never sleep with either held. The supervisor releases both before I/O. */
static uint64_t g_pause_lock, g_pause_progress, g_wait_counts[6];
uint64_t g_o2n_phys_progress;
static uint64_t g_card_start, g_card_done, g_card_last_ns;
static uint64_t g_card_freed;
static uint32_t g_card_io;
static uint32_t g_card_owner_seq, g_card_owner_waiters;
static uint64_t g_read_start, g_read_done, g_read_ns, g_read_queue_ns, g_read_publish_ns;

void o2n_phys_released(void)
{
    __atomic_add_fetch(&g_o2n_phys_progress, 1, __ATOMIC_RELAXED);
    __atomic_store_n(&g_o2n_phys_owner, 0, __ATOMIC_RELEASE);
    if (__atomic_load_n(&g_card_owner_waiters, __ATOMIC_ACQUIRE)) {
        __atomic_add_fetch(&g_card_owner_seq, 1, __ATOMIC_RELEASE);
        svcSignalToAddress(&g_card_owner_seq, SignalType_Signal, 0, -1);
    }
}

void o2n_mem_request(uint32_t flags)
{
    for (unsigned bits = flags & 63u; bits; bits &= bits - 1) {
        __atomic_add_fetch(&g_wait_counts[__builtin_ctz(bits)], 1, __ATOMIC_RELAXED);
    }
    o2n_wait_post(&g_o2n_commit.oom_want, flags);
}

void o2n_mem_wait_brief(char *buf, size_t size)
{
#define READ(x) ((unsigned long)__atomic_load_n(&(x), __ATOMIC_ACQUIRE))
    uint64_t start = READ(g_card_start), now = armGetSystemTick();
    unsigned long io = READ(g_card_io);
    o2n_snprintf(buf, size, "mask=%lx phys=%lx/%lu pause=%lx/%lu map=%lu card=%lu lock=%lu "
                 "threads=%lu gpu=%lu restore=%lu io=%lu done=%lu age_ms=%lu last_us=%lu reader=%lu reads=%lu read_us=%lu queue_us=%lu publish_us=%lu",
                 READ(g_o2n_commit.oom_want), READ(g_o2n_phys_owner), READ(g_o2n_phys_progress),
                 READ(g_pause_lock), READ(g_pause_progress), READ(g_wait_counts[0]),
                 READ(g_wait_counts[1]), READ(g_wait_counts[2]), READ(g_wait_counts[3]),
                 READ(g_wait_counts[4]), READ(g_wait_counts[5]), io, READ(g_card_done),
                 (unsigned long)(io && start && now > start ? armTicksToNs(now - start) / 1000000 : 0),
                 READ(g_card_last_ns) / 1000, READ(g_read_start), READ(g_read_done),
                 READ(g_read_ns) / 1000, READ(g_read_queue_ns) / 1000, READ(g_read_publish_ns) / 1000);
#undef READ
}
static bool g_ready;
static bool g_boot_ok = true;
uint32_t g_o2n_reclaim_supervised;
static u64 g_last_pass, g_last_now;
static uint64_t g_last_got; /* given back by the supervisor's last pass */
static uint64_t g_last_cpu_got = RECLAIM_NOW_WORTH; /* zero-page yield, under g_busy */
static uint32_t g_refused_told; /* O2N_GATE_REFUSED_* reasons logged */
/* The least free memory seen at a tick (every supervisor tick: 100 ms, 5 ms
   while a freeze profile samples), since the last status line and in the
   run, and the frames presented by then. The reclaim lines only showed it
   at a pass (at most every 2 s). */
static uint64_t g_low_win = UINT64_MAX, g_low_run = UINT64_MAX;
static uint32_t g_low_win_frame, g_low_run_frame;
/* The runtime heap (O2N_LAUNCHER_HEAP): the most malloc took from it at a
   tick (newlib keeps no peak), at most every 100 ms; logged when it grew. */
#define HEAP_SAMPLE_NS 100000000ull
static uint64_t g_heap_most, g_heap_logged;
static u64 g_heap_sampled;

static struct {
    uint64_t passes, bytes, runs, busy, not_zero, failed, skipped, refused, pauses;
    uint64_t oom_passes; /* passes for a game thread waiting after a failed map */
    uint64_t pause_ns_max;
    uint64_t pause_ns_total;
    uint64_t pause_budget_yields;
    uint64_t prescan_budget_yields;
    uint64_t last_bytes;
    uint32_t last_rc;
    bool bg_noted;
    /* The game's own memory (own-memory reclaims): runs given back, kept by the
       kernel, written meanwhile, failed unmaps, left out (a pool or an SVC
       names them), batches that left them all out (too many pools or SVC
       ranges), bytes given back. */
    uint64_t own_runs, own_busy, own_not_zero, own_failed, own_skipped, own_refused, own_bytes;
    /* The data finalized pools left (o2n/giveback.h O2nGbKeep): runs given
       back, bytes, runs forgotten because their bytes changed or they are no
       plain memory any more, failed unmaps, runs left (a live pool or an SVC
       names them), batches that could not check them (too many pools or SVC
       ranges) or found the list busy. */
    uint64_t kept_runs, kept_bytes, kept_changed, kept_busy, kept_failed, kept_skipped,
        kept_refused, kept_locked;
    uint64_t kept_reused_left; /* retired after a later pool used the data */
    uint64_t urgent_passes, waited_passes;
} g_stat;

bool o2n_pause_try(void)
{
    uint64_t none = 0;
    return __atomic_compare_exchange_n(&g_pause_lock, &none, (uintptr_t)armGetTls(), false,
                                       __ATOMIC_ACQUIRE, __ATOMIC_RELAXED);
}

void o2n_pause_lock(void)
{
    while (!o2n_pause_try()) {
        svcSleepThread(1000000);
    }
}

void o2n_pause_unlock(void)
{
    __atomic_add_fetch(&g_pause_progress, 1, __ATOMIC_RELAXED);
    __atomic_store_n(&g_pause_lock, 0, __ATOMIC_RELEASE);
}

static uint64_t free_bytes(void)
{
    u64 used = 0, total = 0;
    if (svcGetInfo(&used, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0) ||
        svcGetInfo(&total, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0)) {
        return 0;
    }
    return total > used ? total - used : 0;
}

static uint64_t resource_left(void)
{
    u64 size = 0, used = 0;
    svcGetInfo(&size, InfoType_SystemResourceSizeTotal, CUR_PROCESS_HANDLE, 0);
    svcGetInfo(&used, InfoType_SystemResourceSizeUsed, CUR_PROCESS_HANDLE, 0);
    return size > used ? size - used : 0;
}

static void skip_range(void *ctx, uint64_t addr, uint64_t size)
{
    (void)ctx;
    const O2nCommit *c = &g_o2n_commit;
    uint64_t limit = c->limit;
    if (!g_skip || !g_skip_words || !limit || !size || addr >= c->base + limit ||
        addr + size <= c->base || addr + size < addr) {
        return;
    }
    uint64_t lo = addr > c->base ? addr - c->base : 0;
    uint64_t hi = addr + size - c->base;
    if (hi > limit) {
        hi = limit;
    }
    for (uint64_t idx = lo >> c->shift; idx <= (hi - 1) >> c->shift && idx / 64 < g_skip_words;
         idx++) {
        g_skip[idx / 64] |= 1ull << (idx % 64);
    }
}

static bool skipped(uint64_t addr)
{
    return addr < g_o2n_commit.base ||
           reclaim_skipped(g_skip, g_skip_words, (addr - g_o2n_commit.base) >> g_o2n_commit.shift);
}

static void add_run(void *ctx, uint64_t addr, uint64_t size)
{
    (void)ctx;
    if (g_nruns < RECLAIM_MAX_RUNS) {
        g_runs[g_nruns].addr = addr;
        g_runs[g_nruns].size = size;
        g_nruns++;
        g_run_bytes += size;
    }
}

/* What the last prescan saw (logged with the pass). */
static struct {
    uint64_t want, chunks, pooled, zero_pages, unread, queries;
} g_scan;

/* The memory block the last QueryMemory of the prescan returned, and
   whether its pages may be read. */
static uint64_t g_block_lo, g_block_hi;
static bool g_block_readable;

/* The prescan reads only pages that QueryMemory shows mapped (Normal),
   readable and with no attribute (not locked by an IPC request), one call
   per memory block. A page of a chunk with holes used to be read and fault,
   resolved by the exception entry's fix-up: one exception round trip per
   unmapped page, and a wait for the user exception slot, which a game
   thread waiting for memory after a failed map holds for up to 2 s
   (commit_asm.s), while it waits for this very pass. The reads still go
   through o2n_safe_all_zero for a page locked after the query. */
static int scan_all_zero(const void *p, size_t n)
{
    uint64_t a = (uint64_t)(uintptr_t)p;
    if (a < g_block_lo || a + n > g_block_hi) {
        MemoryInfo mi;
        u32 pi;
        g_scan.queries++;
        if (R_FAILED(svcQueryMemory(&mi, &pi, a))) {
            g_block_lo = g_block_hi = 0;
            g_scan.unread++;
            return 0;
        }
        g_block_lo = mi.addr;
        g_block_hi = mi.addr + mi.size;
        g_block_readable = mi.type == 0x05 /* Normal */ && (mi.perm & Perm_R) && mi.attr == 0;
        if (a < g_block_lo || a + n > g_block_hi) {
            g_block_lo = g_block_hi = 0;
            g_scan.unread++;
            return 0;
        }
    }
    if (!g_block_readable) {
        g_scan.unread++;
        return 0;
    }
    return o2n_safe_all_zero(p, n);
}

/* Separate histories for the lazy heap and MapPhysicalMemory. Direct
   mapping bounds the cost. A collision only forces an earlier resample. */
static O2nZeroRegion g_heap_regions[1024], g_own_regions[O2N_ZERO_REGIONS];
static O2nZeroHeat g_zero_heat[4096];
static O2nZeroFeedback g_zero_feedback;
static bool g_zero_pressure;
static uint64_t g_early_skips;
static uint32_t g_scan_pass;
static bool g_urgent, g_pack_burst, g_heat_safe, g_age_pressure;
/* Policy and cold-age floor are used only by the supervisor. */
static uint32_t g_steady_cold;
static uint64_t g_zero_region_skips, g_zero_cool_skips;

static bool skip_zero_region(O2nZeroRegion *r, uint64_t mapping, bool urgent)
{
    bool first = r->pass != g_scan_pass;
    bool skip = o2n_zero_skip(r, g_scan_pass, mapping, urgent);
    g_zero_region_skips += first && skip;
    return skip;
}

static bool scan_chunk(void *ctx, uint64_t addr)
{
    (void)ctx;
    if (expired(g_scan_until) || proactive_interrupted()) {
        /* commit_scan advances the cursor before calling us. Retry the
           unexamined chunk when the next regular prescan resumes. */
        g_cursor = (addr - g_o2n_commit.base) >> g_o2n_commit.shift;
        return false;
    }
    if (skipped(addr)) {
        g_scan.pooled++;
        return true;
    }
    O2nCommit *heap = &g_o2n_commit;
    uint64_t word = ((addr - heap->base) >> heap->shift) / 64;
    if (!heap->bitmap || word >= g_skip_words) {
        return false;
    }
    O2nZeroRegion *region = &g_heap_regions[word % 1024];
    uint64_t mapping = __atomic_load_n(heap->bitmap + word, __ATOMIC_RELAXED);
    if (heap->holes) {
        mapping ^= __atomic_load_n(heap->holes + word, __ATOMIC_RELAXED) * 31;
    }
    if (skip_zero_region(region, mapping ^ (word * 0x9e3779b97f4a7c15ull), g_urgent)) {
        return true;
    }
    g_scan.chunks++;
    uint64_t unread = g_scan.unread;
    int32_t z = o2n_commit_zero_runs(&g_o2n_commit, addr, RECLAIM_MIN_PAGES, scan_all_zero,
                                     add_run, NULL);
    if (z > 0 || (!z && unread == g_scan.unread)) {
        o2n_zero_sample(region, z > 0);
    }
    if (z > 0) {
        g_scan.zero_pages += (uint64_t)z;
    }
    return g_nruns < RECLAIM_MAX_RUNS && g_run_bytes < g_scan.want &&
           g_scan.chunks < RECLAIM_SCAN_CHUNKS;
}

/* The game's own memory: what it maps itself with MapPhysicalMemory, in the
   alias region below the runtime's side range (o2n/gate.h lazy_side). A
   title that maps all of its memory this way has no lazy heap, so the scan
   above reads nothing (one title: 0 MiB in 37 passes, with 3.2 GiB mapped
   by the game). Each prescan also counts the all-zero 64 KiB chunks of that
   memory outside the NVN pools and outside what the pools gave back
   (o2n/giveback.h), as far as RECLAIM_SCAN_CHUNKS allows, going on from
   where the last one stopped. They are counted only, not given back: the
   count says what giving them back would gain. */
#define OWN_CHUNK O2N_GB_CHUNK
#define OWN_PAGE 0x1000ull
#define OWN_MAX_SPANS (O2N_NVN_MAX_POOLS + O2N_BK_MAX) /* pools and kept GPU blocks */

/* Runs given back at once are at most this long (the pass reads a run again
   while the game is paused). */
#define OWN_RUN_MAX (16 * OWN_CHUNK)

static Run g_spans[OWN_MAX_SPANS];
static uint32_t g_nspans;
static bool g_spans_full;
static bool g_own_on; /* own-memory reclaims, after their self-test */
static uint64_t g_own_lo, g_own_hi, g_own_cursor;
static struct {
    uint64_t read, pooled, out, unread, zero, queries;
    bool too_many_pools;
} g_own;

static void own_range(void)
{
    u64 alias = 0, size = 0;
    if (R_FAILED(svcGetInfo(&alias, InfoType_AliasRegionAddress, CUR_PROCESS_HANDLE, 0)) ||
        R_FAILED(svcGetInfo(&size, InfoType_AliasRegionSize, CUR_PROCESS_HANDLE, 0)) || !size) {
        return;
    }
    uint64_t hi = alias + size;
    if (g_o2n_gate.lazy) {
        hi = g_o2n_gate.lazy_side ? g_o2n_gate.lazy_side : g_o2n_gate.lazy_base;
    }
    if (g_o2n_zram.arena) {
        hi = g_o2n_zram.arena;
    }
    g_own_lo = (alias + OWN_CHUNK - 1) & ~(OWN_CHUNK - 1);
    g_own_hi = hi & ~(OWN_CHUNK - 1);
    if (g_own_hi <= g_own_lo) {
        g_own_lo = g_own_hi = 0;
    }
}

static void add_span(void *ctx, uint64_t addr, uint64_t size)
{
    (void)ctx;
    if (g_nspans < OWN_MAX_SPANS) {
        g_spans[g_nspans].addr = addr;
        g_spans[g_nspans].size = size;
        g_nspans++;
    } else {
        g_spans_full = true;
    }
}

static int span_cmp(const void *a, const void *b)
{
    uint64_t x = ((const Run *)a)->addr, y = ((const Run *)b)->addr;
    return x < y ? -1 : x > y;
}

/* The pools' spans, sorted and merged. False if there are too many. */
/* Service thread is the sole writer. Protect just the most recent rapid
   reuse across pool generations, for up to half a second after the mapping.
   This affects only CPU prescans. Never pin, or exclude an emergency run. */
static uint64_t g_reuse_addr, g_reuse_size, g_reuse_until;
static bool g_allow_hint;

void o2n_reclaim_note_image(uint64_t addr, uint64_t size, uint32_t serial)
{
    static struct {
        uint64_t addr, size, tick;
        uint32_t serial;
    } recent[8];
    static unsigned cursor;
    if (size < (16ull << 20) || size > (32ull << 20)) {
        return;
    }
    uint64_t now = armGetSystemTick();
    for (unsigned i = 0; i < 8; i++) {
        if (recent[i].addr == addr && recent[i].size == size && recent[i].serial != serial &&
            now - recent[i].tick < 2 * 19200000ull) {
            __atomic_store_n(&g_reuse_until, 0, __ATOMIC_RELEASE);
            __atomic_store_n(&g_reuse_addr, addr, __ATOMIC_RELAXED);
            __atomic_store_n(&g_reuse_size, size, __ATOMIC_RELAXED);
            __atomic_store_n(&g_reuse_until, now + 9600000, __ATOMIC_RELEASE);
            break;
        }
    }
    unsigned i = cursor++ % 8;
    recent[i].addr = addr;
    recent[i].size = size;
    recent[i].serial = serial;
    recent[i].tick = now;
}

static bool own_spans(void)
{
    g_nspans = 0;
    g_spans_full = false;
    o2n_nvn_pool_spans(add_span, NULL);
    if (g_allow_hint && g_nspans < OWN_MAX_SPANS) {
        uint64_t until = __atomic_load_n(&g_reuse_until, __ATOMIC_ACQUIRE);
        if (until > armGetSystemTick()) {
            uint64_t addr = __atomic_load_n(&g_reuse_addr, __ATOMIC_RELAXED);
            uint64_t size = __atomic_load_n(&g_reuse_size, __ATOMIC_RELAXED);
            if (until == __atomic_load_n(&g_reuse_until, __ATOMIC_ACQUIRE)) {
                add_span(NULL, addr, size);
            }
        }
    }
    if (g_spans_full) {
        return false;
    }
    qsort(g_spans, g_nspans, sizeof(Run), span_cmp);
    uint32_t n = 0;
    for (uint32_t i = 0; i < g_nspans; i++) {
        uint64_t end = g_spans[i].addr + g_spans[i].size;
        if (n && g_spans[i].addr <= g_spans[n - 1].addr + g_spans[n - 1].size) {
            if (end > g_spans[n - 1].addr + g_spans[n - 1].size) {
                g_spans[n - 1].size = end - g_spans[n - 1].addr;
            }
        } else {
            g_spans[n++] = g_spans[i];
        }
    }
    g_nspans = n;
    return true;
}

/* True if [addr, addr + size) overlaps a pool. */
static bool in_spans(uint64_t addr, uint64_t size)
{
    uint32_t lo = 0, hi = g_nspans;
    while (lo < hi) { /* the first span that ends after addr */
        uint32_t mid = (lo + hi) / 2;
        if (g_spans[mid].addr + g_spans[mid].size <= addr) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return lo < g_nspans && g_spans[lo].addr < addr + size;
}

/* 1 if the chunk reads all zero, 0 if not, -1 if a page could not be read. */
static int own_chunk_zero(uint64_t addr)
{
    for (uint64_t off = 0; off < OWN_CHUNK; off += OWN_PAGE) {
        int z = o2n_safe_all_zero((const void *)(uintptr_t)(addr + off), OWN_PAGE);
        if (z != 1) {
            return z;
        }
    }
    return 1;
}

/* With own-memory reclaims: consecutive all-zero chunks become runs of at most
   OWN_RUN_MAX for the pass, while there is room and the pass wants more. */
static uint64_t g_own_run, g_own_run_size;

static void own_run_end(void)
{
    if (g_own_run_size && g_nruns < RECLAIM_MAX_RUNS && g_run_bytes < g_scan.want) {
        add_run(NULL, g_own_run, g_own_run_size);
    }
    g_own_run_size = 0;
}

static void own_run_add(uint64_t c)
{
    if (!g_own_on) {
        return;
    }
    if (g_own_run_size && (g_own_run + g_own_run_size != c || g_own_run_size >= OWN_RUN_MAX)) {
        own_run_end();
    }
    if (!g_own_run_size) {
        g_own_run = c;
    }
    g_own_run_size += OWN_CHUNK;
}

static uint64_t g_candidates[RECLAIM_SCAN_CHUNKS];
static unsigned g_candidates_n, g_rotation;

static void zero_return(uint64_t addr, uint64_t size, uint16_t now)
{
    for (uint64_t off = 0; off < size; off += OWN_CHUNK) {
        uint32_t chunk = (addr + off) >> O2N_GB_SHIFT;
        o2n_zero_return(&g_zero_heat[chunk % 4096], chunk, now);
    }
}

static bool zero_cooling(uint64_t addr, uint16_t now)
{
    uint32_t chunk = addr >> O2N_GB_SHIFT;
    bool cool = o2n_zero_cooling(&g_zero_heat[chunk % 4096], chunk, now);
    g_zero_cool_skips += cool;
    return cool;
}

/* Clip each mapping to a 16 MiB region. Keep disjoint fragments in
   separate slots so they do not continually reset one another. */
static O2nZeroRegion *own_zero_region(const MemoryInfo *mi, uint64_t c)
{
    uint64_t key = c >> O2N_ZERO_REGION_SHIFT;
    uint64_t lo = key << O2N_ZERO_REGION_SHIFT;
    uint64_t hi = lo + (1ull << O2N_ZERO_REGION_SHIFT);
    uint64_t start = mi->addr > lo ? mi->addr : lo;
    uint64_t end = mi->addr + mi->size < hi ? mi->addr + mi->size : hi;
    uint32_t version = __atomic_load_n(&g_o2n_zram.generation[key % O2N_ZERO_REGIONS],
                                       __ATOMIC_RELAXED);
    uint64_t mapping = (start << 13) | ((end - lo) >> 12);
    mapping ^= version * 0x9e3779b97f4a7c15ull;
    unsigned slot = (key + ((start - lo) >> 12) * 31) % O2N_ZERO_REGIONS;
    O2nZeroRegion *region = &g_own_regions[slot];
    return skip_zero_region(region, mapping, g_zero_pressure) ? NULL : region;
}

/* Reads at most *budget chunks in [from, to), returning the next address. */
static uint64_t own_scan_part(uint64_t from, uint64_t to, uint32_t *budget, uint64_t query_limit)
{
    uint64_t at = from;
    uint16_t now = o2n_zram_seconds();
    while (at < to && *budget && !expired(g_scan_until) && !proactive_interrupted()) {
        MemoryInfo mi;
        u32 pi;
        /* Small fragmented mappings may consume no whole chunks. Bound
           their queries too, keeping the same cursor across both legs. */
        if (g_own.queries >= query_limit) {
            *budget = 0;
            return at;
        }
        g_own.queries++;
        if (R_FAILED(svcQueryMemory(&mi, &pi, at)) || mi.addr + mi.size <= at) {
            return to;
        }
        uint64_t bend = mi.addr + mi.size < to ? mi.addr + mi.size : to;
        if (mi.type == 0x05 /* Normal: MapPhysicalMemory's */ && mi.perm == Perm_Rw &&
            mi.attr == 0) {
            uint64_t c = (at + OWN_CHUNK - 1) & ~(OWN_CHUNK - 1);
            for (; c + OWN_CHUNK <= bend; c += OWN_CHUNK) {
                if (!*budget || expired(g_scan_until) || proactive_interrupted()) {
                    return c;
                }
                (*budget)--;
                if (in_spans(c, OWN_CHUNK)) {
                    g_own.pooled += OWN_CHUNK;
                    if (o2n_gpu_cold_pressure(true, free_bytes()) &&
                        !o2n_gb_is_out(&g_o2n_gb, c) &&
                        o2n_nvn_gpu_cold_target(c, OWN_CHUNK) &&
                        g_candidates_n < RECLAIM_SCAN_CHUNKS) {
                        g_candidates[g_candidates_n++] = c;
                    }
                    own_run_end();
                    continue;
                }
                if (o2n_gb_is_out(&g_o2n_gb, c)) {
                    g_own.out += OWN_CHUNK;
                    own_run_end();
                    continue;
                }
                if (zero_cooling(c, now)) {
                    own_run_end();
                    continue;
                }
                O2nZeroRegion *region = own_zero_region(&mi, c);
                if (!region) {
                    /* Keep discovery independent of zero yield. The paused
                       hash and save paths still validate the whole chunk. */
                    if (g_candidates_n < RECLAIM_SCAN_CHUNKS) {
                        g_candidates[g_candidates_n++] = c;
                    }
                    own_run_end();
                    continue;
                }
                g_own.read += OWN_CHUNK;
                int z = own_chunk_zero(c);
                if (z >= 0) {
                    o2n_own_zero_sample(region, z > 0, &g_zero_feedback);
                }
                if (z < 0) {
                    g_own.unread += OWN_CHUNK;
                } else if (!z && g_candidates_n < RECLAIM_SCAN_CHUNKS) {
                    g_candidates[g_candidates_n++] = c;
                } else if (z) {
                    g_own.zero += OWN_CHUNK;
                    own_run_add(c);
                    continue;
                }
                own_run_end();
            }
        }
        own_run_end();
        at = mi.addr + mi.size;
    }
    return at < to ? at : to;
}

static void own_scan(void)
{
    g_candidates_n = 0;
    memset(&g_own, 0, sizeof(g_own));
    if (!g_own_hi) {
        return;
    }
    if (!own_spans()) {
        g_own.too_many_pools = true;
        return;
    }
    /* A bounded emergency slice can finish early enough for kept data.
       The cursor continues in the next pass, just as in a normal scan. */
    uint64_t query_limit;
    uint32_t budget = own_scan_budget(&g_zero_feedback, g_scan_until != 0, g_zero_pressure,
                                      g_pass_failed, &query_limit);
    uint64_t start = g_own_cursor >= g_own_lo && g_own_cursor < g_own_hi ? g_own_cursor : g_own_lo;
    g_own_run_size = 0;
    uint64_t at = own_scan_part(start, g_own_hi, &budget, query_limit);
    if (at >= g_own_hi && budget && start > g_own_lo) {
        at = own_scan_part(g_own_lo, start, &budget, query_limit);
    }
    own_run_end();
    if (!g_pass_failed) {
        o2n_zero_feedback(&g_zero_feedback, g_own.read - g_own.unread, g_own.zero);
    }
    g_own_cursor = at >= g_own_hi ? g_own_lo : at;
}

/* While the game is paused (batch): the ranges SVCs in flight name, for the
   own runs (the lazy heap's go into g_skip). */
#define OWN_MAX_HELD 512
static Run g_held_own[OWN_MAX_HELD];
static uint32_t g_nheld_own;
static bool g_held_full;

static void held_range(void *ctx, uint64_t addr, uint64_t size)
{
    skip_range(ctx, addr, size);
    if (!g_own_on || !size) {
        return;
    }
    if (g_nheld_own < OWN_MAX_HELD) {
        g_held_own[g_nheld_own].addr = addr;
        g_held_own[g_nheld_own].size = size;
        g_nheld_own++;
    } else {
        g_held_full = true;
    }
}

static bool held_by_svc(uint64_t addr, uint64_t size)
{
    for (uint32_t i = 0; i < g_nheld_own; i++) {
        const Run *h = &g_held_own[i];
        if (h->addr < addr + size && addr < h->addr + h->size) {
            return true;
        }
    }
    return false;
}

/* Runs of zero pages outside the pools, while the game runs (a page may be
   written after this; the pass checks again with the page read-only). Goes
   on from where the last one stopped. */
static void prescan_split(uint64_t want, uint64_t own_slice_ns)
{
    g_scan_pass++;
    g_nruns = 0;
    g_run_bytes = 0;
    memset(&g_scan, 0, sizeof(g_scan));
    g_scan.want = want;
    g_block_lo = g_block_hi = 0; /* the memory map changed since the last prescan */
    memset(g_skip, 0, g_skip_words * sizeof(uint64_t));
    o2n_nvn_pool_spans(skip_range, NULL);
    o2n_commit_scan(&g_o2n_commit, &g_cursor, scan_chunk, NULL);
    if (own_slice_ns) {
        g_stat.prescan_budget_yields += expired(g_scan_until);
        g_scan_until = armGetSystemTick() + armNsToTicks(own_slice_ns);
    }
    own_scan();
    if (own_slice_ns) {
        g_stat.prescan_budget_yields += expired(g_scan_until);
    }
}

static void prescan(uint64_t want)
{
    prescan_split(want, 0);
}

static void log_scan(void)
{
    if (g_o2n_gfx.diagnostics) {
        uint64_t covered = g_own.read + g_own.pooled + g_own.out;
        O2N_INFO("memory reclaim: own scan_budget %lu KiB scan_covered %lu KiB including "
                 "skips, actually_reclaimed %lu KiB (last pass, all sources)",
                 (unsigned long)((g_zero_feedback.budget * OWN_CHUNK) >> 10),
                 (unsigned long)(covered >> 10), (unsigned long)(g_last_got >> 10));
    }
    O2N_INFO("memory reclaim: last scan read %lu chunks (%lu in NVN pools passed over; %lu pages "
             "not mapped or not readable, %lu memory queries): %lu MiB in all-zero pages, %lu "
             "MiB of them in %u runs of %u pages or more (wanted %lu MiB)",
             (unsigned long)g_scan.chunks, (unsigned long)g_scan.pooled,
             (unsigned long)g_scan.unread, (unsigned long)g_scan.queries,
             (unsigned long)((g_scan.zero_pages * O2N_COMMIT_PAGE) >> 20),
             (unsigned long)(g_run_bytes >> 20), g_nruns, RECLAIM_MIN_PAGES,
             (unsigned long)(g_scan.want >> 20));
    if (g_own.too_many_pools) {
        O2N_INFO("memory reclaim: the game's own memory was not read (more than %u NVN pools)",
                 OWN_MAX_SPANS);
    } else if (g_own.read || g_own.pooled || g_own.out) {
        O2N_INFO_LONG("memory reclaim: the game's own memory (MapPhysicalMemory): the last scan read "
                 "%lu MiB outside the NVN pools (%lu MiB in pools passed over, %lu MiB given "
                 "back already, %lu MiB not readable, %lu memory queries): %lu MiB in all-zero "
                 "64 KiB chunks (%s)",
                 (unsigned long)(g_own.read >> 20), (unsigned long)(g_own.pooled >> 20),
                 (unsigned long)(g_own.out >> 20), (unsigned long)(g_own.unread >> 20),
                 (unsigned long)g_own.queries, (unsigned long)(g_own.zero >> 20),
                 g_own_on ? "own-memory reclaims: given back" : "counted, not given back");
    }
    if (g_own_on) {
        O2N_INFO_LONG("memory reclaim: own memory: %lu MiB of the game's own memory given back in all "
                 "(%lu runs; %lu kept by the kernel, %lu written meanwhile, %lu failed unmaps, "
                 "%lu in a pool or named by an SVC, %lu left out by a batch that could not list "
                 "them); %lu chunks touched and mapped again so far (all give-backs)",
                 (unsigned long)(g_stat.own_bytes >> 20), (unsigned long)g_stat.own_runs,
                 (unsigned long)g_stat.own_busy, (unsigned long)g_stat.own_not_zero,
                 (unsigned long)g_stat.own_failed, (unsigned long)g_stat.own_skipped,
                 (unsigned long)g_stat.own_refused,
                 (unsigned long)__atomic_load_n(&g_o2n_gb.faults, __ATOMIC_RELAXED));
        if (g_stat.kept_runs || g_stat.kept_changed || g_stat.kept_busy || g_stat.kept_failed ||
            g_stat.kept_refused || g_stat.kept_locked || g_stat.kept_reused_left) {
            O2N_INFO_LONG("memory reclaim: data finalized pools left: %lu MiB given back in all "
                          "(%lu runs after failed maps; "
                          "%lu retired to preserve reused data; "
                          "%lu kept resident (not verified zero), %lu because "
                          "they are no plain memory now, %lu failed unmaps, %lu passed over in "
                          "a live pool or named by an SVC, %lu batches that could not check "
                          "them, %lu that found the list busy)",
                          (unsigned long)(g_stat.kept_bytes >> 20),
                          (unsigned long)g_stat.kept_runs,
                          (unsigned long)g_stat.kept_reused_left,
                          (unsigned long)g_stat.kept_changed,
                          (unsigned long)g_stat.kept_busy, (unsigned long)g_stat.kept_failed,
                          (unsigned long)g_stat.kept_skipped, (unsigned long)g_stat.kept_refused,
                          (unsigned long)g_stat.kept_locked);
        }
    }
}

static bool plain(uint64_t addr, uint64_t size)
{
    MemoryInfo mi;
    u32 pi;
    if (R_FAILED(svcQueryMemory(&mi, &pi, addr))) {
        return false;
    }
    return mi.type == 0x05 /* Normal: MapPhysicalMemory's (self-test) */ &&
           mi.perm == Perm_Rw && mi.attr == 0 && mi.addr <= addr &&
           addr + size <= mi.addr + mi.size;
}

static uint32_t protect(uint64_t addr, uint64_t size, bool writable)
{
    uint32_t rc = svcSetMemoryPermission((void *)(uintptr_t)addr, size, writable ? Perm_Rw : Perm_R);
    if (rc && writable) {
        O2N_ERR("memory reclaim: restoring read/write on 0x%lx+0x%lx failed: 0x%x",
                (unsigned long)addr, (unsigned long)size, rc);
        o2n_gate_stop_what(O2N_STOP_MEMORY, rc, addr, 0, "reclaim permission rollback failed");
    }
    return rc;
}

/* Plain reads: the range was checked mapped and readable, and nothing can
   unmap it meanwhile. A fault here would wait for the user exception slot,
   which a paused game thread may hold. */
static int plain_all_zero(const void *p, size_t n)
{
    const volatile uint64_t *w = p;
    for (size_t i = 0; i < n / 8; i++) {
        if (w[i]) {
            return 0;
        }
    }
    return 1;
}

static const O2nReclaimOps k_ops = {plain, protect, o2n_commit_svc_unmap, plain_all_zero};

/* With the game paused (batch): gives back the data finalized pools left
   (o2n/giveback.h O2nGbKeep), oldest first from run *next, until want is met
   or the time is up. A run a live pool covers or an SVC names stays noted;
   one not proven zero, or no longer plain memory, loses its discard note
   (the game uses that memory again); a failed unmap leaves it noted. A run
   the game made a pool over again before stays mapped. Returns 1 if runs
   are left to try, 2 if the service thread is noting a pool, 0 otherwise. */
static int kept_batch(uint32_t *next, uint64_t want, uint64_t *got, u64 t0, uint64_t pause_ns)
{
    if (!o2n_nvn_kept_trylock()) {
        g_stat.kept_locked++;
        return 2;
    }
    O2nGbKeep *k = &g_o2n_gb_keep;
    uint32_t i = *next;
    int more = 0;
    while (i < k->n && *got < want) {
        const O2nGbKept e = k->e[i];
        if (!o2n_gb_kept_valid(k, &g_o2n_gb, e.addr, e.size)) {
            g_stat.kept_busy++;
            o2n_gb_keep_remove(k, &g_o2n_gb, i);
        } else if (o2n_gb_kept_reused(k, &g_o2n_gb, e.addr, e.size)) {
            /* Preserve the existing per-chunk reuse bits; the other chunks
               may still be considered for lossless compression. */
            g_stat.kept_reused_left++;
            o2n_gb_keep_remove(k, &g_o2n_gb, i);
        } else if (in_spans(e.addr, e.size) || held_by_svc(e.addr, e.size)) {
            g_stat.kept_skipped++;
            i++;
        } else {
            /* An unchanged hash is not proof that a later pool will not
               reuse the texels. Only discard verified zeroes; retiring the
               note below keeps nonzero data resident unless independently
               eligible for lossless reclaim. */
            switch (o2n_gb_reclaim(&g_o2n_gb, e.addr, e.size, &k_ops)) {
            case O2N_RECLAIM_DONE:
                *got += e.size;
                g_stat.kept_runs++;
                g_stat.kept_bytes += e.size;
                o2n_nvn_kept_given(e.size);
                o2n_gb_keep_remove(k, &g_o2n_gb, i);
                break;
            case O2N_RECLAIM_NOT_ZERO:
                g_stat.kept_changed++;
                o2n_gb_keep_remove(k, &g_o2n_gb, i);
                break;
            case O2N_RECLAIM_BUSY:
                g_stat.kept_busy++;
                o2n_gb_keep_remove(k, &g_o2n_gb, i);
                break;
            case O2N_RECLAIM_FAILED:
                g_stat.kept_failed++;
                i++;
                break;
            case O2N_RECLAIM_RESTORE_FAILED:
                g_stat.kept_failed++;
                goto unlock;
            }
        }
        if (armTicksToNs(armGetSystemTick() - t0) >= pause_ns) {
            more = i < k->n && *got < want;
            break;
        }
    }
unlock:
    o2n_nvn_kept_unlock();
    *next = i;
    return more;
}

typedef struct {
    uint32_t handles[O2N_GATE_MAX_THREADS];
    uint32_t stopped[O2N_GATE_MAX_THREADS], n;
    uint32_t count;
} PausedGame;

/* With o2n_pause_lock held. Even on failure the caller resumes the threads
   this pause acquired. */
static Result pause_game(PausedGame *game)
{
    game->count = o2n_gate_threads(game->handles, O2N_GATE_MAX_THREADS);
    Result failure = o2n_gate_pause_threads(game->handles, game->count, false,
                                            game->stopped, &game->n);
    uint32_t again[O2N_GATE_MAX_THREADS];
    if (game->count != o2n_gate_threads(again, O2N_GATE_MAX_THREADS) ||
        memcmp(again, game->handles, game->count * sizeof(*again))) {
        failure = UINT32_MAX;
    }
    return failure;
}

static bool resume_game(const PausedGame *game)
{
    return !o2n_gate_resume_threads(game->stopped, game->n);
}

static void check_pool_hold(void *ctx, uint64_t addr, uint64_t size)
{
    Run *range = ctx;
    if (size && addr < range->addr + range->size &&
        (addr >= range->addr || size > range->addr - addr)) {
        range->size = 0;
    }
}

/* RECLAIM_URGENT controls cadence. Use the configured urgent pass
   threshold and the supervisor's critical low-water mark for yielding. */
static bool yield_to_restore(bool failed)
{
    bool wanted = o2n_restore_lock_wanted();
    if (!wanted || failed) {
        return false;
    }
    uint64_t urgent = g_urgent_below > (64ull << 20) ? g_urgent_below : (64ull << 20);
    uint32_t pending = __atomic_load_n(&g_o2n_commit.oom_want, __ATOMIC_ACQUIRE);
    return o2n_reclaim_yield(wanted, failed, pending, free_bytes(), urgent);
}

uint64_t o2n_reclaim_pool_zeros(uint64_t addr, uint64_t size)
{
    O2nCommit *c = &g_o2n_commit;
    if (!g_ready || !size || size > UINT64_MAX - addr || !o2n_commit_inside(c, addr) ||
        !o2n_commit_inside(c, addr + size - 1)) {
        return 0;
    }
    uint64_t chunk = UINT64_C(1) << c->shift;
    uint64_t end = (addr + size) & ~(chunk - 1);
    uint64_t at = (addr + chunk - 1) & ~(chunk - 1);
    uint64_t got = 0;
    while (at < end && resource_left() > RECLAIM_RESOURCE_SPARE) {
        if (yield_to_restore(false) || !o2n_pause_try()) {
            break;
        }
        u64 t0 = armGetSystemTick();
        PausedGame game;
        bool ok = R_SUCCEEDED(pause_game(&game));
        uint32_t handles[O2N_GATE_MAX_THREADS];
        uint32_t count = o2n_gate_threads(handles, O2N_GATE_MAX_THREADS);
        /* A thread created while the earlier handles were being paused
           would be free to write into the pool. */
        Run range = {at, end - at};
        ok = ok && count == game.count &&
             !memcmp(handles, game.handles, count * sizeof(handles[0])) &&
             o2n_gate_inflight(check_pool_hold, &range) && range.size;
        if (ok) {
            do {
                O2nReclaimResult result = o2n_commit_reclaim(c, at, chunk, &k_ops);
                if (result == O2N_RECLAIM_RESTORE_FAILED) {
                    ok = false;
                    break;
                }
                if (result == O2N_RECLAIM_DONE) {
                    got += chunk;
                }
                at += chunk;
            } while (at < end && armTicksToNs(armGetSystemTick() - t0) < RECLAIM_BG_PAUSE_NS);
        }
        ok = resume_game(&game) && ok;
        o2n_pause_unlock();
        if (!ok) {
            break;
        }
    }
    return got;
}

/* Sample under the same pause and exclusions as eviction. Revisit the
   bounded queue on the next pass. Hash stability is only a coldness hint,
   never the protection against writes. */
#define COLD_MAX 512
static struct {
    uint64_t addr, hash;
    uint16_t stamp;
} g_cold[COLD_MAX];
static unsigned g_head, g_count, g_old, g_seen, g_cold_limit;
static int64_t g_net;

static bool zram_batch(uint64_t want, u64 t0, uint64_t budget)
{
    O2nZram *z = &g_o2n_zram;
    uint16_t now = o2n_zram_seconds();
    /* A failed map can require immediate packing even above the free
       watermark. Keep eligibility (including mandatory cooldown) intact. */
    bool urgent = g_urgent || g_pass_failed;
    uint64_t left = free_bytes();
    if (z->card) {
        z->card->raw_pressure = o2n_card_raw_pressure(left, urgent);
    }
    bool ok = true;
    while (!z->disabled && (g_old || (g_seen < g_candidates_n && g_count < g_cold_limit)) &&
           g_net < (int64_t)want && armTicksToNs(armGetSystemTick() - t0) < budget) {
        bool revisit = g_old != 0;
        uint64_t a, hash = 0;
        uint16_t stamp = now;
        if (revisit) {
            a = g_cold[g_head].addr;
            hash = g_cold[g_head].hash;
            stamp = g_cold[g_head].stamp;
            g_head = (g_head + 1) % COLD_MAX;
            g_old--;
            g_count--;
        } else {
            a = g_candidates[g_rotation++ % g_candidates_n];
            g_seen++;
        }
        O2nHeat *heat = &z->heat_stats;
        if (a < g_own_lo || a >= g_own_hi || o2n_gb_is_out(&g_o2n_gb, a)) {
            continue;
        }
        bool cold_gpu = o2n_gpu_cold_pressure(true, left) &&
                        o2n_nvn_gpu_cold_target(a, OWN_CHUNK) != 0;
        if ((!cold_gpu && (o2n_zram_pinned(z, a) || in_spans(a, OWN_CHUNK))) ||
            held_by_svc(a, OWN_CHUNK) ||
            o2n_gb_kept_check(&g_o2n_gb_keep, &g_o2n_gb, a, OWN_CHUNK) ||
            o2n_gb_kept_reused(&g_o2n_gb_keep, &g_o2n_gb, a, OWN_CHUNK)) {
            heat->samples[O2N_HEAT_PINNED]++;
            continue;
        }
        if (cold_gpu && o2n_zram_pinned(z, a)) {
            o2n_zram_unpin(z, a, OWN_CHUNK);
        }
        if (!o2n_zram_eligible(z, a, now) || zero_cooling(a, now) ||
            !o2n_zram_mature_mode(z, a, now, urgent ||
                (g_pack_burst && !g_age_pressure && !(g_heat_safe && heat->protect)), g_age_pressure)) {
            heat->samples[O2N_HEAT_HOT]++;
            continue;
        }
        uint32_t idx = (uint32_t)((a - z->base) >> O2N_GB_SHIFT);
        unsigned density = z->hot_backoff ? o2n_heat_density(heat, idx, now) : 0;
        if (density >= 6 && !urgent) {
            heat->samples[O2N_HEAT_HOT]++;
            continue;
        }
        if (!plain(a, OWN_CHUNK)) {
            continue;
        }
        uint64_t current = o2n_gb_hash((void *)(uintptr_t)a, OWN_CHUNK);
        bool same = revisit && hash == current;
        uint16_t age = now - stamp;
        O2nHeatClass state = o2n_heat_class(false, false, same, density, age,
                                           urgent || !z->hot_backoff);
        if (!urgent && !g_pack_burst && age < g_steady_cold &&
            (state == O2N_HEAT_COLD || state == O2N_HEAT_FROZEN)) {
            state = O2N_HEAT_WARM;
        }
        if (state == O2N_HEAT_COLD && z->hot_backoff &&
            o2n_heat_delay(heat, g_heat_safe, density, (uint16_t)(now - stamp))) {
            /* Retain the original stamp on requeue so protection expires. */
            heat->protected_samples++;
            state = O2N_HEAT_WARM;
        }
        heat->samples[state]++;
        if (state == O2N_HEAT_WARM) {
            if (revisit && !same) {
                heat->changed++;
                continue; /* a writer wins; rediscover on a later scan */
            }
            unsigned i = (g_head + g_count++) % COLD_MAX;
            g_cold[i].addr = a;
            g_cold[i].hash = current;
            g_cold[i].stamp = stamp;
        } else if (state == O2N_HEAT_COLD || state == O2N_HEAT_FROZEN) {
            uint64_t before = z->slabs;
            O2nReclaimResult r = o2n_zram_save_hashed(z, &g_o2n_gb, a, now, &k_ops, current);
            g_net -= (int64_t)z->slabs - (int64_t)before;
            if (r == O2N_RECLAIM_DONE) {
                if (!o2n_zram_out(z, a)) {
                    zero_return(a, OWN_CHUNK, now);
                }
                g_net += OWN_CHUNK;
            } else if (r == O2N_RECLAIM_RESTORE_FAILED) {
                ok = false;
                break;
            }
            /* Re-sample after giving back a page or changing slab backing.
               Skipped pages leave the pause's pressure sample unchanged. */
            if (r == O2N_RECLAIM_DONE || z->slabs != before) {
                left = free_bytes();
            }
        }
    }
    if (z->card) {
        z->card->raw_pressure = false;
    }
    return ok;
}

/* One pause: the game's threads stopped, the runs from *next on reclaimed
   until the time is up or want is met (kept: the data finalized pools left
   instead, *more as kept_batch returns). Returns false if the game could
   not be paused safely. */
static bool batch(uint32_t *next, uint64_t want, uint64_t *got, uint64_t pause_ns, bool kept, bool compress,
                  int *more, uint64_t deadline, bool regular)
{
    if (!next || !got || !more || !g_skip || !g_skip_words) {
        return false;
    }
    if (deadline) {
        u64 now = armGetSystemTick();
        if (now >= deadline || armTicksToNs(deadline - now) < 1000000) {
            return false;
        }
        uint64_t left = armTicksToNs(deadline - now);
        if (pause_ns > left) {
            pause_ns = left;
        }
    }
    if (proactive_interrupted() || yield_to_restore(g_pass_failed)) {
        return false;
    }
    /* Zero and finalized-pool runs also publish out bits before unmapping.
       A service remap must not clear those bits during that interval. */
    bool owns_physical = g_own_on && o2n_gb_try_reclaim(&g_o2n_phys_owner);
    if (!owns_physical && (compress || kept)) {
        return false;
    }
    if (!o2n_pause_try()) {
        if (owns_physical) {
            o2n_phys_released();
        }
        return false;
    }
    u64 t0 = armGetSystemTick();
    PausedGame game;
    Result rc = pause_game(&game);
    bool ok = R_SUCCEEDED(rc);
    if (!ok) {
        __atomic_store_n(&g_stat.last_rc, rc, __ATOMIC_RELAXED);
    }
    bool own_ok = false;
    if (ok) {
        memset(g_skip, 0, g_skip_words * sizeof(uint64_t));
        o2n_nvn_pool_spans(skip_range, NULL);
        g_nheld_own = 0;
        g_held_full = false;
        if (!o2n_gate_inflight(held_range, NULL)) {
            __atomic_add_fetch(&g_stat.refused, 1, __ATOMIC_RELAXED);
            ok = false;
        }
        /* The pools as they are now, for the own runs (sorted, no lock). */
        own_ok = ok && owns_physical && !g_held_full && own_spans();
    }
    if (ok && compress) {
        g_stat.pauses++;
        ok = own_ok && zram_batch(want - *got, t0, pause_ns);
    } else if (ok && kept) {
        g_stat.pauses++;
        if (own_ok) {
            *more = kept_batch(next, want, got, t0, pause_ns);
        } else {
            g_stat.kept_refused++;
            *more = 0;
        }
    } else if (ok) {
        g_stat.pauses++;
        uint32_t first = *next;
        while (*next < g_nruns && *got < want) {
            /* Check before consuming the cursor, including when prior runs
               were skipped or setup exhausted the regular pause budget. */
            if (regular && armTicksToNs(armGetSystemTick() - t0) >= pause_ns) {
                g_stat.pause_budget_yields++;
                /* Setup alone can consume the slice on a fragmented map.
                   End this pass if there was no progress, so it cannot
                   repeatedly pause the game without checking a run. */
                ok = *next != first;
                break;
            }
            const Run *r = &g_runs[(*next)++];
            if (!o2n_commit_inside(&g_o2n_commit, r->addr)) {
                /* The game's own memory (own-memory reclaims). */
                if (!own_ok) {
                    g_stat.own_refused++;
                    continue;
                }
                if (in_spans(r->addr, r->size) || held_by_svc(r->addr, r->size)) {
                    g_stat.own_skipped++;
                    continue;
                }
                switch (o2n_gb_reclaim(&g_o2n_gb, r->addr, r->size, &k_ops)) {
                case O2N_RECLAIM_DONE:
                    *got += r->size;
                    zero_return(r->addr, r->size, o2n_zram_seconds());
                    g_stat.own_runs++;
                    g_stat.own_bytes += r->size;
                    break;
                case O2N_RECLAIM_BUSY:
                    g_stat.own_busy++;
                    break;
                case O2N_RECLAIM_NOT_ZERO:
                    g_stat.own_not_zero++;
                    break;
                case O2N_RECLAIM_FAILED:
                    g_stat.own_failed++;
                    break;
                case O2N_RECLAIM_RESTORE_FAILED:
                    g_stat.own_failed++;
                    ok = false;
                    goto resume;
                }
                if (!regular && armTicksToNs(armGetSystemTick() - t0) >= pause_ns) {
                    break;
                }
                continue;
            }
            if (skipped(r->addr)) {
                g_stat.skipped++;
                continue;
            }
            switch (o2n_commit_reclaim(&g_o2n_commit, r->addr, r->size, &k_ops)) {
            case O2N_RECLAIM_DONE:
                *got += r->size;
                g_stat.runs++;
                break;
            case O2N_RECLAIM_BUSY:
                g_stat.busy++;
                break;
            case O2N_RECLAIM_NOT_ZERO:
                g_stat.not_zero++;
                break;
            case O2N_RECLAIM_FAILED:
                g_stat.failed++;
                break;
            case O2N_RECLAIM_RESTORE_FAILED:
                g_stat.failed++;
                ok = false;
                goto resume;
            }
            if (!regular && armTicksToNs(armGetSystemTick() - t0) >= pause_ns) {
                break;
            }
        }
    }
resume:
    ok = resume_game(&game) && ok;
    uint64_t ns = armTicksToNs(armGetSystemTick() - t0);
    o2n_pause_unlock();
    if (owns_physical) {
        o2n_phys_released();
    }
    progress();
    __atomic_add_fetch(&g_stat.pause_ns_total, ns, __ATOMIC_RELAXED);
    if (ns > g_stat.pause_ns_max) {
        g_stat.pause_ns_max = ns;
    }
    return ok;
}

/* The copy is prepared before taking the pause. Refuse a busy lock
   instead of delaying the graphics service or waiting on a fault. */
uint64_t o2n_reclaim_lazy_publish(uint64_t addr, uint32_t rec, uint64_t target)
{
    if ((target && !o2n_gpu_cold_pressure(true, free_bytes())) ||
        yield_to_restore(g_pass_failed) || !o2n_pause_try()) {
        o2n_lzram_forget(rec);
        return 0;
    }
    PausedGame game;
    uint64_t got = 0;
    if (!pause_game(&game) && o2n_gate_threads_complete()) {
        got = o2n_lzram_publish(addr, rec, target);
    } else {
        o2n_lzram_forget(rec);
    }
    /* Keep accounting for a committed publish even on a fatal stop. */
    resume_game(&game);
    o2n_pause_unlock();
    return got;
}

/* Temporarily run the prescan at low priority on any application core. */
typedef struct {
    s32 prio;
    u64 mask;
    bool low, wide;
} LowPrio;

/* 1 while a background pass has the supervisor at RECLAIM_SCAN_PRIORITY, 2
   once the run watchdog gave it its own priority back (boot.c) because it
   got no CPU there: later passes keep its priority. */
volatile uint32_t g_o2n_reclaim_low;

static void low_enter(LowPrio *l)
{
    s32 ideal = 0;
    l->prio = -1;
    l->mask = 0;
    bool have_prio = R_SUCCEEDED(svcGetThreadPriority(&l->prio, CUR_THREAD_HANDLE));
    bool have_mask = R_SUCCEEDED(svcGetThreadCoreMask(&ideal, &l->mask, CUR_THREAD_HANDLE));
    /* Cores first (-3: keep the ideal core): lowered on core 0 alone, it
       can get no CPU for many seconds while the game loads. */
    l->wide = have_mask && R_SUCCEEDED(svcSetThreadCoreMask(CUR_THREAD_HANDLE, -3,
                                                            RECLAIM_SCAN_CORES));
    uint32_t off = 0;
    l->low = have_prio && __atomic_compare_exchange_n(&g_o2n_reclaim_low, &off, 1, false,
                                                      __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
    if (l->low && R_FAILED(svcSetThreadPriority(CUR_THREAD_HANDLE, RECLAIM_SCAN_PRIORITY))) {
        l->low = false;
        __atomic_store_n(&g_o2n_reclaim_low, 0, __ATOMIC_RELEASE);
    }
}

/* The priority first, then the cores: the reverse of low_enter. Back on core
   0 alone while still low, the supervisor waits there behind the game's
   threads, and a background pass leaves once for every chunk it packs: in
   a battle that held a pass for over 5 s, with enough CPU now and then that
   the run watchdog never saw it starve. */
static void low_leave(const LowPrio *l)
{
    if (l->low) {
        svcSetThreadPriority(CUR_THREAD_HANDLE, (u32)l->prio);
        uint32_t on = 1; /* 2 stays */
        __atomic_compare_exchange_n(&g_o2n_reclaim_low, &on, 0, false, __ATOMIC_ACQ_REL,
                                    __ATOMIC_ACQUIRE);
    }
    if (l->wide) {
        svcSetThreadCoreMask(CUR_THREAD_HANDLE, -3, l->mask);
    }
}

static void prescan_low(uint64_t want, bool regular)
{
    LowPrio lp;
    low_enter(&lp);
    if (regular) {
        /* Both rotating cursors get a turn, even on a fragmented heap.
           This scan runs below the game, before pausing any threads. */
        g_scan_until = armGetSystemTick() + armNsToTicks(O2N_RECLAIM_BG_PAUSE_NS);
        prescan_split(want, O2N_RECLAIM_BG_PAUSE_NS);
        g_scan_until = 0;
    } else {
        prescan(want);
    }
    low_leave(&lp);
    bool low = lp.low, wide = lp.wide;
    if (!g_stat.bg_noted) {
        g_stat.bg_noted = true;
        O2N_INFO("memory reclaim: background and low-yield passes prescan at priority 0x%x "
                 "on cores 0x%lx (%s, %s); background batches use up to %lu ms pauses, at least %lu ms apart",
                 RECLAIM_SCAN_PRIORITY, (unsigned long)RECLAIM_SCAN_CORES,
                 low ? "priority set" : "priority unchanged",
                 wide ? "cores set" : "cores unchanged",
                 (unsigned long)(O2N_RECLAIM_BG_PAUSE_NS / 1000000ull),
                 (unsigned long)(RECLAIM_BG_GAP_NS / 1000000ull));
    }
}

/* failed: a map has failed (the game's or the runtime's). */
/* No game pause, allocator, fence or IPC while owning the private arena. */
static uint64_t compact(uint64_t left, uint64_t deadline)
{
    uint64_t none = 0;
    if (!g_o2n_zram.map || expired(deadline) ||
        !__atomic_compare_exchange_n(&g_o2n_phys_owner, &none, UINT64_MAX, false,
                                     __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
        return 0;
    }
    unsigned attempts = o2n_zram_attempts(left);
    /* 125 us per attempt at 19.2 MHz, bounded by the caller's deadline. */
    uint64_t end = armGetSystemTick() + attempts * 2400u;
    uint64_t got = 0;
    if (o2n_zram_should_compact(&g_o2n_zram, left)) {
        got = o2n_zram_compact(&g_o2n_zram, attempts, expired,
                               deadline && deadline < end ? deadline : end);
    }
    o2n_phys_released();
    return got;
}

static bool batch_gap(uint64_t gap_ns, uint64_t deadline)
{
    if (deadline) {
        uint64_t now = armGetSystemTick();
        if (now >= deadline || armTicksToNs(deadline - now) <= gap_ns + 1000000) {
            return false;
        }
    }
    while (g_proactive && gap_ns > 1000000) {
        if (proactive_interrupted()) {
            return false;
        }
        svcSleepThread(1000000);
        gap_ns -= 1000000;
    }
    svcSleepThread(gap_ns);
    return !proactive_interrupted();
}

/* Leave a pending request for the supervisor instead of finishing a
   long background sweep while a game thread waits for memory. */
static bool oom_hurry(bool background)
{
    return background && __atomic_load_n(&g_o2n_commit.oom_want, __ATOMIC_ACQUIRE) != 0;
}

void o2n_reclaim_set_urgent_below(uint32_t mib)
{
    g_urgent_below = (uint64_t)mib << 20;
}

const O2nReclaimOps *o2n_reclaim_ops(void)
{
    return &k_ops;
}

uint64_t o2n_reclaim_urgent_passes(void)
{
    return __atomic_load_n(&g_stat.urgent_passes, __ATOMIC_RELAXED);
}

uint64_t o2n_reclaim_waited_passes(void)
{
    return __atomic_load_n(&g_stat.waited_passes, __ATOMIC_RELAXED);
}

/* Only the supervisor compresses. Both callers hold g_busy, which also
   protects the candidate list. zram_batch rechecks each page while paused. */
static bool pack_stage(uint64_t want, bool background, bool gentle, uint64_t pause_ns,
                       uint64_t gap_ns, bool gap_first, uint64_t deadline)
{
    uint32_t next = 0;
    int more = 0;
    g_cold_limit = gentle ? 256 : COLD_MAX;
    g_old = g_count;
    g_seen = 0;
    g_net = 0;
    for (unsigned i = 0; i < (gentle ? 2u : background ? 4u : 8u) &&
         (g_old || (g_seen < g_candidates_n && g_count < g_cold_limit)) &&
         g_net < (int64_t)want && resource_left() > RECLAIM_RESOURCE_SPARE; i++) {
        uint64_t got = 0;
        if (expired(deadline) || oom_hurry(background) ||
            ((i || gap_first) && !batch_gap(gentle ? RECLAIM_BG_GAP_NS : gap_ns, deadline)) ||
            !batch(&next, want, &got, gentle ? 1500000ull : pause_ns,
                   false, true, &more, deadline, false)) {
            return false;
        }
    }
    return true;
}

/* Service passes coalesce by maximum shortfall under g_busy. A pending
   request survives a busy tick and does not depend on the 512 MiB mark. */
static uint64_t g_pack_ask, g_pack_last, g_pack_asks, g_pack_stages, g_pack_bytes, g_pack_ns;

static bool g_pack_early;
static u64 g_early_last;
static uint32_t g_pack_mode;
static O2nPackPolicy g_pack_policy;

/* Keep the existing early-packing age hint for profiles that leave bursts off. */
static bool pack_early_recent(uint64_t left)
{
    return g_pack_mode == O2N_PACK_BURST_OFF && o2n_pack_burst(g_pack_early, left, g_urgent_below);
}

void o2n_reclaim_pack_setup(bool early, uint32_t burst_mode)
{
    g_pack_early = early;
    g_early_last = 0;
    g_pack_mode = burst_mode <= O2N_PACK_BURST_AUTO ? burst_mode : O2N_PACK_BURST_OFF;
    g_pack_policy = (O2nPackPolicy){0};
    g_steady_cold = 0;
    if (early) {
        O2N_INFO("memory_pack_early: below 2048 MiB, 500 ms (100 ms falling below urgent, "
                 "2 s on high-headroom refaults)");
    }
}

/* No zero-page givebacks in an early stage. Refresh the candidate list
   even before the first normal prescan. Never consume a graphics request. */
static void pack_early(uint64_t left, bool falling)
{
    static bool was_fast;
    bool fast = falling && left < g_urgent_below;
    if (!fast) {
        was_fast = false;
    }
    u64 now = armGetSystemTick();
    u64 elapsed = g_early_last ? armTicksToNs(now - g_early_last) : UINT64_MAX;
    if (!o2n_pack_scan_due(g_pack_early, left, elapsed, falling, g_urgent_below, was_fast) ||
        !g_ready || !g_o2n_commit.enabled || !g_own_on || !g_o2n_zram.map ||
        __atomic_exchange_n(&g_busy, 1, __ATOMIC_ACQUIRE)) {
        return;
    }
    bool throttle = left >= g_urgent_below &&
                    o2n_pack_throttle(&g_o2n_zram.pack_feedback, o2n_zram_seconds(), left);
    if (throttle && elapsed < 2000000000ull) {
        g_early_skips++;
        __atomic_store_n(&g_busy, 0, __ATOMIC_RELEASE);
        return;
    }
    g_zero_pressure = left < g_urgent_below;
    was_fast = fast;
    g_age_pressure = falling || g_zero_pressure;
    g_early_last = now;
    g_o2n_reclaim_step = "early packing";
    g_urgent = false;
    g_heat_safe = left >= (128ull << 20);
    g_pack_burst = pack_early_recent(left);
    g_allow_hint = false;
    g_nruns = 0;
    g_run_bytes = 0;
    g_scan.want = 0;
    g_scan_pass++;
    LowPrio lp;
    low_enter(&lp);
    g_scan_until = armGetSystemTick() + armNsToTicks(4000000);
    own_scan();
    g_scan_until = 0;
    low_leave(&lp);
    pack_stage((throttle ? 4ull : 16ull) << 20, true, true, RECLAIM_BG_PAUSE_NS,
               RECLAIM_BG_GAP_NS, false, 0);
    if (g_net > 0) {
        __atomic_add_fetch(&g_stat.bytes, g_net, __ATOMIC_RELAXED);
        o2n_commit_oom_freed(&g_o2n_commit);
    }
    g_o2n_reclaim_step = "none";
    __atomic_store_n(&g_busy, 0, __ATOMIC_RELEASE);
    progress();
}

static void pack_asked(bool falling)
{
    uint64_t now = armGetSystemTick();
    uint64_t left = free_bytes();
    if ((g_pack_last && armTicksToNs(now - g_pack_last) < o2n_pack_ask_gap_ns(left)) ||
        __atomic_exchange_n(&g_busy, 1, __ATOMIC_ACQUIRE)) {
        return;
    }
    uint64_t ask = __atomic_exchange_n(&g_pack_ask, 0, __ATOMIC_ACQ_REL);
    if (ask && g_ready && g_o2n_commit.enabled && g_own_on && g_o2n_zram.map) {
        g_o2n_reclaim_step = "graphics packing";
        left = free_bytes();
        g_zero_pressure = left < g_urgent_below;
        g_age_pressure = falling || g_zero_pressure || left < O2N_ZRAM_PRESSURE;
        g_urgent = left < O2N_ZRAM_PRESSURE;
        g_heat_safe = false; /* explicit graphics shortfall */
        g_pack_burst = o2n_pack_ask_burst(g_pack_mode, g_pack_early, left, g_urgent_below);
        g_allow_hint = false;
        g_nruns = 0;
        g_run_bytes = 0;
        g_scan.want = 0;
        g_scan_pass++;
        g_scan_until = armGetSystemTick() + armNsToTicks(4000000);
        own_scan();
        g_scan_until = 0;
        bool done = pack_stage(ask, false, false, RECLAIM_PAUSE_NS, RECLAIM_GAP_NS, false, 0);
        uint64_t got = g_net > 0 ? (uint64_t)g_net : 0;
        __atomic_add_fetch(&g_stat.bytes, got, __ATOMIC_RELAXED);
        /* All producers hold g_busy. Retry interrupted work, not an exhausted scan. */
        if (!done && got < ask && ask - got > __atomic_load_n(&g_pack_ask, __ATOMIC_RELAXED)) {
            __atomic_store_n(&g_pack_ask, ask - got, __ATOMIC_RELEASE);
        }
        if (done || got) {
            g_pack_last = now;
        }
        g_pack_stages++;
        g_pack_bytes += got;
        g_pack_ns += armTicksToNs(armGetSystemTick() - now);
        if (got) {
            o2n_commit_oom_freed(&g_o2n_commit);
        }
        g_o2n_reclaim_step = "none";
    }
    __atomic_store_n(&g_busy, 0, __ATOMIC_RELEASE);
    progress();
}

static uint64_t pass(uint64_t want, bool bg_pauses, bool failed, uint64_t deadline, bool *busy,
                     bool service, O2nBurstPlan plan, bool falling, bool proactive)
{
    if (!g_ready || !g_skip || !g_skip_words || !g_o2n_commit.enabled || !want || expired(deadline)) {
        return 0;
    }
    if (__atomic_exchange_n(&g_busy, 1, __ATOMIC_ACQUIRE)) {
        if (busy) {
            *busy = true;
        }
        return 0;
    }
    if (want > RECLAIM_MAX_PASS) {
        want = RECLAIM_MAX_PASS;
    }
    uint64_t got = 0;
    g_pass_failed = failed;
    g_proactive = proactive;
    uint64_t available = free_bytes();
    if (!bg_pauses) {
        o2n_nvn_kept_flush_ask();
        __atomic_add_fetch(&g_stat.urgent_passes, 1, __ATOMIC_RELAXED);
        if (failed) {
            __atomic_add_fetch(&g_stat.waited_passes, 1, __ATOMIC_RELAXED);
        }
    }
    g_o2n_reclaim_step = "prescan";
    g_zero_pressure = !bg_pauses || failed || service || available < (128ull << 20) ||
                      available < g_urgent_below;
    g_urgent = available < O2N_ZRAM_PRESSURE;
    g_age_pressure = falling || available < g_urgent_below || g_urgent;
    g_heat_safe = !failed && !service && available >= (128ull << 20);
    g_pack_burst = plan == O2N_BURST_FULL || pack_early_recent(available);
    bool band = plan == O2N_BURST_BAND;
    bool band_hurry = band && o2n_pack_band_hurry(available);
    g_allow_hint = !failed && available >= (96ull << 20);
    bool low_prescan = (bg_pauses && !band_hurry) ||
                       (plan != O2N_BURST_FULL && !band_hurry && g_last_cpu_got < RECLAIM_NOW_WORTH);
    bool truncated = false;
    if (deadline) {
        /* Leave time for the give-back batches within the service deadline. */
        uint64_t end = armGetSystemTick() + 19200 * 6;
        g_scan_until = end < deadline ? end : deadline;
        prescan(want);
        truncated = expired(g_scan_until);
        g_scan_until = 0;
    } else if (!service && g_o2n_zram.card && available < (96ull << 20)) {
        /* Keep the supervisor available for card completions and restore
           waiters. Give each rotating cursor its own time slice so a
           fragmented heap cannot starve the game's physical ranges. */
        LowPrio lp;
        if (band && !band_hurry) {
            low_enter(&lp);
        }
        g_scan_until = armGetSystemTick() + armNsToTicks(8000000);
        prescan_split(want + want / 4, 4000000);
        /* No service deadline here. Keep the failed-map fallback available. */
        g_scan_until = 0;
        if (band && !band_hurry) {
            low_leave(&lp);
        }
    } else if (low_prescan) {
        prescan_low(want + want / 4, bg_pauses && !band_hurry && !failed && !service);
    } else {
        prescan(want + want / 4);
    }
    g_o2n_reclaim_step = "reclaim batches";
    bool background = bg_pauses && !band_hurry;
    bool light = background && available >= O2N_RPACE_LIGHT;
    uint64_t pause_ns = light ? 1500000ull : background ? RECLAIM_BG_PAUSE_NS : RECLAIM_PAUSE_NS;
    pause_ns = o2n_reclaim_pause_budget(pause_ns, background, failed, service);
    uint64_t gap_ns = light ? 45000000ull : background ? RECLAIM_BG_GAP_NS : RECLAIM_GAP_NS;
    bool paced = o2n_reclaim_paced(failed, service, falling, available);
    if (paced) {
        o2n_reclaim_pace(&pause_ns, &gap_ns);
    }
    uint64_t slice = o2n_reclaim_slice_ns(failed, service, available);
    if (slice && !deadline) {
        deadline = armGetSystemTick() + armNsToTicks(slice);
        pause_ns = RECLAIM_BG_PAUSE_NS;
    }
    uint32_t next = 0;
    bool stopped = false;
    int more = 0;
    while (!expired(deadline) && next < g_nruns && got < want && resource_left() > RECLAIM_RESOURCE_SPARE) {
        if (oom_hurry(bg_pauses || paced) ||
            !batch(&next, want, &got, pause_ns, false, false, &more, deadline,
                   paced || (background && !failed && !service))) {
            stopped = true;
            break;
        }
        if ((!deadline || (next < g_nruns && got < want)) && !batch_gap(gap_ns, deadline)) {
            stopped = true;
            break;
        }
    }
    g_last_cpu_got = got;
    if (!service && !stopped && got < want && g_own_on && g_o2n_zram.map) {
        bool gentle = band ? !band_hurry :
                      plan != O2N_BURST_FULL && !failed && free_bytes() >= (96ull << 20);
        stopped = !pack_stage(want - got, bg_pauses || paced, gentle, pause_ns, gap_ns, next != 0, deadline);
        got = g_net < -(int64_t)got ? 0 : (uint64_t)((int64_t)got + g_net);
    }
    /* After a failed allocation, top up an uninterrupted zero-page scan.
       kept_batch still protects finalized data with observed pool reuse. */
    uint64_t kept_want = want < RECLAIM_NOW_WORTH ? want : RECLAIM_NOW_WORTH;
    if (!truncated && !expired(deadline) &&
        o2n_reclaim_kept_needed(failed, stopped, got, kept_want) && g_own_on &&
        __atomic_load_n(&g_o2n_gb_keep.n, __ATOMIC_RELAXED)) {
        uint32_t knext = 0, locked = 0;
        more = 1;
        while (more && got < kept_want && resource_left() > RECLAIM_RESOURCE_SPARE) {
            if (!batch(&knext, kept_want, &got, pause_ns, true, false, &more, deadline, false)) {
                break;
            }
            if (more == 2 && ++locked > 8) {
                break;
            }
            if (more && got < kept_want && !batch_gap(gap_ns, deadline)) {
                break;
            }
        }
    }
    if (service && got < want && g_own_on && g_o2n_zram.map) {
        if (want - got > __atomic_load_n(&g_pack_ask, __ATOMIC_RELAXED)) {
            __atomic_store_n(&g_pack_ask, want - got, __ATOMIC_RELEASE);
        }
        __atomic_add_fetch(&g_pack_asks, 1, __ATOMIC_RELAXED);
        o2n_mem_request(O2N_WAIT_GPU);
    }
    __atomic_add_fetch(&g_stat.passes, 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&g_stat.bytes, got, __ATOMIC_RELAXED);
    g_stat.last_bytes = got;
    g_proactive = false;
    g_pass_failed = false;
    if (got) {
        o2n_commit_oom_freed(&g_o2n_commit);
    }
    g_o2n_reclaim_step = "none";
    __atomic_store_n(&g_busy, 0, __ATOMIC_RELEASE);
    progress();
    return got;
}

static O2nReserve g_reserve;
static uint64_t g_reserve_base;
static uint32_t g_reserve_busy;

void o2n_reclaim_set_reserve_mib(uint32_t mib)
{
    g_reserve.target = mib <= 256 ? (uint64_t)mib << 20 : 0;
}

uint64_t o2n_reclaim_reserve_target(void)
{
    return g_reserve.target;
}

void o2n_reclaim_reserve_setup(uint64_t base)
{
    g_reserve_base = base;
}

uint64_t o2n_reclaim_reserve_bytes(void)
{
    return __atomic_load_n(&g_reserve.held, __ATOMIC_ACQUIRE);
}

/* Game threads can interrupt a supervisor or service operation. Never spin
   on a suspended owner, and never publish memory the kernel refused. */
uint64_t o2n_reclaim_release_reserve(uint64_t want)
{
    if (!o2n_reclaim_reserve_bytes() ||
        __atomic_exchange_n(&g_reserve_busy, 1, __ATOMIC_ACQUIRE)) {
        return 0;
    }
    uint64_t n = o2n_reserve_give(&g_reserve, want);
    uint64_t left = g_reserve.held - n;
    if (n && !o2n_commit_svc_unmap(g_reserve_base + left, n)) {
        o2n_reserve_publish(&g_reserve, left, armGetSystemTick() / 19200);
    } else {
        n = 0;
    }
    __atomic_store_n(&g_reserve_busy, 0, __ATOMIC_RELEASE);
    return n;
}

static uint64_t reserve_tick(bool oom, uint64_t left, uint32_t frame)
{
    if (!g_reserve_base) {
        return left;
    }
    if (o2n_reserve_urgent(oom, left)) {
        return o2n_reclaim_release_reserve(0) ? free_bytes() : left;
    }
    if (__atomic_exchange_n(&g_reserve_busy, 1, __ATOMIC_ACQUIRE)) {
        return left;
    }
    static uint64_t tried;
    uint64_t now = armGetSystemTick() / 19200;
    uint64_t n = o2n_reserve_take(&g_reserve, left, RECLAIM_BELOW, now, frame);
    if (n && (!tried || now - tried >= 1000)) {
        tried = now;
        if (!o2n_commit_svc_map(g_reserve_base + g_reserve.held, n)) {
            o2n_reserve_publish(&g_reserve, g_reserve.target, now);
            left = free_bytes();
        }
    }
    __atomic_store_n(&g_reserve_busy, 0, __ATOMIC_RELEASE);
    return left;
}

uint64_t o2n_reclaim_emergency(uint64_t want, uint64_t deadline, bool *busy)
{
    *busy = false;
    uint64_t left = free_bytes();
    uint64_t got = want ? o2n_reclaim_release_reserve(0) : 0;
    if (got < want && g_o2n_zram.map && !expired(deadline) &&
        o2n_gb_try_reclaim(&g_o2n_phys_owner)) {
        got += o2n_zram_trim_for_map(&g_o2n_zram, free_bytes(), want - got);
        o2n_phys_released();
    }
    if (got < want && left + got < (64ull << 20)) {
        got += compact(left + got, deadline);
    }
    if (got < want) {
        got += pass(want - got, false, true, deadline, busy, true, O2N_BURST_NO, false, false);
    }
    return got;
}

static O2nReclaimBurst g_burst;
static uint64_t g_burst_passes, g_burst_reclaimed, g_futile_skips;

uint64_t o2n_reclaim_burst_gpu_backing(uint64_t needed_bytes, uint64_t burst_hint_bytes,
                                       uint32_t frame_id, uint64_t deadline,
                                       bool final_retry, bool *busy)
{
    *busy = false;
    uint64_t start = armGetSystemTick();
    if ((!needed_bytes && !burst_hint_bytes) || !g_ready || !g_o2n_commit.enabled ||
        (deadline && deadline <= start)) {
        return 0;
    }
    if (__atomic_exchange_n(&g_burst_busy, 1, __ATOMIC_ACQUIRE)) {
        *busy = true;
        return 0;
    }
    uint64_t goal = o2n_reclaim_burst_goal(&g_burst, needed_bytes, burst_hint_bytes,
                                           frame_id, start / 19200, free_bytes(), final_retry);
    uint64_t got = 0;
    if (!goal) {
        __atomic_add_fetch(&g_futile_skips, 1, __ATOMIC_RELAXED);
    } else {
        uint64_t end = start + 23 * 19200;
        got = o2n_reclaim_emergency(goal, deadline && deadline < end ? deadline : end, busy);
        if (!*busy || got) {
            o2n_reclaim_burst_finish(&g_burst, got, armGetSystemTick() / 19200, free_bytes());
            __atomic_add_fetch(&g_burst_passes, 1, __ATOMIC_RELAXED);
            __atomic_add_fetch(&g_burst_reclaimed, got, __ATOMIC_RELAXED);
        }
    }
    __atomic_store_n(&g_burst_busy, 0, __ATOMIC_RELEASE);
    return got;
}

/* Background writes and a separate demand reader share one positional file.
   The physical owner serializes slot allocation, cancellation and publish.
   Keep the card metadata alive until process exit, even after stop, since
   parked game threads may still reference it. */
static struct {
    FsFileSystem *sd;
    FsFile file;
    char path[FS_MAX_PATH];
    uint64_t below;
    uint32_t mib;
    O2nCardLayout layout;
    bool warm;
    bool open, failed, audit;
} g_card;

static Thread g_reader, g_writer;
static bool g_reader_live, g_reader_stop;
static bool g_writer_live, g_writer_stop;
static bool g_card_abandoned;
static uint32_t g_writer_busy;

static void card_reader(void *arg);
#include "o2n/cardq.h"

O2nCardQ g_o2n_cardq;
static uint32_t g_card_piece;
static bool g_card_urgent;
static bool card_take_owner(const bool *stop);

static void card_signal(uint32_t *seq)
{
    svcSignalToAddress(seq, SignalType_Signal, 0, -1);
}

static void card_wait(uint32_t *seq, uint32_t value, s64 timeout)
{
    svcWaitForAddress(seq, ArbitrationType_WaitIfEqual, (s32)value, timeout);
}

static bool card_owner(void)
{
    uint64_t none = 0;
    return __atomic_compare_exchange_n(&g_o2n_phys_owner, &none, UINT64_MAX, false,
                                       __ATOMIC_ACQUIRE, __ATOMIC_RELAXED);
}

#include "card_writer.inc"

static bool card_take_owner(const bool *stop)
{
    while (stop && !__atomic_load_n(stop, __ATOMIC_ACQUIRE)) {
        if (card_owner()) {
            return true;
        }
        __atomic_add_fetch(&g_card_owner_waiters, 1, __ATOMIC_ACQ_REL);
        uint32_t seq = __atomic_load_n(&g_card_owner_seq, __ATOMIC_ACQUIRE);
        bool acquired = card_owner();
        if (!acquired) {
            /* The exception assembly can release the owner without signaling. */
            card_wait(&g_card_owner_seq, seq, CARD_OWNER_NS);
        }
        __atomic_sub_fetch(&g_card_owner_waiters, 1, __ATOMIC_RELEASE);
        if (acquired) {
            return true;
        }
    }
    return false;
}

void o2n_reclaim_card_setup(const char *dir, uint32_t mib, uint32_t below, uint32_t piece_kib,
                           uint32_t layout, bool warm)
{
    g_card_piece = piece_kib <= O2N_CARDQ_PIECE_MAX_KIB ? piece_kib << 10 : 0;
    g_card.sd = fsdevGetDeviceFileSystem("sdmc");
    g_card.mib = mib;
    g_card.below = (uint64_t)below << 20;
    g_card.layout = layout == O2N_CARD_LAYOUT_SCATTER ? O2N_CARD_LAYOUT_SCATTER : O2N_CARD_LAYOUT_LOG;
    g_card.warm = warm;
    if (!g_card.sd || !dir || strncmp(dir, "sdmc:/", 6) ||
        (unsigned)snprintf(g_card.path, sizeof(g_card.path), "%s/zram-swap.bin", dir + 5)
            >= sizeof(g_card.path)) {
        if (mib) {
            O2N_ERR("zram card: %s", g_card.sd ? "invalid game path" : "no SD filesystem");
        }
        g_card.sd = NULL;
        return;
    }
    /* A previous run may have been killed, including when now disabled. */
    fsFsDeleteFile(g_card.sd, g_card.path);
}

static bool card_wait_exit(Thread *thread, const char *name)
{
    Result rc = svcWaitSynchronizationSingle(thread->handle, 1000000000ULL);
    if (R_FAILED(rc)) {
        O2N_ERR("zram card: %s exit wait failed 0x%x; leaving swap open", name, rc);
        return false;
    }
    return true;
}

static bool card_stop_workers(void)
{
    if (__atomic_load_n(&g_card_abandoned, __ATOMIC_ACQUIRE)) {
        return false;
    }
    __atomic_store_n(&g_writer_stop, true, __ATOMIC_RELEASE);
    __atomic_store_n(&g_reader_stop, true, __ATOMIC_RELEASE);
    O2nZramCard *c = g_o2n_zram.card;
    if (c) {
        o2n_card_signal(c, &c->work_seq);
        o2n_card_signal(c, &c->result_seq);
    }
    /* The writer can wait on the reader handle during file cleanup. */
    if ((g_writer_live && !card_wait_exit(&g_writer, "writer")) ||
        (g_reader_live && !card_wait_exit(&g_reader, "reader"))) {
        __atomic_store_n(&g_card_abandoned, true, __ATOMIC_RELEASE);
        return false;
    }
    if (g_writer_live) {
        threadClose(&g_writer);
        g_writer_live = false;
    }
    if (g_reader_live) {
        threadClose(&g_reader);
        g_reader_live = false;
    }
    return true;
}

static void card_close(void)
{
    if (g_card.open) {
        fsFileClose(&g_card.file);
        g_card.open = false;
        if (g_card.sd && R_FAILED(fsFsDeleteFile(g_card.sd, g_card.path))) {
            O2N_ERR("zram card: swap cleanup failed, will retry next boot");
        }
    }
}

static void card_writer(void *arg)
{
    (void)arg;
    card_write_loop();
    if (!__atomic_load_n(&g_card_abandoned, __ATOMIC_ACQUIRE) &&
        card_wait_exit(&g_reader, "reader") &&
        !__atomic_load_n(&g_card_abandoned, __ATOMIC_ACQUIRE)) {
        card_close();
    }
}

void o2n_reclaim_card_stop(void)
{
    card_stop_workers();
}

static Result card_start_worker(Thread *thread, void (*entry)(void *), int priority)
{
    Result rc = threadCreate(thread, entry, NULL, NULL, 0x6000, priority, -2);
    if (R_SUCCEEDED(rc)) {
        rc = threadStart(thread);
        if (R_FAILED(rc)) {
            threadClose(thread);
        }
    }
    return rc;
}

uint64_t o2n_reclaim_card_space(uint64_t count)
{
    return g_card.sd && g_card.mib && g_card.mib <= 1024 ? o2n_zram_card_bytes(count) : 0;
}

void o2n_reclaim_card_start(void)
{
    O2nZram *z = &g_o2n_zram;
    if (!g_card.mib) {
        return;
    }
    uint64_t bytes = o2n_reclaim_card_space(z->count);
    if (!bytes || !g_card.sd || g_card.mib > 1024 || !z->pages || !z->map ||
        !z->count || z->count > O2N_ZRAM_MAX ||
        z->chunks || z->card || g_card.open) {
        O2N_ERR("zram card: unavailable (size %u MiB, pages %u, SD %u, zram ready %u)",
                g_card.mib, (unsigned)z->count, !!g_card.sd, !!z->map);
        g_card.failed = true;
        return;
    }
    uint64_t addr = ((uintptr_t)(z->pages + z->count) + 4095) & ~4095ull;
    const char *step = "map metadata";
    Result rc = o2n_commit_svc_map(addr, bytes);
    if (R_SUCCEEDED(rc)) {
        step = "create file";
        rc = fsFsCreateFile(g_card.sd, g_card.path, (s64)g_card.mib << 20, 0);
        if (R_SUCCEEDED(rc)) {
            step = "open file";
            rc = fsFsOpenFile(g_card.sd, g_card.path, FsOpenMode_Read | FsOpenMode_Write,
                              &g_card.file);
            if (R_SUCCEEDED(rc)) {
                O2nZramCard *c = (O2nZramCard *)(uintptr_t)addr;
                memset(c, 0, bytes);
                o2n_zram_card_init_layout(z, c, (O2nCardLink *)(c + 1), g_card.mib, g_card.layout);
                c->warm_off = !g_card.warm;
                c->read_clock = armGetSystemTick;
                c->signal = card_signal;
                g_card.audit = z->audit != NULL;
                mutexInit(&g_card_file_lock);
                g_card.open = true;
                __atomic_store_n(&g_reader_stop, false, __ATOMIC_RELEASE);
                __atomic_store_n(&g_writer_stop, false, __ATOMIC_RELEASE);
                Result tr = card_start_worker(&g_reader, card_reader, 24);
                g_reader_live = R_SUCCEEDED(tr);
                Result tw = g_reader_live ? card_start_worker(&g_writer, card_writer, 26) : tr;
                g_writer_live = g_reader_live && R_SUCCEEDED(tw);
                O2N_INFO("zram demand reader: async=%u rc=%x, writer=%u rc=%x",
                         g_reader_live, tr, g_writer_live, tw);
                if (!g_reader_live || !g_writer_live) {
                    /* No game thread is running yet. Stop either worker
                       before changing the card state or closing its file. */
                    g_card.failed = true;
                    if (card_stop_workers()) {
                        z->card = NULL;
                        Result cleanup = o2n_commit_svc_unmap(addr, bytes);
                        if (R_FAILED(cleanup)) {
                            O2N_ERR("zram card: release metadata failed 0x%x", cleanup);
                        }
                        card_close();
                    } else {
                        c->disabled = true;
                    }
                    return;
                }
                O2N_INFO("zram card: %u MiB, spill below %lu MiB or on OOM, metadata %lu KiB, "
                         "layout=%s warm=%u audit=%u",
                         g_card.mib, (unsigned long)(g_card.below >> 20),
                         (unsigned long)(bytes >> 10),
                         g_card.layout == O2N_CARD_LAYOUT_LOG ? "log" : "scatter",
                         g_card.warm, g_card.audit);
                return;
            }
            fsFsDeleteFile(g_card.sd, g_card.path);
        }
        Result cleanup = o2n_commit_svc_unmap(addr, bytes);
        if (R_FAILED(cleanup)) {
            O2N_ERR("zram card: release metadata failed 0x%x", cleanup);
        }
    }
    g_card.failed = true;
    O2N_ERR("zram card: %s failed 0x%x (%u MiB file, %lu KiB metadata)", step, rc,
            g_card.mib, (unsigned long)(bytes >> 10));
}

static void card_reader(void *arg)
{
    (void)arg;
    O2nZram *z = &g_o2n_zram;
    O2nZramCard *c = z->card;
    if (!c) {
        return;
    }
    O2nCardAhead tracker = {0};
    uint32_t ahead = 0;
    while (!__atomic_load_n(&g_reader_stop, __ATOMIC_ACQUIRE)) {
        uint32_t seq = __atomic_load_n(&c->work_seq, __ATOMIC_ACQUIRE);
        if (!ahead && !o2n_card_pending(c)) {
            if (!__atomic_load_n(&g_reader_stop, __ATOMIC_ACQUIRE)) {
                card_wait(&c->work_seq, seq, CARD_IDLE_NS);
            }
            continue;
        }
        if (!card_take_owner(&g_reader_stop)) {
            return;
        }
        O2nCardRead r;
        bool run = o2n_card_read_begin(z, &r, ahead);
        ahead = 0;
        o2n_phys_released();
        if (!run) {
            card_wait(&c->work_seq, seq, CARD_IDLE_NS);
            continue;
        }
        uint64_t start = armGetSystemTick();
        if (r.queued_at) {
            __atomic_store_n(&g_read_queue_ns, armTicksToNs(start - r.queued_at), __ATOMIC_RELEASE);
        }
        __atomic_store_n(&g_read_start, start, __ATOMIC_RELEASE);
        uint32_t behind = o2n_cardq_begin(&g_o2n_cardq, start);
        bool ok = card_read_slot(c, r.slot, c->input, r.bytes, r.crc);
        uint64_t finished = armGetSystemTick();
        o2n_cardq_end(&g_o2n_cardq, O2N_CARDQ_PACK, behind, finished - start);
        __atomic_store_n(&g_read_ns, armTicksToNs(finished - start), __ATOMIC_RELEASE);
        __atomic_store_n(&g_read_start, 0, __ATOMIC_RELEASE);
        if (!card_take_owner(&g_reader_stop)) {
            return;
        }
        bool completed = o2n_card_read_finish(z, &r, ok);
        if (completed && r.demand && ok) {
            ahead = o2n_card_ahead_next(&tracker, r.id, z->count, o2n_card_pending(c),
                                        free_bytes());
        }
        o2n_phys_released();
        if (completed) {
            o2n_card_result(c);
        }
        __atomic_store_n(&g_read_publish_ns, armTicksToNs(armGetSystemTick() - finished),
                         __ATOMIC_RELEASE);
        __atomic_add_fetch(&g_read_done, 1, __ATOMIC_RELEASE);
    }
}

#define RECLAIM_OOM_EMPTY_GAP_NS 100000000ull
#define RECLAIM_OOM_GAP_NS 20000000ull
#define PACK_HURRY (96ull << 20)
#define PACK_BURST_BELOW (256ull << 20)
#define PACK_BURST_TO (384ull << 20)
#define PACK_FALL_SAMPLES 20u
#define PACK_FALL_SAMPLE_NS 100000000ull
#define PACK_FALL_DROP (128ull << 20)

static u64 g_oom_pass_at;
static uint64_t g_oom_pass_got;
static uint64_t g_heap_only_passes, g_restore_short_polls, g_heap_pressure_bytes;
static u64 g_pack_oom_at;
static struct {
    u64 at;
    uint64_t left;
} g_pack_free[PACK_FALL_SAMPLES];
static unsigned g_pack_free_next;

static bool pack_falling(u64 now, uint64_t left)
{
    bool fall = false;
    for (unsigned i = 0; i < PACK_FALL_SAMPLES; i++) {
        if (g_pack_free[i].at &&
            armTicksToNs(now - g_pack_free[i].at) <= PACK_FALL_SAMPLES * PACK_FALL_SAMPLE_NS &&
            g_pack_free[i].left > left && g_pack_free[i].left - left >= PACK_FALL_DROP) {
            fall = true;
            break;
        }
    }
    unsigned last = (g_pack_free_next + PACK_FALL_SAMPLES - 1) % PACK_FALL_SAMPLES;
    if (!g_pack_free[last].at || armTicksToNs(now - g_pack_free[last].at) >= PACK_FALL_SAMPLE_NS) {
        g_pack_free[g_pack_free_next].at = now;
        g_pack_free[g_pack_free_next].left = left;
        g_pack_free_next = (g_pack_free_next + 1) % PACK_FALL_SAMPLES;
    }
    return fall;
}

static void pack_policy_tick(u64 now, uint64_t left, bool oom, bool fall, bool recent)
{
    static u64 from;
    static uint64_t prev_packs, prev_young, prev_read_ticks;
    uint64_t elapsed = from ? armTicksToNs(now - from) : 0;
    if (!g_o2n_zram.map || (from && elapsed < O2N_PACK_POLICY_WINDOW_NS) || !card_owner()) {
        return;
    }
    /* Saves and refaults also change in the fault path under the physical owner. */
    uint64_t packs = g_o2n_zram.heat_stats.cold_saves;
    uint64_t young = g_o2n_zram.fast_refaults_30s;
    uint64_t read_ticks = __atomic_load_n(&g_o2n_cardq.read_ticks[O2N_CARDQ_PACK], __ATOMIC_RELAXED);
    o2n_phys_released();
    if (from) {
        const O2nChurnSample sample = {
            .packs = packs - prev_packs,
            .young = young - prev_young,
            .card_ns = armTicksToNs(read_ticks - prev_read_ticks),
            .window_ns = elapsed,
        };
        o2n_pack_policy_window(&g_pack_policy, &sample);
        g_steady_cold = o2n_pack_calm_cold(g_pack_mode, &g_pack_policy, 0);
        static const char *const modes[] = {"off", "on", "urgent", "auto"};
        static const char *const plans[] = {"none", "full", "band", "held", "urgent-only"};
        O2nBurstPlan plan = left < PACK_BURST_BELOW ?
                           o2n_pack_burst_plan(g_pack_mode, &g_pack_policy, oom, fall,
                                               left < PACK_HURRY, recent) : O2N_BURST_NO;
        O2N_INFO("memory packing policy: %s %s, plan=%s, packs=%lu young=%lu churn=%u%%, "
                 "SD reads=%lu ms (%u%%), cold floor=%u s",
                 modes[g_pack_mode], g_pack_policy.thrash ? "thrash" : "calm", plans[plan],
                 (unsigned long)sample.packs, (unsigned long)sample.young, g_pack_policy.churn_pct,
                 (unsigned long)(sample.card_ns / 1000000), g_pack_policy.card_pct, g_steady_cold);
    }
    prev_packs = packs;
    prev_young = young;
    prev_read_ticks = read_ticks;
    from = now;
}

bool o2n_reclaim_oom_ready(void)
{
    if (!g_oom_pass_at) {
        return true;
    }
    uint64_t since = armTicksToNs(armGetSystemTick() - g_oom_pass_at);
    return since >= (g_oom_pass_got ? RECLAIM_OOM_GAP_NS : RECLAIM_OOM_EMPTY_GAP_NS);
}

void o2n_reclaim_tick(void)
{
    u64 t = armGetSystemTick();
    if (!g_heap_sampled || armTicksToNs(t - g_heap_sampled) >= HEAP_SAMPLE_NS) {
        g_heap_sampled = t;
        struct mallinfo mi = mallinfo();
        if ((uint64_t)mi.arena > g_heap_most) {
            g_heap_most = (uint64_t)mi.arena;
        }
    }
    uint64_t left = free_bytes();
    uint32_t frame = __atomic_load_n(&g_o2n_gfx.frames, __ATOMIC_RELAXED);
    if (left < g_low_win) {
        g_low_win = left;
        g_low_win_frame = frame;
    }
    if (left < g_low_run) {
        __atomic_store_n(&g_low_run, left, __ATOMIC_RELAXED);
        g_low_run_frame = frame;
    }
    /* The normal 512 MiB background mark stays in force. Below 64 MiB
       accelerate even low-yield passes until we have recovered to 96 MiB. */
    if (left < (64ull << 20)) {
        g_pressure = true;
    } else if (left >= (96ull << 20)) {
        g_pressure = false;
    }
    uint32_t requests = o2n_wait_take(&g_o2n_commit.oom_want);
    bool oom = (requests & O2N_WAIT_PRESSURE) != 0;
    if (oom) {
        g_pack_oom_at = t;
    }
    bool recent = g_pack_oom_at &&
                  armTicksToNs(t - g_pack_oom_at) < O2N_PACK_OOM_RECENT_S * 1000000000ull;
    bool fall = pack_falling(t, left);
    pack_policy_tick(t, left, oom, fall, recent);
    uint64_t card_fast_below = g_pack_mode == O2N_PACK_BURST_AUTO ? PACK_HURRY :
                               (g_pack_early ? 384ull : 128ull) << 20;
    bool fast = o2n_pack_card_fast(g_pack_mode, fall, left < card_fast_below, recent);
    uint64_t map_hint = __atomic_load_n(&g_pool_hint, __ATOMIC_ACQUIRE);
    bool map_pressure = map_hint && !o2n_gb_phys_fits(left, map_hint);
    bool demand = card_tick(oom, left, fast || map_pressure, map_pressure);
    if (o2n_wait_yield_to_card(requests, demand)) {
        return;
    }
    if (oom && o2n_commit_oom_wake() && !o2n_reclaim_oom_ready()) {
        if (o2n_pack_ask_ready(__atomic_load_n(&g_pack_ask, __ATOMIC_ACQUIRE), demand)) {
            pack_asked(fall);
        }
        o2n_wait_post(&g_o2n_commit.oom_want, o2n_wait_repost_pressure(requests));
        return;
    }
    /* Give a restore waiter a chance to acquire pause before background work. */
    if (!oom && !g_pressure && left >= g_urgent_below &&
        (requests || o2n_restore_lock_wanted())) {
        return;
    }
    left = reserve_tick(oom, left, frame);
    /* Do not queue behind faults or card reads. Recheck headroom while
       owning the physical mappings, then release after at most one map. */
    static u64 last_prime;
    if (g_ready && g_own_on && g_pack_early && g_o2n_zram.map && !oom && !demand &&
        (!last_prime || armTicksToNs(t - last_prime) >= 100000000ull) &&
        !requests && !map_hint && !recent && !g_pressure && left >= (64ull << 20) &&
        !o2n_restore_lock_wanted() && card_owner()) {
        last_prime = t;
        if (o2n_zram_prime(&g_o2n_zram, free_bytes())) {
            left = free_bytes();
        }
        o2n_phys_released();
    }
    uint64_t compact_got = left < (160ull << 20) ? compact(left, 0) : 0;
    left += compact_got;
    O2nBurstPlan plan = o2n_pack_burst_plan(g_pack_mode, &g_pack_policy, oom, fall,
                                           left < PACK_HURRY, recent);
    if (!g_own_on || !g_o2n_zram.map || left >= PACK_BURST_BELOW) {
        plan = O2N_BURST_NO;
    }
    bool burst = plan == O2N_BURST_FULL || plan == O2N_BURST_BAND;
    /* Keep a pending large hint until a pass is actually due. A sustained
       fall must not starve the normal early packer between passes. */
    bool ahead = !requests && g_ready && g_own_on && g_o2n_zram.map && !demand &&
                 left >= RECLAIM_URGENT &&
                 (!g_last_pass || armTicksToNs(t - g_last_pass) >= RECLAIM_NOW_EVERY_NS) &&
                 !o2n_restore_lock_wanted() &&
                 o2n_gpu_lookahead(&g_gpu_demand, armGetSystemTick(), g_pack_early,
                                   g_urgent_below, left, fall, map_hint);
    if (o2n_pack_ask_ready(__atomic_load_n(&g_pack_ask, __ATOMIC_ACQUIRE), demand)) {
        ahead = false;
        pack_asked(fall);
        left = free_bytes();
        if (left >= PACK_BURST_BELOW || (plan == O2N_BURST_BAND && left >= O2N_PACK_BAND_TO)) {
            plan = O2N_BURST_NO;
            burst = false;
        }
    } else if (!oom && !burst && !ahead && g_pack_early && left >= RECLAIM_URGENT) {
        pack_early(left, fall);
    }
    uint64_t heap_got = 0;
    if (g_ready && o2n_lzram_requested() &&
        __atomic_load_n(&g_o2n_commit.limit, __ATOMIC_ACQUIRE) &&
        !__atomic_exchange_n(&g_busy, 1, __ATOMIC_ACQUIRE)) {
        g_pass_failed = oom;
        bool enabled = g_pack_early && g_pack_mode == O2N_PACK_BURST_AUTO;
        bool busy = demand || requests || o2n_restore_lock_wanted();
        bool runway = o2n_heap_runway(enabled, g_urgent_below, left, busy || g_pressure);
        bool topup = o2n_heap_topup(enabled, g_pressure, busy, left);
        bool early = plan == O2N_BURST_FULL || o2n_pack_burst(g_pack_early, left, g_urgent_below);
        heap_got = o2n_lzram_tick(left, oom, early, runway, topup);
        g_pass_failed = false;
        __atomic_store_n(&g_busy, 0, __ATOMIC_RELEASE);
    }
    if (!oom && (!g_ready || (!ahead && left >= RECLAIM_BELOW))) {
        return;
    }
    u64 now = armGetSystemTick();
    /* Under RECLAIM_URGENT the 2 s spacing let a save's buffers take the
       rest before the next pass: then every RECLAIM_NOW_EVERY_NS, but only
       while passes give back RECLAIM_NOW_WORTH or more. */
    uint64_t every = left < RECLAIM_URGENT && g_last_got >= RECLAIM_NOW_WORTH
                         ? RECLAIM_NOW_EVERY_NS
                         : RECLAIM_EVERY_NS;
    /* Revisit sampled pages before a texture burst can consume the
       remaining headroom, even when the last zero scan yielded little. */
    if (g_own_on && g_o2n_zram.map &&
        (left < (192ull << 20) || burst || pack_early_recent(left))) {
        every = RECLAIM_NOW_EVERY_NS;
    }
    uint64_t hint = __atomic_exchange_n(&g_pool_hint, 0, __ATOMIC_ACQUIRE);
    if (now >= g_pool_until) {
        g_pool_margin = 0;
    }
    if (hint) {
        g_pool_until = now + armNsToTicks(500000000ull);
        if (hint > g_pool_margin) {
            g_pool_margin = hint;
        }
    }
    bool forecast = g_pool_margin && left < RECLAIM_URGENT + g_pool_margin;
    if ((forecast || ahead) && every > RECLAIM_NOW_EVERY_NS) {
        every = RECLAIM_NOW_EVERY_NS;
    }
    if (fall && left < g_urgent_below && g_own_on && g_o2n_zram.map) {
        every = 100000000ull;
    }
    if (g_pressure) {
        every = (left < (40ull << 20) ? 50ull : 100ull) * 1000000;
    }
    if (!oom && g_last_pass && armTicksToNs(now - g_last_pass) < every) {
        return;
    }
    g_last_pass = now;
    if (oom) {
        g_stat.oom_passes++;
    }
    uint64_t want = left < RECLAIM_BELOW ? RECLAIM_BELOW - left : 0;
    want += oom ? RECLAIM_OOM_WANT : (64ull << 20);
    if (g_pressure && !oom && left < PACK_HURRY) {
        want = (96ull << 20) - left;
    }
    if (burst && !oom) {
        want = (plan == O2N_BURST_BAND ? O2N_PACK_BAND_TO : PACK_BURST_TO) - left;
    }
    uint64_t passes0 = __atomic_load_n(&g_stat.passes, __ATOMIC_RELAXED);
    uint64_t refused0 = __atomic_load_n(&g_stat.refused, __ATOMIC_RELAXED);
    uint32_t rc0 = __atomic_exchange_n(&g_stat.last_rc, 0, __ATOMIC_RELAXED);
    /* Ring the graphics service before any batch pauses the game threads.
       Waiting for a GPU fence must also happen outside those pauses. */
    uint64_t gpu_before = 0, gpu_total = 0, ticket = 0;
    g_pool_passes += forecast;
    if (oom || forecast || left < RECLAIM_URGENT) {
        ticket = o2n_nvn_range_reclaim_request(oom, &gpu_before);
    }
    bool proactive = ahead && !burst && left >= RECLAIM_URGENT;
    if (proactive) {
        want = 32ull << 20;
    }
    bool background = !oom && (proactive || plan == O2N_BURST_BAND ||
                               (!burst && left >= g_urgent_below));
    uint64_t cpu_got = pass(want, background, oom, 0, NULL, false, plan, fall, proactive);
    if (proactive) {
        g_ahead_runs++;
        g_ahead_bytes += cpu_got;
        g_ahead_ticks += armGetSystemTick() - now;
    }
    bool gpu_done = !ticket || o2n_nvn_range_reclaim_done(ticket, &gpu_total);
    if (oom && cpu_got < RECLAIM_NOW_WORTH && !gpu_done) {
        /* At the fault reserve, let the supervisor service the next restore
           pressure pass while the graphics thread works on its ticket. */
        bool spill_active = __atomic_load_n(&g_writer_busy, __ATOMIC_ACQUIRE);
        bool short_poll = (spill_active && left <= O2N_GB_FAULT_RESERVE) ||
                          (g_pack_early && g_pack_mode == O2N_PACK_BURST_AUTO &&
                          o2n_restore_short_poll(requests, left <= O2N_GB_FAULT_RESERVE,
                                                 cpu_got + compact_got, heap_got));
        g_restore_short_polls += short_poll;
        uint64_t budget = short_poll ? RECLAIM_GPU_POLL_NS : RECLAIM_GPU_WAIT_NS;
        uint64_t start = armGetSystemTick();
        while (!gpu_done && !o2n_gfx_stuck() &&
               armTicksToNs(armGetSystemTick() - start) < budget) {
            svcSleepThread(RECLAIM_GPU_POLL_NS);
            gpu_done = o2n_nvn_range_reclaim_done(ticket, &gpu_total);
        }
    }
    uint64_t gpu_got = ticket ? gpu_total - gpu_before : 0;
    uint64_t got = cpu_got + gpu_got;
    bool cut = __atomic_load_n(&g_stat.last_rc, __ATOMIC_RELAXED) != 0;
    if (!cut && rc0) {
        uint32_t empty = 0;
        __atomic_compare_exchange_n(&g_stat.last_rc, &empty, rc0, false,
                                    __ATOMIC_RELAXED, __ATOMIC_RELAXED);
    }
    if (oom) {
        /* Published heap savings already exclude compressed storage. */
        g_heap_only_passes += !got && heap_got;
        g_heap_pressure_bytes += heap_got;
        g_oom_pass_got = got + heap_got + compact_got;
        g_oom_pass_at = armGetSystemTick();
    }
    if (gpu_got) {
        o2n_commit_oom_freed(&g_o2n_commit);
    }
    g_last_got = got;
    uint32_t why = __atomic_load_n(&g_stat.refused, __ATOMIC_RELAXED) != refused0 ? o2n_gate_inflight_why() & ~g_refused_told : 0;
    g_refused_told |= why;
    if (why & O2N_GATE_REFUSED_NO_SLOT) {
        O2N_INFO("memory reclaim: pass refused: a game thread was in the gate without an "
                 "in-flight slot (all %u taken)",
                 O2N_GATE_MAX_THREADS);
    }
    if (why & O2N_GATE_REFUSED_THREADS) {
        O2N_ERR("memory reclaim: pass refused: the game has a thread the runtime's list of %u "
                "could not hold; no pass runs from here on",
                O2N_GATE_MAX_THREADS);
    }
    if (why & O2N_GATE_REFUSED_IPC) {
        O2N_INFO("memory reclaim: pass refused: a game thread's IPC message in flight could not "
                 "be read");
    }
    if (oom) {
        /* New requests posted during this pass belong to the next exchange. */
        /* Nothing to give back: a pass that ran whole, or none possible. A
           pass refused or cut short by a thread it could not pause says
           nothing. */
        bool ran = __atomic_load_n(&g_stat.passes, __ATOMIC_RELAXED) != passes0 && __atomic_load_n(&g_stat.refused, __ATOMIC_RELAXED) == refused0 && !cut;
        if (!g_oom_pass_got && (gpu_done || o2n_gfx_stuck()) &&
            (ran || !g_ready || !g_o2n_commit.enabled)) {
            __atomic_add_fetch(&g_o2n_commit.oom_empty, 1, __ATOMIC_RELEASE);
        }
    }
    uint64_t passes = __atomic_load_n(&g_stat.passes, __ATOMIC_RELAXED);
    if (got < (1ull << 20) && (passes & (passes - 1))) {
        return; /* little to say: logged at passes 1, 2, 4, 8, ... */
    }
    O2N_INFO("memory reclaim: %lu MiB free, %lu MiB from CPU reclaim and %lu MiB from GPU blocks "
             "(%lu zero-page runs so far: %lu "
             "kept by the kernel, %lu written meanwhile, %lu failed, %lu named by SVCs; %lu "
             "passes refused); longest pause %lu us",
             (unsigned long)(left >> 20), (unsigned long)(cpu_got >> 20),
             (unsigned long)(gpu_got >> 20), (unsigned long)g_stat.runs,
             (unsigned long)g_stat.busy, (unsigned long)g_stat.not_zero,
             (unsigned long)g_stat.failed, (unsigned long)g_stat.skipped,
             (unsigned long)__atomic_load_n(&g_stat.refused, __ATOMIC_RELAXED), (unsigned long)(g_stat.pause_ns_max / 1000));
    log_scan();
    uint32_t last_rc = __atomic_exchange_n(&g_stat.last_rc, 0, __ATOMIC_RELAXED);
    if (last_rc) {
        O2N_INFO("memory reclaim: a game thread could not be paused (0x%x); that pass stopped",
                 last_rc);
    }
}

uint64_t o2n_reclaim_bytes(void)
{
    return __atomic_load_n(&g_stat.bytes, __ATOMIC_RELAXED);
}

uint64_t o2n_reclaim_pause_ns(void)
{
    return __atomic_load_n(&g_stat.pause_ns_total, __ATOMIC_RELAXED);
}

uint64_t o2n_reclaim_pauses(void)
{
    return __atomic_load_n(&g_stat.pauses, __ATOMIC_RELAXED);
}

bool o2n_reclaim_ran_short(void)
{
    return __atomic_load_n(&g_low_run, __ATOMIC_RELAXED) < RECLAIM_BELOW;
}

uint64_t o2n_reclaim_now(uint64_t want, bool failed)
{
    uint64_t released = 0;
    if (want && o2n_reclaim_reserve_bytes() && (failed || o2n_reserve_urgent(false, free_bytes()))) {
        released = o2n_reclaim_release_reserve(want);
    }
    if (!g_ready || released >= want) {
        return released;
    }
    u64 now = armGetSystemTick();
    if (g_last_now && armTicksToNs(now - g_last_now) < RECLAIM_NOW_EVERY_NS) {
        return released;
    }
    g_last_now = now;
    return released + pass(want - released, false, failed, 0, NULL, true, O2N_BURST_NO, false, false);
}

/* The largest block one allocation gets, to 64 KiB, below hi. */
static uint64_t largest_block(uint64_t hi)
{
    uint64_t lo = 0;
    while (hi - lo > (64u << 10)) {
        uint64_t mid = ((lo + hi) / 2) & ~(uint64_t)0xFFFF;
        if (mid <= lo) {
            break;
        }
        void *p = malloc(mid);
        if (p) {
            free(p);
            lo = mid;
        } else {
            hi = mid;
        }
    }
    return lo;
}

void o2n_heap_text(char *buf, size_t cap, bool largest)
{
    struct mallinfo mi = mallinfo();
    uint64_t arena = (uint64_t)mi.arena, inside = (uint64_t)mi.fordblks;
    int n = snprintf(buf, cap, "%lu of %lu KiB taken, %lu in use, %lu free in it",
                     (unsigned long)(arena >> 10), (unsigned long)(O2N_LAUNCHER_HEAP >> 10),
                     (unsigned long)((uint64_t)mi.uordblks >> 10),
                     (unsigned long)(inside >> 10));
    if (largest && n > 0 && (size_t)n < cap) {
        uint64_t left = arena < O2N_LAUNCHER_HEAP ? O2N_LAUNCHER_HEAP - arena : 0;
        snprintf(buf + n, cap - (size_t)n, ", largest block %lu KiB",
                 (unsigned long)(largest_block(left + inside + (64u << 10)) >> 10));
    }
}

bool o2n_heap_room(uint64_t a, uint64_t b, uint64_t margin)
{
    void *pa = a ? memalign(0x1000, a) : NULL;
    void *pb = b && (pa || !a) ? memalign(0x1000, b) : NULL;
    void *pm = margin && (pa || !a) && (pb || !b) ? malloc(margin) : NULL;
    bool ok = (pa || !a) && (pb || !b) && (pm || !margin);
    free(pm);
    free(pb);
    free(pa);
    return ok;
}

/* Kept in runtime memory, never in the reclaimable game alias. */
static O2nZramAudit g_audit;

void o2n_reclaim_audit_enable(bool enabled, bool hold)
{
    g_o2n_zram.audit = enabled && g_o2n_zram.map ? &g_audit : NULL;
    if (g_o2n_zram.audit) {
        g_audit.hold = hold;
        O2N_INFO("zram audit: physical 64 KiB, save/decode/copy/before-resume checks enabled, hold=%u",
                 (unsigned)hold);
    }
}

void o2n_reclaim_log_status(bool final)
{
    o2n_lzram_log_status(final);
    char wait_line[512];
    o2n_mem_wait_brief(wait_line, sizeof(wait_line));
    O2N_INFO_LONG("memory waits: %s", wait_line);
    O2N_INFO("restore pressure: heap_only_passes=%lu heap_KiB=%lu short_gpu_polls=%lu",
             (unsigned long)g_heap_only_passes, (unsigned long)(g_heap_pressure_bytes >> 10),
             (unsigned long)g_restore_short_polls);
    O2N_INFO("GPU forecast: passes=%lu ahead_attempts=%lu cpu_KiB=%lu elapsed_ms=%lu "
             "pressure_requests_serviced=%lu", (unsigned long)g_pool_passes,
             (unsigned long)g_ahead_runs, (unsigned long)(g_ahead_bytes >> 10),
             (unsigned long)(armTicksToNs(g_ahead_ticks) / 1000000),
             (unsigned long)g_stat.oom_passes);
    O2nZram *z = &g_o2n_zram;
    uint64_t peers = __atomic_load_n(&z->wait_peer_pause, __ATOMIC_ACQUIRE);
    char detail[48] = "";
    if (peers) {
        uint64_t pair = __atomic_load_n(&z->last_peer, __ATOMIC_ACQUIRE);
        snprintf(detail, sizeof(detail), " peer=0x%x rc=0x%x", (unsigned)(pair >> 32), (unsigned)pair);
    }
    O2N_INFO_LONG("memory fault retries: map_limit=%lu card_pending=%lu busy=%lu aside_exhausted=%lu "
                  "pause_lock=%lu peer_pause=%lu phys_owner=%lu%s",
                  (unsigned long)__atomic_load_n(&z->wait_memory, __ATOMIC_RELAXED),
                  (unsigned long)__atomic_load_n(&z->wait_card, __ATOMIC_RELAXED),
                  (unsigned long)__atomic_load_n(&z->wait_busy, __ATOMIC_RELAXED),
                  (unsigned long)__atomic_load_n(&z->wait_exhausted, __ATOMIC_RELAXED),
                  (unsigned long)__atomic_load_n(&z->wait_pause_lock, __ATOMIC_RELAXED),
                  (unsigned long)peers,
                  (unsigned long)__atomic_load_n(&z->wait_phys_owner, __ATOMIC_RELAXED), detail);
    uint64_t asks = __atomic_load_n(&g_pack_asks, __ATOMIC_RELAXED);
    if (asks) {
        O2N_INFO("memory zram: %lu graphics requests, %lu supervisor stages, %lu MiB in %lu ms",
                 (unsigned long)asks, (unsigned long)g_pack_stages,
                 (unsigned long)(g_pack_bytes >> 20), (unsigned long)(g_pack_ns / 1000000ull));
    }
    O2nZramCard *c = g_o2n_zram.card;
    if (c || g_card.failed) {
        O2N_INFO("zram card: spilled_chunks=%lu, staged_back=%lu, card_bytes=%lu, card_io_errors=%lu, "
                 "flushes=%lu, flush_errors=%lu, freed_KiB=%lu, raw_spilled=%lu",
                 (unsigned long)(c ? __atomic_load_n(&c->spilled_chunks, __ATOMIC_RELAXED) : 0),
                 (unsigned long)(c ? __atomic_load_n(&c->staged_back, __ATOMIC_RELAXED) : 0),
                 (unsigned long)(c ? __atomic_load_n(&c->card_bytes, __ATOMIC_RELAXED) : 0),
                 (unsigned long)(c ? __atomic_load_n(&c->card_io_errors, __ATOMIC_RELAXED) : 1),
                 (unsigned long)__atomic_load_n(&g_card_flushes, __ATOMIC_RELAXED),
                 (unsigned long)__atomic_load_n(&g_card_flush_errors, __ATOMIC_RELAXED),
                 (unsigned long)(__atomic_load_n(&g_card_freed, __ATOMIC_RELAXED) >> 10),
                 (unsigned long)(c ? __atomic_load_n(&c->raw_spilled, __ATOMIC_RELAXED) : 0));
    }
    if (g_reserve.target) {
        O2N_INFO("memory reserve: held %lu/%lu MiB, acquisitions %u, releases %u",
                 (unsigned long)(o2n_reclaim_reserve_bytes() >> 20),
                 (unsigned long)(g_reserve.target >> 20),
                 __atomic_load_n(&g_reserve.acquisitions, __ATOMIC_RELAXED),
                 __atomic_load_n(&g_reserve.releases, __ATOMIC_RELAXED));
    }
    O2N_INFO("memory reclaim: zero_budget_reductions %lu, early_pack_skips %lu",
             (unsigned long)g_zero_feedback.reduced, (unsigned long)g_early_skips);
    O2N_INFO("memory reclaim: pause budget yields %lu, prescan budget yields %lu (regular slice %lu us)",
             (unsigned long)g_stat.pause_budget_yields,
             (unsigned long)g_stat.prescan_budget_yields,
             (unsigned long)(O2N_RECLAIM_BG_PAUSE_NS / 1000));
    O2N_INFO("memory reclaim: zero_region_skips %lu, zero_cool_skips %lu",
             (unsigned long)g_zero_region_skips, (unsigned long)g_zero_cool_skips);
    O2N_INFO("memory reclaim: burst_passes %lu, burst_reclaimed %lu bytes, futile_skips %lu",
             (unsigned long)__atomic_load_n(&g_burst_passes, __ATOMIC_RELAXED),
             (unsigned long)__atomic_load_n(&g_burst_reclaimed, __ATOMIC_RELAXED),
             (unsigned long)__atomic_load_n(&g_futile_skips, __ATOMIC_RELAXED));
    uint64_t none = 0;
    if (z->map && __atomic_compare_exchange_n(&g_o2n_phys_owner, &none, UINT64_MAX, false,
                                              __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
        uint64_t n = z->chunks, bytes = z->payload, slabs = z->slabs, faults = z->faults;
        O2nZramStats stats = o2n_zram_stats(z);
        uint64_t repeats = z->repeats, hits = z->cooldown_hits, compacted = z->compacted_slabs;
        uint64_t moved = z->moved_chunks, reclaimed = z->compacted_bytes;
        unsigned spares = z->spares;
        uint64_t denied = z->slab_denied, errors = z->slab_errors, stores = z->store_failures;
        uint64_t age = z->age_skips, fast5 = z->fast_refaults_5s, fast30 = z->fast_refaults_30s;
        uint64_t skips = z->skips, races = z->races, failures = z->failures;
        uint64_t samples[O2N_HEAT_COUNT];
        memcpy(samples, z->heat_stats.samples, sizeof(samples));
        uint64_t merged = c ? c->merged : 0, pre = c ? c->prefetched : 0;
        uint64_t hit = c ? c->hits : 0, rejected = c ? c->rejected : 0, full = c ? c->full : 0;
        uint64_t changed = z->heat_stats.changed, back = z->heat_stats.card_back;
        uint64_t deferred = z->heat_stats.card_deferred, saves = z->heat_stats.cold_saves;
        uint64_t packed = z->heat_stats.cold_bytes;
        uint64_t delayed = z->heat_stats.protected_samples;
        bool protect = z->heat_stats.protect;
        O2nZramAudit *audit = z->audit;
        uint64_t watched = audit ? audit->serial : 0;
        uint64_t held = audit ? audit->held : 0;
        uint64_t checks = audit ? audit->count : 0;
        uint64_t mismatches = audit ? audit->mismatches : 0;
        uint64_t incomplete = audit ? audit->incomplete : 0;
        uint64_t map_errors = audit ? audit->maps_failed : 0;
        O2nZramCheck bad = mismatches ? audit->first_bad : (O2nZramCheck){0};
        o2n_phys_released();
        if (audit) {
            O2N_INFO("zram audit: attempts=%lu incomplete=%lu map_failed=%lu mismatch=%lu "
                     "first_records=%lu hold_skips=%lu",
                     (unsigned long)checks, (unsigned long)incomplete, (unsigned long)map_errors,
                     (unsigned long)mismatches, (unsigned long)watched, (unsigned long)held);
            static bool reported;
            if (mismatches && (final || !reported)) {
                reported = true;
                O2N_ERR("zram first mismatch: block=%lx seq=%u/%u stage=%s full=%u rc=%x "
                        "before=%lx decoded=%lx copy=%lx resume=%lx",
                        (unsigned long)bad.addr, bad.save_id, bad.restore_id, o2n_zram_stage(bad.stage),
                        (unsigned)bad.full, bad.rc, (unsigned long)bad.before, (unsigned long)bad.decoded,
                        (unsigned long)bad.copied, (unsigned long)bad.resume);
            }
        }
        O2N_INFO("refault guard: active=%u delayed=%lu", protect, (unsigned long)delayed);
        O2N_INFO("card demand: merged=%lu full=%lu ahead=%lu hits=%lu rejected=%lu",
                 (unsigned long)merged, (unsigned long)full, (unsigned long)pre,
                 (unsigned long)hit, (unsigned long)rejected);
        O2N_INFO_LONG("zram samples: hot=%lu warm=%lu cold=%lu frozen=%lu pinned=%lu changed=%lu "
                      "card_back=%lu spill_deferred=%lu saved_chunks=%lu payload_KiB=%lu free_MiB=%lu",
                      (unsigned long)samples[0], (unsigned long)samples[1], (unsigned long)samples[2],
                      (unsigned long)samples[3], (unsigned long)samples[4], (unsigned long)changed,
                      (unsigned long)back, (unsigned long)deferred, (unsigned long)saves,
                      (unsigned long)(packed >> 10), (unsigned long)(free_bytes() >> 20));
        O2N_INFO("memory zram: age_skips %lu, fast_refaults_5s %lu, fast_refaults_30s %lu",
                 (unsigned long)age, (unsigned long)fast5, (unsigned long)fast30);
        O2N_INFO("memory zram: failed stores %lu", (unsigned long)stores);
        O2N_INFO("memory zram: spare slabs %u, guard denials %lu, slab SVC errors %lu",
                 spares, (unsigned long)denied, (unsigned long)errors);
        O2N_INFO("memory zram: repeat rejects %lu, cooldown hits %lu, used_slots %lu, "
                 "allocated_bytes %lu, align_waste %lu, hole_bytes %lu, sparse <25%% %u <50%% %u",
                 (unsigned long)repeats, (unsigned long)hits, (unsigned long)stats.used_slots,
                 (unsigned long)stats.allocated, (unsigned long)stats.align_waste,
                 (unsigned long)stats.holes, stats.sparse25, stats.sparse50);
        O2N_INFO("memory zram: compacted_slabs %lu, moved_chunks %lu, compacted_reclaimed_bytes %lu",
                 (unsigned long)compacted, (unsigned long)moved, (unsigned long)reclaimed);
        O2N_INFO("memory zram: stored %lu chunks (%lu MiB -> %lu MiB, net saved %ld MiB), "
                 "faults %lu, incompressible skips %lu, write-race aborts %lu, slabs %lu MiB, "
                 "failures %lu", (unsigned long)n, (unsigned long)(n >> 4),
                 (unsigned long)(bytes >> 20), (long)(((int64_t)n * 65536 - (int64_t)slabs) >> 20),
                 (unsigned long)faults, (unsigned long)skips, (unsigned long)races,
                 (unsigned long)(slabs >> 20), (unsigned long)failures);
    }
    if (g_low_win != UINT64_MAX && (g_low_win < RECLAIM_BELOW || final)) {
        O2N_INFO("memory: least free %lu MiB since the last status line (at %u frames "
                 "presented); least in the run %lu MiB (at %u frames)",
                 (unsigned long)(g_low_win >> 20), g_low_win_frame,
                 (unsigned long)(g_low_run >> 20), g_low_run_frame);
    }
    g_low_win = UINT64_MAX;
    if (g_heap_most > g_heap_logged || final) {
        g_heap_logged = g_heap_most;
        O2N_INFO("memory: the runtime heap had at most %lu KiB taken (of %lu MiB)",
                 (unsigned long)(g_heap_most >> 10), (unsigned long)(O2N_LAUNCHER_HEAP >> 20));
    }
    if (!g_ready || !__atomic_load_n(&g_stat.passes, __ATOMIC_RELAXED)) {
        return;
    }
    O2N_INFO("memory reclaim: %lu MiB given back in %lu passes (%lu pauses, longest %lu us; %lu "
             "for memory pressure); %lu MiB free, system resource %lu KiB left%s",
             (unsigned long)(o2n_reclaim_bytes() >> 20), (unsigned long)__atomic_load_n(&g_stat.passes, __ATOMIC_RELAXED),
             (unsigned long)g_stat.pauses, (unsigned long)(g_stat.pause_ns_max / 1000),
             (unsigned long)g_stat.oom_passes, (unsigned long)(free_bytes() >> 20),
             (unsigned long)(resource_left() >> 10), final ? "; final" : "");
    log_scan();
}

/* The two instructions used to exercise the real fault paths. The exception
   entry can return to their shared ret with a nonzero result. */
extern const char o2n_reclaim_probe_load[], o2n_reclaim_probe_store[];
uint32_t o2n_reclaim_probe_read(uint64_t addr, uint64_t *out);
uint32_t o2n_reclaim_probe_write(uint64_t addr, uint64_t value);

#define PROBE_ABORT UINT32_MAX /* no failing SVC (the access kept faulting) */
static O2nReclaimProbe g_probe;
static uint32_t g_probe_last, g_probe_first_rc;
static bool g_probe_helper_live;
static const char *g_probe_test;
static char g_probe_status[192];

__attribute__((target("general-regs-only")))
uint32_t o2n_reclaim_probe_fixup(uint64_t tls, uint64_t pc, uint64_t far, uint32_t esr, uint32_t rc)
{
    uint64_t owner = __atomic_load_n(&g_probe.tls, __ATOMIC_ACQUIRE);
    if (!owner || owner != tls) {
        return 0;
    }
    O2nReclaimProbe p = {owner, g_probe.pc, g_probe.far};
    return o2n_reclaim_probe_matches(&p, tls, pc, far, esr) ? rc : 0;
}

static void probe_stage(const char *stage)
{
    static char build[41];
    if (!build[0]) {
        o2n_boot_build_id(build, sizeof(build));
    }
    if (!g_probe_first_rc) {
        g_probe_first_rc = g_probe_last;
    }
    snprintf(g_probe_status, sizeof(g_probe_status),
             "%s reclaim self-test build %s: %s (last SVC 0x%x, first failure 0x%x)",
             g_probe_test, build, stage, g_probe_last, g_probe_first_rc);
    o2n_log(g_probe_last ? O2N_LOG_ERROR : O2N_LOG_INFO, "memory reclaim: %s", g_probe_status);
    /* With logging off or error-only, keep the checkpoint in the summary. */
    if (o2n_log_get_level() < O2N_LOG_INFO) {
        o2n_summary_write(g_probe_status);
    }
    o2n_logfile_flush(); /* before the writer and boot watchdog start */
}

static void probe_arm(const char *pc, uint64_t addr)
{
    g_probe.pc = (uintptr_t)pc;
    g_probe.far = addr;
    __atomic_store_n(&g_probe.tls, (uintptr_t)armGetTls(), __ATOMIC_RELEASE);
}

static bool probe_finish_access(uint32_t rc)
{
    __atomic_store_n(&g_probe.tls, 0, __ATOMIC_RELEASE);
    if (rc && rc != PROBE_ABORT) {
        g_probe_last = rc;
    }
    probe_stage(rc ? "probe access returned from exception" : "probe access completed");
    return !rc;
}

static bool probe_read(const char *stage, uint64_t addr, uint64_t expected)
{
    uint64_t word;
    probe_stage(stage);
    probe_arm(o2n_reclaim_probe_load, addr);
    return probe_finish_access(o2n_reclaim_probe_read(addr, &word)) && word == expected;
}

static bool probe_write(const char *stage, uint64_t addr, uint64_t value)
{
    probe_stage(stage);
    probe_arm(o2n_reclaim_probe_store, addr);
    return probe_finish_access(o2n_reclaim_probe_write(addr, value));
}

static uint32_t probe_result(uint32_t rc)
{
    if (rc && !g_probe_first_rc) {
        g_probe_first_rc = rc;
    }
    return g_probe_last = rc;
}

static uint32_t probe_query(MemoryInfo *mi, uint64_t addr)
{
    u32 pi;
    return probe_result(svcQueryMemory(mi, &pi, addr));
}

static bool probe_plain(uint64_t addr, uint64_t size)
{
    MemoryInfo mi;
    return !probe_query(&mi, addr) && mi.type == MemType_Heap && mi.perm == Perm_Rw &&
           mi.attr == 0 && mi.addr <= addr && addr + size <= mi.addr + mi.size;
}

static uint32_t probe_map(uint64_t addr, uint64_t size)
{
    return probe_result(o2n_commit_svc_map(addr, size));
}

static uint32_t probe_unmap(uint64_t addr, uint64_t size)
{
    return probe_result(o2n_commit_svc_unmap(addr, size));
}

static uint32_t probe_phys_unmap_run(uint64_t addr, uint64_t size)
{
    char stage[64];
    snprintf(stage, sizeof(stage), "unmap run 0x%lx+0x%lx start",
             (unsigned long)addr, (unsigned long)size);
    probe_stage(stage);
    uint32_t rc = probe_unmap(addr, size);
    snprintf(stage, sizeof(stage), "unmap run 0x%lx+0x%lx returned",
             (unsigned long)addr, (unsigned long)size);
    probe_stage(stage);
    return rc;
}

static uint32_t probe_phys_query(uint64_t addr, uint64_t *end, bool *resident)
{
    return probe_result(o2n_gate_phys_query(addr, end, resident));
}

static uint32_t probe_protect(uint64_t addr, uint64_t size, bool writable)
{
    return probe_result(svcSetMemoryPermission((void *)(uintptr_t)addr, size,
                                               writable ? Perm_Rw : Perm_R));
}

static const O2nReclaimOps k_probe_ops = {probe_plain, probe_protect, probe_unmap, o2n_safe_all_zero};
static const O2nGbOps k_probe_gb_ops = {probe_phys_unmap_run, probe_map, o2n_safe_all_zero};

static uint32_t probe_release_heap(uint64_t addr, uint64_t size)
{
    return o2n_gb_phys_unmap(NULL, NULL, addr, size, &k_probe_gb_ops, probe_phys_query).rc;
}

static uint32_t probe_release_own(uint64_t addr, uint64_t size)
{
    return o2n_gb_phys_unmap(&g_o2n_gb, &g_o2n_gb_keep, addr, size,
                             &k_probe_gb_ops, probe_phys_query).rc;
}

/* Static storage also covers the error path where waiting on the helper
   itself fails. In that case boot exits without releasing its stack or
   reusing the probe range. */
static struct {
    uint64_t addr;
    uint32_t rc;
} g_restore;

static void restore_later(void *arg)
{
    (void)arg;
    svcSleepThread(5000000);
    uint32_t rc = svcSetMemoryPermission((void *)(uintptr_t)g_restore.addr, O2N_COMMIT_PAGE, Perm_Rw);
    __atomic_store_n(&g_restore.rc, rc, __ATOMIC_RELEASE);
}

static bool probe_permission(uint64_t addr)
{
    const uint64_t page = O2N_COMMIT_PAGE;
    g_restore.addr = addr;
    g_restore.rc = PROBE_ABORT;
    Thread t;
    probe_stage("create permission helper");
    g_probe_last = threadCreate(&t, restore_later, NULL, NULL, 0x2000, 0x2c, -2);
    if (g_probe_last) {
        probe_stage("permission helper creation failed");
        return false;
    }

    probe_stage("set probe page read-only");
    bool read_only = !probe_protect(addr, page, false);
    bool ok = false;
    if (read_only) {
        probe_stage("start permission helper and write read-only probe page");
        g_probe_last = threadStart(&t);
        if (g_probe_last) {
            probe_stage("permission helper start failed");
        } else {
            g_probe_helper_live = true;
            probe_arm(o2n_reclaim_probe_store, addr);
            ok = probe_finish_access(o2n_reclaim_probe_write(addr, 8));
            g_probe_last = svcWaitSynchronizationSingle(t.handle, 1000000000ULL);
            if (g_probe_last) {
                probe_stage("permission helper wait failed");
                return false;
            }
            g_probe_helper_live = false;
            g_probe_last = __atomic_load_n(&g_restore.rc, __ATOMIC_ACQUIRE);
            probe_stage("permission helper restore completed");
            ok = ok && !g_probe_last;
        }
        if (!ok) {
            probe_protect(addr, page, true);
            probe_stage("launcher permission rollback completed");
        }
    } else {
        probe_stage("set read-only failed");
    }
    g_probe_last = threadClose(&t);
    probe_stage("permission helper close completed");
    return ok && !g_probe_last && probe_read("verify permission probe write", addr, 8);
}

/* Heap holes, whole-chunk remaps and an in-flight permission restore. */
static bool self_test(void)
{
    O2nCommit *c = &g_o2n_commit;
    uint64_t chunk = 1ull << c->shift, base = c->base, page = O2N_COMMIT_PAGE;
    if (chunk < 16 * page || c->cap < 2 * chunk || c->limit || !c->enabled) {
        O2N_INFO("memory reclaim self-test: skipped (chunk 0x%lx, limit 0x%lx, enabled %u)",
                 (unsigned long)chunk, (unsigned long)c->limit, c->enabled);
        return false;
    }

    g_boot_ok = false;
    g_probe_test = "lazy heap";
    g_probe_last = g_probe_first_rc = 0;
    probe_stage("commit two probe chunks");
    __atomic_store_n(&c->limit, 2 * chunk, __ATOMIC_RELEASE);
    g_probe_last = o2n_commit_range(c, base, 2 * chunk);
    probe_stage("commit completed");
    bool ok = !g_probe_last &&
              probe_write("seed nonzero word", base, 0x0123456789abcdefull);
    MemoryInfo mi;
    if (ok) {
        probe_stage("reclaim four pages and query the hole");
        ok = o2n_commit_reclaim(c, base + 4 * page, 4 * page, &k_probe_ops) == O2N_RECLAIM_DONE &&
             !probe_query(&mi, base + 5 * page) && mi.type == MemType_Unmapped;
    }
    ok = ok && probe_read("fault in heap hole", base + 5 * page + 8, 0) &&
         probe_write("write remapped heap hole", base + 6 * page, 6);
    if (ok) {
        probe_stage("reclaim four more pages and a whole chunk");
        ok = o2n_commit_reclaim(c, base + 12 * page, 4 * page, &k_probe_ops) == O2N_RECLAIM_DONE &&
             o2n_commit_reclaim(c, base + chunk, chunk, &k_probe_ops) == O2N_RECLAIM_DONE;
    }
    ok = ok && probe_read("fault in whole heap chunk", base + chunk + 64, 0) &&
         probe_permission(base + 8 * page) &&
         probe_read("check remapped page contents", base + 6 * page, 6) &&
         probe_read("check original page contents", base, 0x0123456789abcdefull);

    probe_stage("release heap probe backing");
    __atomic_store_n(&c->limit, 0, __ATOMIC_RELEASE);
    if (!g_probe_helper_live) {
        g_probe_last = o2n_commit_release(c, probe_release_heap);
        probe_stage("release completed");
        bool clean = !g_probe_last && !probe_query(&mi, base) && mi.type == MemType_Unmapped;
        g_boot_ok = ok && clean;
    }
    probe_stage(g_boot_ok ? "passed" : "FAILED");
    return g_boot_ok;
}

/* The give-back's two direct chunks and a deferred mapping below the NVN
   self-test's 4 MiB. Neither probe range has game or GPU users yet. */
static bool own_self_test(void)
{
    O2nGiveback *g = &g_o2n_gb;
    uint64_t side = g_o2n_gate.lazy_side, page = O2N_COMMIT_PAGE;
    uint64_t a = side ? side + O2N_SIDE_SIZE - (4ull << 20) - 4 * OWN_CHUNK : 0;
    g_probe_test = "own-memory";
    g_probe_last = g_probe_first_rc = 0;
    if (!a || !g->bits || a < g->base || a + 4 * OWN_CHUNK > g->base + g->size) {
        probe_stage("no probe range");
        return false;
    }

    probe_stage("map two probe chunks");
    if (probe_map(a, 2 * OWN_CHUNK)) {
        probe_stage("map failed");
        return false;
    }
    uint64_t given0 = g->given, peak0 = g->peak, taken0 = g->taken, faults0 = g->faults,
             reclaimed0 = g->reclaimed, deferred0 = g->deferred;
    __atomic_store_n(&g->own, 1, __ATOMIC_RELEASE);

    bool ok = probe_write("seed nonzero chunk", a + OWN_CHUNK + 24, 0x5a5a5a5a);
    if (ok) {
        probe_stage("check nonzero run and restore its permissions");
        ok = o2n_gb_reclaim(g, a, 2 * OWN_CHUNK, &k_probe_ops) == O2N_RECLAIM_NOT_ZERO;
    }
    ok = ok && probe_write("write restored nonzero chunk", a + OWN_CHUNK + 32, 4);
    MemoryInfo mi;
    if (ok) {
        probe_stage("reclaim zero chunk and query its backing");
        ok = o2n_gb_reclaim(g, a, OWN_CHUNK, &k_probe_ops) == O2N_RECLAIM_DONE &&
             !probe_query(&mi, a) && mi.type == MemType_Unmapped && o2n_gb_is_out(g, a);
    }
    ok = ok && probe_read("fault in reclaimed chunk", a + 56, 0) &&
         !o2n_gb_is_out(g, a) && g->faults == faults0 + 1 &&
         probe_permission(a + 2 * page) &&
         probe_read("check original chunk", a + OWN_CHUNK + 24, 0x5a5a5a5a) &&
         probe_read("check restored chunk", a + OWN_CHUNK + 32, 4);

    probe_stage("release direct probe backing");
    if (!g_probe_helper_live) {
        g_probe_last = probe_release_own(a, 2 * OWN_CHUNK);
        probe_stage("direct probe release completed");
        ok = ok && !g_probe_last;
    }
    if (ok) {
        const uint64_t start = a + page, size = 4 * OWN_CHUNK - 2 * page;
        const uint64_t first = a + OWN_CHUNK, second = first + OWN_CHUNK;
        uint64_t deferred = 0;
        uint32_t undo_rc = 0;
        O2nGbLazyMap plan;
        probe_stage("apply deferred physical mapping");
        ok = o2n_gb_lazy_plan(g, start, size, O2N_GB_FAULT_RESERVE + 2 * OWN_CHUNK, &plan);
        if (ok) {
            uint32_t rc = o2n_gb_apply_lazy(g, &plan, &k_probe_gb_ops, &deferred, &undo_rc);
            if (rc) {
                g_probe_last = rc;
                probe_stage("deferred mapping failed");
            }
            ok = !rc && deferred == 2 * OWN_CHUNK;
        }
        if (ok && !probe_query(&mi, first) && mi.type == MemType_Unmapped) {
            uint64_t lo = mi.addr, hi = mi.addr + mi.size;
            ok = o2n_gb_query(g, first, &lo, &hi) && lo == first && hi == second + OWN_CHUNK &&
                 probe_read("fault in deferred chunk", first, 0) && !o2n_gb_is_out(g, first);
        } else {
            ok = false;
        }
        if (ok) {
            probe_stage("partially unmap second deferred chunk");
            /* A partial unmap splits a deferred zero chunk into sparse
               pages. The surviving pages stay deferred until accessed. */
            ok = !probe_release_own(second + page, page) &&
                 !o2n_gb_full_out(g, second) && o2n_gb_is_out(g, second) &&
                 !o2n_gb_is_out(g, second + page) &&
                 !probe_query(&mi, second + page) && mi.type == MemType_Unmapped &&
                 !probe_query(&mi, second) && mi.type == MemType_Unmapped &&
                 probe_read("fault in surviving deferred page", second, 0) &&
                 !o2n_gb_is_out(g, second) &&
                 !probe_query(&mi, second) && mi.type == MemType_Heap &&
                 !o2n_gb_is_out(g, second + page) &&
                 !probe_query(&mi, second + page) && mi.type == MemType_Unmapped &&
                 o2n_gb_is_out(g, second + 2 * page);
        }
        if (undo_rc) {
            g_probe_last = undo_rc;
        }
        probe_stage("release deferred probe backing");
        g_probe_last = probe_release_own(a, 4 * OWN_CHUNK);
        probe_stage("deferred probe release completed");
        ok = ok && !g_probe_last;
    }
    g->given = given0;
    g->peak = peak0;
    g->taken = taken0;
    g->faults = faults0;
    g->reclaimed = reclaimed0;
    g->deferred = deferred0;
    ok = ok && !probe_query(&mi, a) && mi.type == MemType_Unmapped;
    if (!ok) {
        __atomic_store_n(&g->own, 0, __ATOMIC_RELEASE);
    }
    probe_stage(ok ? "passed" : "FAILED");
    return ok;
}

__attribute__((target("general-regs-only")))
static uint32_t zram_map(uint64_t a, uint64_t size)
{
    O2nZram *z = &g_o2n_zram;
    bool slab = a - z->arena < O2N_ZRAM_CAP;
    if (slab && !o2n_zram_slab_fits(z, free_bytes())) {
        z->slab_denied++;
        return O2N_COMMIT_RC_LIMIT;
    }
    uint32_t rc = o2n_commit_svc_map(a, size);
    if (slab && rc) {
        z->slab_errors++;
    }
    return rc;
}

static void zram_removed(uint64_t a, uint64_t size)
{
    o2n_zram_remove(&g_o2n_zram, a, size);
}

static uint32_t zram_seconds(void)
{
    return armGetSystemTick() / 19200000ull;
}

bool o2n_zram_boot(void)
{
    O2nZram *z = &g_o2n_zram;
    O2nGiveback *g = &g_o2n_gb;
    if (!g_own_on || !z->arena) {
        O2N_INFO("memory zram: off (no reserved arena or own-memory coverage)");
        return true;
    }
    z->map = zram_map;
    z->unmap = o2n_commit_svc_unmap;
    g->removed = zram_removed;
    g->materialize = o2n_zram_materialize;
    /* Make the configured card available to the low-memory bootstrap slab
       before the compression self-test needs its first allocation. */
    o2n_reclaim_card_start();
    g_probe_test = "zram";
    g_probe_last = g_probe_first_rc = 0;
    uint64_t a = g_o2n_gate.lazy_side + O2N_SIDE_SIZE - (4ull << 20) - OWN_CHUNK;
    uint64_t faults = g->faults, peak = g->peak, given = g->given;
    uint64_t taken = g->taken, reclaimed = g->reclaimed;
    volatile uint64_t *words = (volatile uint64_t *)(uintptr_t)a;
    bool ok = true;
    for (unsigned pass = 0; pass < 2 && ok; pass++) {
        probe_stage("map nonzero pattern");
        if (probe_map(a, OWN_CHUNK)) {
            return false;
        }
        o2n_zram_track(z, a, OWN_CHUNK);
        for (unsigned i = 0; i < OWN_CHUNK / 8; i++) {
            words[i] = 0x123456789abcdef0ull ^ (i % 127);
        }
        probe_stage("compress and check physical hole");
        MemoryInfo mi;
        ok = o2n_zram_save(z, g, a, 0, &k_probe_ops) == O2N_RECLAIM_DONE &&
             o2n_zram_out(z, a) && !probe_query(&mi, a) && mi.type == MemType_Unmapped &&
             (pass ? probe_write("zram write fault", a, 17)
                   : probe_read("zram read fault", a, 0x123456789abcdef0ull)) &&
             !o2n_gb_is_out(g, a) && !z->chunks && !z->slabs && z->faults == pass + 1;
        for (unsigned i = 0; ok && i < OWN_CHUNK / 8; i++) {
            ok = words[i] == (pass && !i ? 17 : (0x123456789abcdef0ull ^ (i % 127)));
        }
        ok = !probe_release_own(a, OWN_CHUNK) && ok;
    }
    g->faults = faults;
    g->peak = peak;
    g->given = given;
    g->taken = taken;
    g->reclaimed = reclaimed;
    z->faults = z->fast_refaults_5s = z->fast_refaults_30s = 0;
    memset(&z->heat_stats, 0, sizeof(z->heat_stats));
    z->seconds = zram_seconds;
    probe_stage(ok ? "passed" : "FAILED");
    return ok;
}

bool o2n_reclaim_boot_ok(void)
{
    return g_boot_ok;
}

const char *o2n_reclaim_boot_status(void)
{
    return g_probe_status;
}

bool o2n_reclaim_own(void)
{
    if (!g_ready || !g_own_hi || !o2n_nvn_gb_ready()) {
        O2N_INFO("memory reclaim: own-memory self-test skipped (reclaims or alias coverage off)");
        return true;
    }
    if (!own_self_test()) {
        return false;
    }
    g_own_on = true;
    O2N_INFO("memory reclaim: own memory: passes also give back all-zero 64 KiB chunks of the "
             "memory the game maps itself (0x%lx..0x%lx) outside the NVN pools, in runs of at "
             "most %lu KiB",
             (unsigned long)g_own_lo, (unsigned long)g_own_hi,
             (unsigned long)(OWN_RUN_MAX >> 10));
    return true;
}

bool o2n_reclaim_init(void)
{
    O2nCommit *c = &g_o2n_commit;
    if (!c->bitmap) {
        return false;
    }
    size_t words = o2n_commit_bitmap_words(c->cap, c->shift);
    uint64_t *holes = calloc(words, sizeof(uint64_t));
    g_skip = calloc(words, sizeof(uint64_t));
    if (!holes || !g_skip) {
        free(holes);
        free(g_skip);
        g_skip = NULL;
        O2N_ERR("memory reclaim: no memory for its bitmaps (%zu words); reclaims are off", words);
        return false;
    }
    g_skip_words = words;
    own_range();
    o2n_commit_set_holes(c, holes);
    if (!self_test()) {
        o2n_commit_set_holes(c, NULL);
        free(holes);
        O2N_ERR("memory reclaim: self-test failed; reclaims are off");
        return false;
    }
    g_ready = true;
    return true;
}
#endif /* O2N_RECLAIM_BUDGET_TEST */
