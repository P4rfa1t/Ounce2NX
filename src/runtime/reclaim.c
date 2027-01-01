/* Memory reclaim: gives back all-zero pages of the game's heap when the
   process runs short. See o2n/reclaim.h. Runtime threads only. */

#include <string.h>

#include "ledger_sources.h"
#include "o2n/commit.h"
#include "o2n/gate.h"
#include "o2n/heapalias.h"
#include "o2n/zram_pool.h"
#include "o2n/oompass.h"
#include "o2n/mem_ledger.h"
#include "o2n/reclaim_sched.h"
#include "o2n/mem_wait.h"
#include "o2n/packpolicy.h"
#include "o2n/cardq.h"

/* A fast return can be the first save of a neighbour of a hot chunk.
   Require a longer run of matching hashes while that region is warm.
   Keep the full auto floor during churn, even in early packing. */
static bool own_backoff(const O2nHeat *heat, unsigned density, uint16_t age,
                        uint32_t steady, uint64_t left, uint64_t urgent_below,
                        O2nReclaimTier tier, bool pressure)
{
    if (pressure || tier >= O2N_SCHED_URGENT || left < urgent_below || left < (128ull << 20)) {
        return false;
    }
    if (!density && !heat->protect) {
        return false;
    }
    uint32_t floor = density ? O2N_PACK_THRASH_COLD_S : 5u;
    return age < (steady > floor ? steady : floor);
}

/* Early emergency scans do not advance record ages. After four empty
   adaptive passes, let a pending map restore spill larger copies. */
static void heap_map_result(O2nHeapCard *h, bool adaptive, uint64_t got, uint64_t left)
{
    h->empty_map_passes = o2n_reclaim_sched_empty(h->empty_map_passes, adaptive, got, left);
    if (!h->empty_map_passes) {
        h->restore_rescue = false;
    }
}

static void heap_map_request(O2nHeapCard *h, uint64_t left, uint32_t requests)
{
    if (left >= O2N_GB_CHUNK) {
        h->empty_map_passes = 0;
    }
    h->restore_rescue = o2n_reclaim_sched_rescue(h->empty_map_passes, requests & O2N_WAIT_MAP, left);
}

/* Finalized pools retain their two matching samples. */
static bool tight_kept(uint64_t left)
{
    return left < (200ull << 20);
}

#define PACK_HEADROOM (64ull << 20)
#define PACK_BURST_BELOW (256ull << 20)
#define PACK_FALL_SAMPLE_MS 50u
#define PACK_FALL_SAMPLES 40u
#define PACK_PHYS_GAP_NS 10000000ull

/* A low but level sample is not a new allocation failure. During measured
   churn, avoid stacking an extra eight physical pauses on top of the
   regular pass. Keep full rescue below 32 MiB and on real pressure. */
static bool hold_extra_pack(uint32_t mode, bool thrash, uint64_t left, bool falling,
                            bool requested, uint64_t hint)
{
    return mode == O2N_PACK_BURST_AUTO && thrash && left >= (32ull << 20) &&
           left < PACK_HEADROOM && !falling && !requested && !hint;
}

/* Leave discovery slots for compressible pages even while old raw samples
   wait for their age/quota. Only hints are dropped, never stored data. */
static bool raw_sample_room(unsigned queued, unsigned limit)
{
    return queued < limit - limit / 4;
}

static uint64_t physical_slice_ns(uint64_t left, bool urgent, bool falling, bool failed)
{
    return left >= (224ull << 20) && !urgent && !falling && !failed ? 16000000ull : 0;
}

static uint32_t packing_floor(uint32_t mode, const O2nPackPolicy *policy)
{
    return o2n_pack_calm_cold(mode, policy, 0);
}

/* Each piece is a separate lock acquisition and demand handoff. */
static uint32_t shared_write_bytes(uint32_t kib)
{
    return (kib && kib < 128 ? kib : 128u) << 10;
}

#define PACK_PREDICT_GAP_NS 50000000ull
#define PACK_PREDICT_HOLD_MS 250u

typedef struct {
    struct {
        uint64_t ms, left;
    } samples[PACK_FALL_SAMPLES];
    /* Keep the two-second pressure history independent of the faster
       rolling windows. At 5 ms per sample, 64 slots span all three. */
    struct {
        uint64_t ms, left;
    } recent[64];
    unsigned next, count, head, used;
    uint64_t rate[3]; /* MiB/s over 50, 100 and 250 ms */
    uint64_t predict_until, predict_left;
    bool predict;
} PackFree;

static uint64_t physical_fall_below(uint64_t urgent)
{
    return urgent > PACK_BURST_BELOW ? urgent : PACK_BURST_BELOW;
}

static bool pack_falling(PackFree *history, uint64_t ms, uint64_t left, uint64_t urgent)
{
    static const unsigned window[] = {50, 100, 250};
    history->predict = false;
    for (unsigned w = 0; w < 3; w++) {
        history->rate[w] = 0;
    }
    if (left == UINT64_MAX) {
        history->predict_until = 0;
        return false;
    }
    /* Walk newest first. Use the closest completed interval for each
       window, even when the supervisor polls between 50 ms boundaries. */
    unsigned capacity = sizeof(history->recent) / sizeof(history->recent[0]);
    unsigned w = 0;
    for (unsigned n = 0; n < history->used && w < 3; n++) {
        unsigned i = (history->head + capacity - 1 - n) % capacity;
        uint64_t age = ms - history->recent[i].ms;
        while (w < 3 && age >= window[w]) {
            uint64_t high = history->recent[i].left;
            if (age < window[w] + PACK_FALL_SAMPLE_MS && high > left) {
                uint64_t drop = high - left;
                history->rate[w] = (drop >> 10) * 1000 / age >> 10;
                history->predict |= o2n_reclaim_predict(left, drop, (unsigned)age);
            }
            w++;
        }
    }
    unsigned prev = (history->head + capacity - 1) % capacity;
    if (!history->used || ms - history->recent[prev].ms >= 5) {
        history->recent[history->head].ms = ms;
        history->recent[history->head].left = left;
        history->head = (history->head + 1) % capacity;
        if (history->used < capacity) {
            history->used++;
        }
    }

    /* Keep a short forecast through scheduler/owner contention. Cancel it
       immediately once memory has recovered materially. A calm sample
       cannot extend the window. */
    if (history->predict) {
        history->predict_until = ms + PACK_PREDICT_HOLD_MS;
        history->predict_left = left;
    } else if (ms < history->predict_until &&
               (left <= history->predict_left || left - history->predict_left <= (32ull << 20))) {
        history->predict = true;
    } else {
        history->predict_until = 0;
    }

    bool fall = false;
    uint64_t drop = left < PACK_BURST_BELOW ? (16ull << 20) : (96ull << 20);
    for (unsigned i = 0; i < history->count; i++) {
        uint64_t age = ms - history->samples[i].ms;
        uint64_t high = history->samples[i].left;
        if (high > left && ((left < physical_fall_below(urgent) && age <= 250 && high - left >= drop) ||
            (age <= PACK_FALL_SAMPLES * PACK_FALL_SAMPLE_MS && high - left >= (128ull << 20)))) {
            fall = true;
            break;
        }
    }
    unsigned last = (history->next + PACK_FALL_SAMPLES - 1) % PACK_FALL_SAMPLES;
    if (!history->count || ms - history->samples[last].ms >= PACK_FALL_SAMPLE_MS) {
        history->samples[history->next].ms = ms;
        history->samples[history->next].left = left;
        history->next = (history->next + 1) % PACK_FALL_SAMPLES;
        if (history->count < PACK_FALL_SAMPLES) {
            history->count++;
        }
    }
    return fall;
}

static uint64_t physical_pack_target(uint64_t left, bool fall, uint64_t hint, bool gpu,
                                     uint64_t urgent)
{
    uint64_t target = 0;
    if (hint || gpu) {
        target = PACK_HEADROOM + (hint < PACK_HEADROOM ? hint : PACK_HEADROOM);
    }
    if ((fall && left < physical_fall_below(urgent)) || left < PACK_HEADROOM) {
        /* Recover runway before the next allocation burst. Keep working
           at critical headroom even after the falling sample expires. */
        uint64_t early = left + PACK_HEADROOM;
        if (early < 2 * PACK_HEADROOM) {
            early = 2 * PACK_HEADROOM;
        }
        if (target < early) {
            target = early;
        }
    }
    return left < target ? target : 0;
}

/* Keep slab growth as debt until all stages of this pass have settled. */
static int64_t reclaim_delta(uint64_t released, uint64_t before, uint64_t after)
{
    return (int64_t)released + (int64_t)before - (int64_t)after;
}

static uint64_t reclaimed_bytes(int64_t net)
{
    return net > 0 ? (uint64_t)net : 0;
}

static uint64_t oompass_limit(const O2nOomPass *p, int64_t base, uint64_t want, bool allowed)
{
    if (!p || !allowed) {
        return want;
    }
    int64_t target = p->got + (int64_t)p->spare - base;
    return target <= 0 ? 0 : (uint64_t)target < want ? (uint64_t)target : want;
}

static bool pass_complete(bool stopped, bool truncated, bool timed_out, bool runs_left, bool kept_left)
{
    return !stopped && !truncated && !timed_out && !runs_left && !kept_left;
}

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

typedef enum { NET_FULL, NET_THROTTLED, NET_BYPASS } NetDecision;

/* Called after existing zero-yield, pressure and physical-slice sizing.
   A bypass preserves those budgets exactly, including unlimited queries. */
static NetDecision net_scan_budget(O2nNetScan *s, uint64_t ms, uint64_t left, uint64_t urgent_below,
                                   bool failed, bool urgent, bool falling, bool forecast,
                                   uint64_t reclaimed, uint64_t restored,
                                   uint32_t *chunks, uint64_t *queries)
{
    const O2nNetSample *p = &s->prev;
    if (failed || urgent || falling || forecast || left <= O2N_SCHED_CRITICAL ||
        (left < O2N_NET_DOWNHILL_BELOW && s->free_delta_mib < 0) ||
        left < urgent_below || left == UINT64_MAX || o2n_mem_diff(p->free_bytes, left) >= (16ull << 20)) {
        return NET_BYPASS;
    }
    /* Drop stale feedback and cancel the cut between samples on recovery. */
    if (!s->stalled || ms < p->ms || ms - p->ms > O2N_NET_WINDOW_MS ||
        reclaimed < p->reclaimed || restored < p->restored ||
        o2n_net_kib(reclaimed - p->reclaimed, restored - p->restored) > 64) {
        s->stalled = false;
        return NET_FULL;
    }
    *chunks /= 4;
    if (*queries > *chunks / 4) {
        *queries = *chunks / 4;
    }
    return NET_THROTTLED;
}

static bool reclaim_skipped(const uint64_t *bits, size_t words, uint64_t chunk)
{
    return !bits || chunk / 64 >= words || ((bits[chunk / 64] >> (chunk % 64)) & 1);
}

static bool heap_skipped(const uint64_t *bits, size_t words, uint64_t base, uint32_t shift,
                         uint64_t addr)
{
    return addr < base || reclaim_skipped(bits, words, (addr - base) >> shift);
}

/* Clip named ranges to the reclaimable address space, rounding outward.
   One bit per chunk bounds storage regardless of the number of SVC pointers
   or shared GPU windows reported. */
static bool own_bit_range(uint64_t base, uint64_t end, uint64_t addr, uint64_t size,
                          uint64_t *first, uint64_t *last)
{
    if (base >= end || !size || addr >= end || (addr < base && size <= base - addr)) {
        return false;
    }
    uint64_t hi = size > end - addr ? end : addr + size;
    *first = addr > base ? (addr - base) >> O2N_GB_SHIFT : 0;
    *last = (hi - base - 1) >> O2N_GB_SHIFT;
    return true;
}

static void own_mark(uint64_t *bits, uint64_t base, uint64_t end, uint64_t addr, uint64_t size)
{
    uint64_t first, last;
    if (!bits || !own_bit_range(base, end, addr, size, &first, &last)) {
        return;
    }
    for (uint64_t word = first / 64; word <= last / 64; word++) {
        uint64_t mask = UINT64_MAX;
        if (word == first / 64) {
            mask <<= first % 64;
        }
        if (word == last / 64) {
            mask &= UINT64_MAX >> (63 - last % 64);
        }
        bits[word] |= mask;
    }
}

static bool own_marked(const uint64_t *bits, uint64_t base, uint64_t end,
                       uint64_t addr, uint64_t size)
{
    if (!bits || addr < base || addr >= end || size > end - addr) {
        return true;
    }
    uint64_t first, last;
    if (!own_bit_range(base, end, addr, size, &first, &last)) {
        return false;
    }
    for (uint64_t chunk = first; chunk <= last; chunk++) {
        if (bits[chunk / 64] & (UINT64_C(1) << (chunk % 64))) {
            return true;
        }
    }
    return false;
}

/* Enumerate only resident hints, starting where the last pause stopped.
   Neither a fragmented heap nor zero-yield feedback can hide these pages.
   The paused pass must still prove full coverage and ownership. */
static unsigned sparse_list(const uint64_t *bits, const uint64_t *out, uint32_t chunks,
                            uint32_t start, uint32_t *list, unsigned cap)
{
    unsigned n = 0;
    if (start >= chunks) {
        start = 0;
    }
    for (unsigned leg = 0; leg < 2 && n < cap; leg++) {
        uint32_t lo = leg ? 0 : start, hi = leg ? start : chunks;
        for (uint32_t w = lo / 64; w * 64 < hi && n < cap; w++) {
            uint64_t mask = bits[w];
            if (!mask) {
                continue;
            }
            if (w == lo / 64) {
                mask &= UINT64_MAX << (lo % 64);
            }
            if (w == hi / 64) {
                mask &= (UINT64_C(1) << (hi % 64)) - 1;
            }
            if (out) {
                mask &= ~__atomic_load_n(&out[w], __ATOMIC_ACQUIRE);
            }
            while (mask && n < cap) {
                list[n++] = w * 64 + __builtin_ctzll(mask);
                mask &= mask - 1;
            }
        }
    }
    return n;
}

#define RECLAIM_SCAN_PRIORITY 0x3B
#define RECLAIM_READ_PRIORITY 24 /* SUPERVISOR_PRIORITY in boot.c */

typedef struct {
    uint32_t handles[O2N_GATE_MAX_THREADS], count;
    uint32_t stopped[O2N_GATE_MAX_THREADS], n;
} PausedGame;

/* Hold the pause lock throughout. The caller resumes exactly the stopped
   prefix on this same thread, including after a partial failure. */
static uint32_t pause_game(PausedGame *game)
{
    game->n = 0;
    game->count = o2n_gate_threads(game->handles, O2N_GATE_MAX_THREADS);
    if (!o2n_gate_threads_complete()) {
        return UINT32_MAX;
    }
    uint32_t rc = o2n_gate_pause_threads(game->handles, game->count, false, game->stopped, &game->n);
    if (rc) {
        return rc;
    }
    /* A thread created during suspension could still write into the pool. */
    uint32_t again[O2N_GATE_MAX_THREADS];
    if (!o2n_gate_threads_complete() ||
        game->count != o2n_gate_threads(again, O2N_GATE_MAX_THREADS) ||
        memcmp(again, game->handles, game->count * sizeof(*again))) {
        return UINT32_MAX;
    }
    return 0;
}

static bool resume_game(const PausedGame *game)
{
    return !o2n_gate_resume_threads(game->stopped, game->n);
}

/* Only the supervisor publishes compressed victims. Observe record
   transitions here without adding locks or allocation to either fault path.
   Prefer replacing old, still-compressed records over active guards. */
#define REFAULT_WAYS 8u
#define REFAULT_SLOTS 32768u
typedef struct {
    uint32_t id, ms;
    uint16_t tag;
    uint8_t age;
    bool sd;
} RefaultEntry;

typedef struct {
    RefaultEntry slots[REFAULT_SLOTS];
    uint64_t buckets[2][O2N_AGE_COUNT], held, bypass, lost, armed, expired;
    unsigned cursor;
    void (*release_skip)(uint64_t idx);
} RefaultTable;

static void refault_retire(RefaultTable *table, RefaultEntry *e)
{
    table->expired += e->age <= O2N_AGE_LT8;
    if (table->release_skip) {
        table->release_skip(e->id - 1);
    }
    e->id = 0;
}

static RefaultEntry *refault_slot(RefaultTable *table, uint32_t idx, uint32_t ms, bool create)
{
    unsigned set = ((idx * 2654435761u) ^ (idx >> 12)) % (REFAULT_SLOTS / REFAULT_WAYS);
    RefaultEntry *base = table->slots + set * REFAULT_WAYS;
    RefaultEntry *victim = NULL;
    for (unsigned i = 0; i < REFAULT_WAYS; i++) {
        RefaultEntry *e = &base[i];
        if (e->id == idx + 1) {
            return e;
        }
        if (!create) {
            continue;
        }
        if (e->id && e->age <= O2N_AGE_LT8) {
            if (ms - e->ms < O2N_HOT_GUARD_MS) {
                continue;
            }
            refault_retire(table, e);
        }
        if (!victim || !e->id || (victim->id && ms - e->ms > ms - victim->ms)) {
            victim = e;
        }
    }
    /* All ways protected: lose this sample instead of revoking a guard. */
    if (create && (!victim || victim->id)) {
        table->lost++;
    }
    return victim;
}

/* Neither a high cadence watermark nor a forecast implies a failed map. */
static bool own_hot_emergency(uint64_t left, bool map_failed, O2nReclaimTier tier)
{
    return map_failed || tier == O2N_SCHED_OOM || left < O2N_SCHED_CRITICAL;
}

static void refault_saved(RefaultTable *table, uint32_t idx, uint32_t ms, bool sd)
{
    RefaultEntry *slot = refault_slot(table, idx, ms, true);
    if (!slot) {
        return;
    }
    *slot = (RefaultEntry){
        .id = idx + 1, .ms = ms, .age = O2N_AGE_COUNT, .sd = sd
    };
}

static O2nHotDecision refault_resident(RefaultTable *table, RefaultEntry *e, uint32_t ms,
                                        uint64_t left, bool failed, bool candidate)
{
    if (!e) {
        return O2N_HOT_ALLOW;
    }
    if (e->age == O2N_AGE_COUNT) {
        e->age = o2n_refault_age(ms - e->ms);
        e->ms = ms;
        table->buckets[e->sd][e->age]++;
        table->armed += e->age <= O2N_AGE_LT8;
    }
    O2nHotDecision d = o2n_refault_guard(e->age, ms - e->ms, left, failed);
    if (d == O2N_HOT_ALLOW) {
        refault_retire(table, e);
    } else if (candidate) {
        table->held += d == O2N_HOT_HOLD;
        table->bypass += d == O2N_HOT_BYPASS;
    }
    return d;
}

#ifndef O2N_RECLAIM_BUDGET_TEST
#include <switch.h>

static bool scan_set_priority(uint32_t priority)
{
    return R_SUCCEEDED(svcSetThreadPriority(CUR_THREAD_HANDLE, priority));
}
#endif

/* 1 during a low pass, 2 after the watchdog permanently promotes it. */
volatile uint32_t g_o2n_reclaim_low;

/* Supervisor only. An IPC lock after QueryMemory can fault the safe load
   while a game thread waiting for reclaim owns the user exception slot.
   Only the outer read restores priority. Leave the watchdog armed. */
static bool g_read_boosted;

static bool o2n_reclaim_read_begin(void)
{
    if (g_read_boosted || __atomic_load_n(&g_o2n_reclaim_low, __ATOMIC_ACQUIRE) != 1) {
        return false;
    }
    g_read_boosted = scan_set_priority(RECLAIM_READ_PRIORITY);
    return g_read_boosted;
}

/* The watchdog can promote between the state check and the priority SVC.
   Restore its normal priority if a stale demotion raced that promotion. */
static void scan_restore_priority(volatile uint32_t *flag, uint32_t priority)
{
    if (__atomic_load_n(flag, __ATOMIC_ACQUIRE) != 1) {
        return;
    }
    scan_set_priority(priority);
    if (priority != RECLAIM_READ_PRIORITY && __atomic_load_n(flag, __ATOMIC_ACQUIRE) == 2) {
        scan_set_priority(RECLAIM_READ_PRIORITY);
    }
}

static void o2n_reclaim_read_end(bool boosted)
{
    if (!boosted) {
        return;
    }
    g_read_boosted = false;
    scan_restore_priority(&g_o2n_reclaim_low, RECLAIM_SCAN_PRIORITY);
}

/* Count bursts in lowered passes. A pending map/restore or a change in
   oom_waits during the burst is evidence of overlapping fault pressure.
   Keep the failed-promotion subset separate from successful boosts. */
typedef struct {
    uint64_t waits;
    bool started, low, boosted, pending;
} ScanRead;

static struct {
    uint64_t bursts, boosted, overlap, low_overlap;
} g_scan_reads;

static bool scan_fault_pending(const O2nCommit *c)
{
    return (__atomic_load_n(&c->oom_want, __ATOMIC_ACQUIRE) & (O2N_WAIT_MAP | O2N_WAIT_RESTORE)) != 0;
}

static ScanRead scan_read_begin(const O2nCommit *c)
{
    ScanRead read = {.started = true};
    if (!g_read_boosted && __atomic_load_n(&g_o2n_reclaim_low, __ATOMIC_ACQUIRE) == 1) {
        read.boosted = o2n_reclaim_read_begin();
        read.low = !read.boosted && __atomic_load_n(&g_o2n_reclaim_low, __ATOMIC_ACQUIRE) == 1;
        read.waits = __atomic_load_n(&c->oom_waits, __ATOMIC_ACQUIRE);
        read.pending = scan_fault_pending(c);
    }
    return read;
}

/* Both cursors share one lazy boost under g_busy. A failed promotion
   is also final for this pass. Empty passes issue no priority SVC. */
static ScanRead g_pass_read;

static inline void scan_read_first(const O2nCommit *c, ScanRead *read)
{
    if (!read->started) {
        *read = scan_read_begin(c);
    }
}

static void scan_read_end(const O2nCommit *c, ScanRead read)
{
    if (read.low || read.boosted) {
        bool overlap = read.pending || scan_fault_pending(c) ||
                       __atomic_load_n(&c->oom_waits, __ATOMIC_ACQUIRE) != read.waits;
        o2n_reclaim_read_end(read.boosted);
        g_scan_reads.bursts++;
        g_scan_reads.boosted += read.boosted;
        g_scan_reads.overlap += overlap;
        g_scan_reads.low_overlap += overlap && read.low;
    }
}

static void scan_read_finish(const O2nCommit *c)
{
    scan_read_end(c, g_pass_read);
    g_pass_read = (ScanRead){0};
}

#ifndef O2N_RECLAIM_BUDGET_TEST

#include <malloc.h>
#include <stdio.h>

#include <stdio.h>
#include <stdlib.h>

#include "o2n/blockkeep.h"
#include "o2n/util.h"
#include "o2n/commit_boot.h"
#include "o2n/cardwhen.h"
#include "o2n/rpace.h"
#include "o2n/reclaim_burst.h"
#include "o2n/log.h"
#include "o2n/boot.h"
#include "o2n/gfx.h"
#include "o2n/giveback.h"
#include "o2n/loader.h"
#include "o2n/misalign.h"
#include "o2n/reclaim.h"

/* A pass runs when less than this is free in the process. The NVN service
   keeps 128 MiB free for the game's own heap when it maps GPU memory
   (GPU_MAP_HEADROOM), so this leaves room for GPU memory on top. */
#define RECLAIM_BELOW O2N_SCHED_WATCH_BELOW
/* At most this much per pass, and passes at least this far apart (ns). */
#define RECLAIM_MAX_PASS (512ull << 20)
#define RECLAIM_NOW_EVERY_NS (250ull * 1000000ull)
/* Runs shorter than this many pages are left: each run the kernel unmaps
   splits its memory blocks, which come from the title's system resource. */
#define RECLAIM_MIN_PAGES 4
/* Stop when the system resource has less than this left. */
#define RECLAIM_RESOURCE_SPARE (8ull << 20)
/* Work budget per pause and minimum run time between pauses, in ns.
   A background pass (the supervisor's,
   with more than RECLAIM_URGENT free) uses the short pause and the long gap,
   so a frame sees at most one pause: with 8 ms pauses 2 ms apart a pass of
   four to six pauses fell into one frame, which then took 104-190 ms
   (a pass every ~60 frames). */
#define RECLAIM_PAUSE_NS O2N_GATE_RECLAIM_PAUSE_NS
#define RECLAIM_GAP_NS (2ull * 1000000ull)
#define RECLAIM_BG_PAUSE_NS (4ull * 1000000ull)
#define RECLAIM_OWN_SCAN_NS (4ull * 1000000ull)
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
#define RECLAIM_SCAN_CORES 0x7
#define RECLAIM_MAX_RUNS 16384

typedef struct {
    uint64_t addr, size;
} Run;

static Run g_runs[RECLAIM_MAX_RUNS];
static uint32_t g_nruns, g_first_own_run; /* heap runs precede own-memory runs */
static uint64_t g_run_bytes;
static uint64_t *g_skip;    /* one bit per chunk: in a pool or named by an SVC in flight */
static size_t g_skip_words;
static uint64_t g_cursor; /* chunk index the next prescan starts at */
static uint32_t g_busy, g_generation;
static bool g_pressure;
static uint64_t g_urgent_below;
static O2nReclaimTier g_live_tier;
static bool g_pass_failed; /* consumed pressure request, protected by g_busy */
static uint64_t g_ahead_runs, g_ahead_bytes, g_ahead_ticks;
static uint64_t g_phys_passes, g_phys_bytes, g_predict_slices, g_predict_primes, g_predict_productive;
static uint64_t g_predict_overlap;
static int64_t g_predict_net, g_predict_overlap_net;
static uint64_t g_pool_hint, g_pool_until, g_pool_margin, g_pool_passes;
static O2nGpuDemand g_gpu_demand;
static uint32_t g_burst_busy;
static bool g_proactive; /* protected by g_busy */
static bool g_phys_first; /* the supervisor's pressure slice, protected by g_busy */

bool o2n_reclaim_texture_idle(uint64_t left)
{
    return o2n_reclaim_idle_allowed(__atomic_load_n(&g_live_tier, __ATOMIC_ACQUIRE),
                                    left, g_urgent_below) &&
           !(__atomic_load_n(&g_o2n_commit.oom_want, __ATOMIC_ACQUIRE) & O2N_WAIT_PRESSURE);
}

static bool proactive_interrupted(void)
{
    return (g_proactive && (__atomic_load_n(&g_o2n_commit.oom_want, __ATOMIC_ACQUIRE) ||
                            __atomic_load_n(&g_burst_busy, __ATOMIC_ACQUIRE))) ||
           ((g_proactive || g_phys_first) &&
            (o2n_card_pending(g_o2n_zram.card) || o2n_restore_lock_wanted()));
}

static void pool_hint(uint64_t hint)
{
    if (hint > PACK_HEADROOM) {
        hint = PACK_HEADROOM;
    }
    uint64_t old = __atomic_load_n(&g_pool_hint, __ATOMIC_RELAXED);
    while (old < hint && !__atomic_compare_exchange_n(&g_pool_hint, &old, hint, false,
                                                    __ATOMIC_RELEASE, __ATOMIC_RELAXED)) {
    }
}

/* Forecast only the missing backing, without charging another GPU allocation
   to the demand window. The supervisor owns the reclaim pass. */
void o2n_pool_reclaim_request(uint64_t shortfall)
{
    pool_hint(shortfall);
    o2n_mem_request(O2N_WAIT_MAP | O2N_WAIT_RESTORE);
    if (o2n_commit_oom_wake()) {
        svcSignalToAddress(&g_o2n_commit.oom_want, SignalType_Signal, 0, 1);
    }
}

void o2n_gpu_forecast(uint64_t bytes)
{
    o2n_gpu_demand_add(&g_gpu_demand, armGetSystemTick(), bytes);
    pool_hint(o2n_pool_margin(bytes));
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
/* Nested ownership is try-only. Restore acquires physical then pause.
   Reclaim acquires the physical owner only after suspension, with no
   wait on contention. The supervisor releases both before file I/O. */
static uint64_t g_pause_lock, g_pause_progress, g_wait_counts[6];
static uint64_t g_gpu_retry_skips;

void o2n_gpu_retry_skipped(void)
{
    __atomic_add_fetch(&g_gpu_retry_skips, 1, __ATOMIC_RELAXED);
}
uint64_t g_o2n_phys_progress;
static uint64_t g_card_start, g_card_done, g_card_last_ns;
static uint64_t g_card_freed;
static uint32_t g_card_io;
static uint32_t g_phys_owner_seq, g_phys_owner_waiters;
static uint64_t g_read_start, g_read_done, g_read_ns, g_read_queue_ns, g_read_publish_ns;
static O2nPressureSample g_pressure_sample;
static O2nReadLatency g_read_latency[2]; /* physical, lazy heap */

__attribute__((target("general-regs-only")))
void o2n_phys_released(void)
{
    __atomic_add_fetch(&g_o2n_phys_progress, 1, __ATOMIC_RELAXED);
    __atomic_store_n(&g_o2n_phys_owner, 0, __ATOMIC_RELEASE);
    if (__atomic_load_n(&g_phys_owner_waiters, __ATOMIC_ACQUIRE)) {
        __atomic_add_fetch(&g_phys_owner_seq, 1, __ATOMIC_RELEASE);
        svcSignalToAddress(&g_phys_owner_seq, SignalType_Signal, 0, -1);
    }
}

/* The exception assembly can release the owner without signaling. A short
   timeout covers that path and a release racing waiter registration. */
__attribute__((target("general-regs-only")))
void o2n_phys_wait(uint64_t tls, uint64_t timeout_ns)
{
    uint64_t start = armGetSystemTick();
    __atomic_add_fetch(&g_phys_owner_waiters, 1, __ATOMIC_ACQ_REL);
    for (;;) {
        uint32_t seq = __atomic_load_n(&g_phys_owner_seq, __ATOMIC_ACQUIRE);
        uint64_t owner = __atomic_load_n(&g_o2n_phys_owner, __ATOMIC_ACQUIRE);
        uint64_t elapsed = armTicksToNs(armGetSystemTick() - start);
        uint64_t wait = o2n_phys_wait_slice(owner, tls, elapsed, timeout_ns);
        if (!wait) {
            break;
        }
        svcWaitForAddress(&g_phys_owner_seq, ArbitrationType_WaitIfEqual, (s32)seq, wait);
    }
    __atomic_sub_fetch(&g_phys_owner_waiters, 1, __ATOMIC_RELEASE);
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
                 "threads=%lu gpu=%lu gpu_retry_skips=%lu restore=%lu io=%lu done=%lu age_ms=%lu last_us=%lu reader=%lu reads=%lu read_us=%lu queue_us=%lu publish_us=%lu pause_target=%lx",
                 READ(g_o2n_commit.oom_want), READ(g_o2n_phys_owner), READ(g_o2n_phys_progress),
                 READ(g_pause_lock), READ(g_pause_progress), READ(g_wait_counts[0]),
                 READ(g_wait_counts[1]), READ(g_wait_counts[2]), READ(g_wait_counts[3]),
                 READ(g_wait_counts[4]), READ(g_gpu_retry_skips), READ(g_wait_counts[5]), io, READ(g_card_done),
                 (unsigned long)(io && start && now > start ? armTicksToNs(now - start) / 1000000 : 0),
                 READ(g_card_last_ns) / 1000, READ(g_read_start), READ(g_read_done),
                 READ(g_read_ns) / 1000, READ(g_read_queue_ns) / 1000, READ(g_read_publish_ns) / 1000,
                 (unsigned long)o2n_gate_pause_target());
#undef READ
}
static bool g_ready;
static bool g_boot_ok = true;
uint32_t g_o2n_reclaim_supervised;
static u64 g_last_pass, g_last_now;
static uint64_t g_last_got; /* given back by the supervisor's last pass */
static uint64_t g_last_cpu_got = RECLAIM_NOW_WORTH; /* zero-page yield, under g_busy */
static u64 g_zero_scan_at;
static uint64_t g_zero_scan_got;
static uint32_t g_refused_told; /* O2N_GATE_REFUSED_* reasons logged */
/* The least free memory seen at a tick (every supervisor tick: 100 ms, 5 ms
   while a freeze profile samples), since the last status line and in the
   run, and the frames presented by then. The reclaim lines only showed it
   at a pass (at most every 2 s). */
static uint64_t g_low_win = UINT64_MAX, g_low_run = UINT64_MAX;
static uint32_t g_low_win_frame, g_low_run_frame;
/* newlib's own figures of the runtime heap (O2N_LAUNCHER_HEAP): what malloc
   has of it now (the first field, arena; the others are mallinfo's) and the
   most it had. mallinfo() itself visits every free block with malloc's lock
   held: not on this thread, which runs above the game's, at every tick. */
extern struct mallinfo __malloc_current_mallinfo;
extern unsigned long __malloc_max_sbrked_mem;
static uint64_t g_heap_logged; /* the most taken at the last log line */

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
       names them), batches deferred for physical ownership, bytes given back. */
    uint64_t own_runs, own_busy, own_not_zero, own_failed, own_skipped, own_refused, own_bytes;
    /* The data finalized pools left (o2n/giveback.h O2nGbKeep): runs given
       back, bytes, nonzero or unavailable runs, stale notes, failed unmaps,
       exclusions, and batches blocked by ownership or incomplete snapshots. */
    uint64_t kept_runs, kept_bytes, kept_changed, kept_busy, kept_failed, kept_skipped,
        kept_refused, kept_locked, kept_stale;
    uint64_t kept_packed; /* reversible saves, separate from verified zeroes */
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

__attribute__((target("general-regs-only")))
static O2nLedgerQuery memory_query(bool kernel)
{
    u64 used = 0, total = 0;
    Result rc = svcGetInfo(&used, kernel ? InfoType_SystemResourceSizeUsed : InfoType_UsedMemorySize,
                           CUR_PROCESS_HANDLE, 0);
    if (!rc) {
        rc = svcGetInfo(&total, kernel ? InfoType_SystemResourceSizeTotal : InfoType_TotalMemorySize,
                        CUR_PROCESS_HANDLE, 0);
    }
    return o2n_ledger_query(total, used, rc);
}

/* Unknown headroom cannot admit a new slab or authorize another pause.
   The supervisor samples explicitly before consuming pressure requests. */
__attribute__((target("general-regs-only")))
static uint64_t free_bytes(void)
{
    return memory_query(false).free_bytes;
}

static bool resource_ready(void)
{
    O2nLedgerQuery q = memory_query(true);
    return q.valid && q.free_bytes > RECLAIM_RESOURCE_SPARE;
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
    return heap_skipped(g_skip, g_skip_words, g_o2n_commit.base, g_o2n_commit.shift, addr);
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
    scan_read_first(&g_o2n_commit, &g_pass_read);
    int result = o2n_safe_all_zero(p, n);
    g_scan.unread += result < 0;
    return result;
}

/* Separate histories for the lazy heap and MapPhysicalMemory. Direct
   mapping bounds the cost. A collision only forces an earlier resample. */
static O2nZeroRegion g_heap_regions[1024], g_own_regions[O2N_ZERO_REGIONS];
static O2nZeroHeat g_zero_heat[4096];
static O2nZeroFeedback g_zero_feedback;
static O2nNetScan g_net_scan; /* sampled and consumed under g_busy */
static uint64_t g_net_throttled, g_net_bypassed;
static PackFree g_pack_free;
static bool g_raw_falling;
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
    int32_t z = o2n_commit_zero_runs(heap, addr, RECLAIM_MIN_PAGES, scan_all_zero, add_run, NULL);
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

/* Runs given back at once are at most this long (the pass reads a run again
   while the game is paused). */
#define OWN_RUN_MAX (16 * OWN_CHUNK)

static uint64_t *g_own_pools, *g_held_own;
static size_t g_own_words;
static bool g_own_on; /* own-memory reclaims, after their self-test */
static uint64_t g_own_lo, g_own_hi, g_own_exclusion_end, g_own_cursor;
static struct {
    uint64_t read, pooled, out, unread, zero, queries;
    uint32_t budget;
    NetDecision net_decision;
} g_own;

static void own_range(void)
{
    u64 alias = 0, size = 0;
    if (R_FAILED(svcGetInfo(&alias, InfoType_AliasRegionAddress, CUR_PROCESS_HANDLE, 0)) ||
        R_FAILED(svcGetInfo(&size, InfoType_AliasRegionSize, CUR_PROCESS_HANDLE, 0)) || !size) {
        return;
    }
    uint64_t hi = alias + size;
    /* Track exclusions across the giveback range, including shared windows.
       The prescan stops before the runtime's side range. */
    uint64_t exclusion_end = g_o2n_gate.lazy ? g_o2n_gate.lazy_b : hi;
    if (g_o2n_gate.lazy) {
        hi = g_o2n_gate.lazy_side ? g_o2n_gate.lazy_side : g_o2n_gate.lazy_b;
    }
    if (g_o2n_zram.arena) {
        hi = g_o2n_zram.arena;
    }
    g_own_lo = (alias + OWN_CHUNK - 1) & ~(OWN_CHUNK - 1);
    g_own_hi = hi & ~(OWN_CHUNK - 1);
    uint64_t max = alias + (uint64_t)O2N_ZRAM_MAX * OWN_CHUNK;
    g_own_exclusion_end = (exclusion_end < max ? exclusion_end : max) & ~(OWN_CHUNK - 1);
    if (g_own_hi > g_own_exclusion_end) {
        g_own_hi = g_own_exclusion_end;
    }
    if (g_own_hi <= g_own_lo) {
        g_own_lo = g_own_hi = g_own_exclusion_end = 0;
    }
}

static void add_span(void *ctx, uint64_t addr, uint64_t size)
{
    if (ctx) {
        skip_range(NULL, addr, size);
    }
    own_mark(g_own_pools, g_own_lo, g_own_exclusion_end, addr, size);
}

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

/* During discovery this scratch bitmap is available for sparse pool
   hints. The pause clears it and repopulates it with in-flight SVCs. */
static void cold_span(uint64_t addr, uint64_t size)
{
    /* Two partial pools sharing a chunk can never authorize its eviction. */
    uint64_t skip = (-addr) & (OWN_CHUNK - 1);
    if (size > skip && addr <= UINT64_MAX - skip) {
        own_mark(g_held_own, g_own_lo, g_own_hi, addr + skip, (size - skip) & ~(OWN_CHUNK - 1));
    }
}

static void own_spans(bool prescan)
{
    if (g_own_words) {
        memset(g_own_pools, 0, g_own_words * sizeof(uint64_t));
    }
    o2n_nvn_pool_spans(add_span, prescan ? NULL : g_skip);
    if (prescan && g_allow_hint) {
        uint64_t until = __atomic_load_n(&g_reuse_until, __ATOMIC_ACQUIRE);
        if (until > armGetSystemTick()) {
            uint64_t addr = __atomic_load_n(&g_reuse_addr, __ATOMIC_RELAXED);
            uint64_t size = __atomic_load_n(&g_reuse_size, __ATOMIC_RELAXED);
            if (until == __atomic_load_n(&g_reuse_until, __ATOMIC_ACQUIRE)) {
                own_mark(g_own_pools, g_own_lo, g_own_exclusion_end, addr, size);
            }
        }
    }
}

static bool in_spans(uint64_t addr, uint64_t size)
{
    return own_marked(g_own_pools, g_own_lo, g_own_exclusion_end, addr, size);
}

/* 1 if the chunk reads all zero, 0 if not, -1 if a page could not be read. */
static int own_chunk_zero(uint64_t addr)
{
    scan_read_first(&g_o2n_commit, &g_pass_read);
    int z = 1;
    for (uint64_t off = 0; off < OWN_CHUNK && z == 1; off += OWN_PAGE) {
        z = o2n_safe_all_zero((const void *)(uintptr_t)(addr + off), OWN_PAGE);
    }
    return z;
}

/* With own-memory reclaims: consecutive all-zero chunks become runs of at most
   OWN_RUN_MAX for the pass, while there is room and the pass wants more. */
static uint64_t g_own_run, g_own_run_size, g_own_unlisted;

static void own_run_end(void)
{
    if (!g_own_run_size) {
        return;
    }
    if (g_run_bytes < g_scan.want) {
        if (g_nruns < RECLAIM_MAX_RUNS) {
            add_run(NULL, g_own_run, g_own_run_size);
        } else if (!g_own_unlisted) {
            g_own_unlisted = g_own_run;
        }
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
static uint32_t g_scan_epoch;
static O2nReclaimPlan g_batch_plan;
static uint32_t g_sparse[512], g_sparse_cursor;
static unsigned g_sparse_n, g_sparse_seen;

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
        Result rc = svcQueryMemory(&mi, &pi, at);
        if (R_FAILED(rc) || mi.addr + mi.size <= at) {
            return to;
        }
        uint64_t bend = mi.addr + mi.size < to ? mi.addr + mi.size : to;
        if (mi.type == MemType_Heap && mi.perm == Perm_Rw &&
            mi.attr == 0) {
            uint64_t c = (at + OWN_CHUNK - 1) & ~(OWN_CHUNK - 1);
            for (; c + OWN_CHUNK <= bend; c += OWN_CHUNK) {
                if (!*budget || expired(g_scan_until) || proactive_interrupted()) {
                    return c;
                }
                (*budget)--;
                if (in_spans(c, OWN_CHUNK)) {
                    g_own.pooled += OWN_CHUNK;
                    bool sparse = own_marked(g_held_own, g_own_lo, g_own_exclusion_end,
                                             c, OWN_CHUNK);
                    if (!g_phys_first && g_candidates_n < RECLAIM_SCAN_CHUNKS &&
                        !o2n_gb_is_out(&g_o2n_gb, c) &&
                        (sparse ? !g_sparse_n : (o2n_gpu_cold_pressure(true, free_bytes()) &&
                                                  o2n_nvn_gpu_cold_target(c, OWN_CHUNK)))) {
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
                if (g_phys_first) {
                    /* This slice only packs. The paused save can recognize
                       zero chunks itself, so avoid a redundant zero scan. */
                    if (g_candidates_n < RECLAIM_SCAN_CHUNKS) {
                        g_candidates[g_candidates_n++] = c;
                    }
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

/* Service passes always have an urgent plan. Keep supervisor-only forecasts
   out of those paths, and leave all physical-first slices independent. */
static NetDecision own_net_budget(uint32_t *budget, uint64_t *queries)
{
    if (g_pass_failed || g_batch_plan.tier >= O2N_SCHED_URGENT || g_urgent || g_phys_first ||
        g_zero_pressure || g_pack_burst || g_proactive) {
        return NET_BYPASS;
    }
    bool urgent = __atomic_load_n(&g_live_tier, __ATOMIC_ACQUIRE) >= O2N_SCHED_URGENT ||
                  __atomic_load_n(&g_o2n_commit.oom_want, __ATOMIC_ACQUIRE);
    bool falling = g_raw_falling || g_pack_free.rate[0] >= O2N_NET_DROP_MIB_S ||
                   g_pack_free.rate[1] >= O2N_NET_DROP_MIB_S || g_pack_free.rate[2] >= O2N_NET_DROP_MIB_S;
    uint64_t now = armGetSystemTick();
    bool forecast = g_pack_free.predict || (now < g_pool_until && g_pool_margin) ||
                    __atomic_load_n(&g_pool_hint, __ATOMIC_ACQUIRE);
    return net_scan_budget(&g_net_scan, now / 19200, free_bytes(), g_urgent_below,
                           g_pass_failed, urgent, falling, forecast,
                           __atomic_load_n(&g_o2n_gb.reclaimed, __ATOMIC_RELAXED),
                           __atomic_load_n(&g_o2n_gb.taken, __ATOMIC_RELAXED), budget, queries);
}

static void own_scan(void)
{
    g_sparse_n = g_sparse_seen = 0;
    g_candidates_n = 0;
    g_own_run_size = g_own_unlisted = 0;
    memset(&g_own, 0, sizeof(g_own));
    if (!g_own_hi) {
        return;
    }
    g_scan_epoch = g_o2n_gb.life ? __atomic_load_n(&g_o2n_gb.life->serial, __ATOMIC_ACQUIRE) : 0;
    memset(g_held_own, 0, g_own_words * sizeof(uint64_t));
    o2n_nvn_cold_spans(cold_span);
    if (g_batch_plan.budget[O2N_SCHED_GPU] &&
        o2n_reclaim_sparse_first(g_batch_plan.tier, free_bytes(), g_urgent_below) &&
        !proactive_interrupted() && !expired(g_scan_until)) {
        const O2nGiveback *gb = &g_o2n_gb;
        const uint64_t *out = gb->base == g_own_lo && gb->size >= g_own_hi - g_own_lo
                                  ? gb->bits : NULL;
        g_sparse_n = sparse_list(g_held_own, out, (g_own_hi - g_own_lo) >> O2N_GB_SHIFT,
                                 g_sparse_cursor, g_sparse, O2N_ARRAY_SIZE(g_sparse));
    }
    own_spans(true);
    /* A bounded emergency slice can finish early enough for kept data.
       The cursor continues in the next pass, just as in a normal scan. */
    uint64_t query_limit;
    uint32_t budget = own_scan_budget(&g_zero_feedback, g_scan_until != 0, g_zero_pressure,
                                      g_pass_failed, &query_limit);
    if (g_scan_until && g_phys_first) {
        /* Search up to 64 MiB independently of zero-scan miss history.
           The deadline and query cap still bound fragmented mappings. */
        budget = 1024;
        query_limit = budget / 4;
    } else if (g_scan_until && !g_pass_failed && o2n_pack_tight(free_bytes())) {
        /* The time limit still bounds the scan, even with fragmented maps. */
        budget *= 2;
        if (query_limit != UINT64_MAX) {
            query_limit *= 2;
        }
    }
    g_own.net_decision = own_net_budget(&budget, &query_limit);
    g_own.budget = budget;
    g_net_throttled += g_own.net_decision == NET_THROTTLED;
    g_net_bypassed += g_own.net_decision == NET_BYPASS;
    uint64_t start = g_own_cursor >= g_own_lo && g_own_cursor < g_own_hi ? g_own_cursor : g_own_lo;
    uint64_t at = own_scan_part(start, g_own_hi, &budget, query_limit);
    if (at >= g_own_hi && budget && start > g_own_lo) {
        at = own_scan_part(g_own_lo, start, &budget, query_limit);
    }
    own_run_end();
    if (!g_pass_failed && !g_phys_first) {
        o2n_zero_feedback(&g_zero_feedback, g_own.read - g_own.unread, g_own.zero);
    }
    /* Continue discovery for compression after filling the zero list.
       Resume the next prescan at the first run excluded by list capacity. */
    g_own_cursor = g_own_unlisted ? g_own_unlisted : (at >= g_own_hi ? g_own_lo : at);
}

/* Mark SVC ranges in the heap and own-memory exclusions while paused. */
static void held_range(void *ctx, uint64_t addr, uint64_t size)
{
    skip_range(ctx, addr, size);
    own_mark(g_held_own, g_own_lo, g_own_exclusion_end, addr, size);
}

static bool held_by_svc(uint64_t addr, uint64_t size)
{
    return own_marked(g_held_own, g_own_lo, g_own_exclusion_end, addr, size);
}

static void scan_begin(uint64_t want)
{
    g_scan_pass++;
    g_nruns = 0;
    g_run_bytes = 0;
    g_scan.want = want;
}

/* Runs of zero pages outside the pools, while the game runs (a page may be
   written after this; the pass checks again with the page read-only). Goes
   on from where the last one stopped. */
static void prescan_split(uint64_t want, uint64_t own_slice_ns, bool heap_zero)
{
    memset(&g_scan, 0, sizeof(g_scan));
    scan_begin(want);
    g_block_lo = g_block_hi = 0; /* the memory map changed since the last prescan */
    if (heap_zero) {
        memset(g_skip, 0, g_skip_words * sizeof(uint64_t));
        o2n_nvn_pool_spans(skip_range, NULL);
        o2n_commit_scan(&g_o2n_commit, &g_cursor, scan_chunk, NULL);
    }
    g_first_own_run = g_nruns;
    if (own_slice_ns && heap_zero) {
        g_stat.prescan_budget_yields += expired(g_scan_until);
        g_scan_until = armGetSystemTick() + armNsToTicks(own_slice_ns);
    }
    own_scan();
    scan_read_finish(&g_o2n_commit);
    if (own_slice_ns) {
        g_stat.prescan_budget_yields += expired(g_scan_until);
    }
}

static void log_scan(void)
{
    if (g_o2n_gfx.diagnostics) {
        uint64_t covered = g_own.read + g_own.pooled + g_own.out;
        static const char *const decisions[] = {"full", "throttled", "bypass"};
        O2N_INFO("memory reclaim: own scan_budget %lu KiB scan_covered %lu KiB including "
                 "skips, actually_reclaimed %lu KiB (last pass, all sources) m12=%s",
                 (unsigned long)((g_own.budget * OWN_CHUNK) >> 10),
                 (unsigned long)(covered >> 10), (unsigned long)(g_last_got >> 10),
                 decisions[g_own.net_decision]);
    }
    O2N_INFO("memory reclaim: last scan read %lu chunks (%lu in NVN pools passed over; %lu pages "
             "not mapped or not readable, %lu memory queries): %lu MiB in all-zero pages, %lu "
             "MiB of them in %u runs of %u pages or more (wanted %lu MiB)",
             (unsigned long)g_scan.chunks, (unsigned long)g_scan.pooled,
             (unsigned long)g_scan.unread, (unsigned long)g_scan.queries,
             (unsigned long)((g_scan.zero_pages * O2N_COMMIT_PAGE) >> 20),
             (unsigned long)(g_run_bytes >> 20), g_nruns, RECLAIM_MIN_PAGES,
             (unsigned long)(g_scan.want >> 20));
    if (g_own.read || g_own.pooled || g_own.out) {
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
                 "%lu in a pool or named by an SVC, %lu batches deferred for a busy physical "
                 "owner); %lu chunks touched and mapped again so far (all give-backs)",
                 (unsigned long)(g_stat.own_bytes >> 20), (unsigned long)g_stat.own_runs,
                 (unsigned long)g_stat.own_busy, (unsigned long)g_stat.own_not_zero,
                 (unsigned long)g_stat.own_failed, (unsigned long)g_stat.own_skipped,
                 (unsigned long)g_stat.own_refused,
                 (unsigned long)__atomic_load_n(&g_o2n_gb.faults, __ATOMIC_RELAXED));
        if (g_stat.kept_packed) {
            O2N_INFO("memory reclaim: finalized pools packed=%lu KiB (reversible)",
                     (unsigned long)(g_stat.kept_packed >> 10));
        }
        if (g_stat.kept_runs || g_stat.kept_changed || g_stat.kept_busy || g_stat.kept_failed ||
            g_stat.kept_refused || g_stat.kept_locked || g_stat.kept_reused_left || g_stat.kept_stale) {
            O2N_INFO_LONG("memory reclaim: data finalized pools left: %lu MiB given back in all "
                          "(%lu zero runs; "
                          "%lu retired to preserve reused data; "
                          "%lu nonzero runs, %lu stale notes, %lu runs with "
                          "unavailable backing or protection, %lu failed unmaps, %lu passed over in "
                          "a live pool or named by an SVC, %lu batches that could not check "
                          "them, %lu that found the list busy)",
                          (unsigned long)(g_stat.kept_bytes >> 20),
                          (unsigned long)g_stat.kept_runs,
                          (unsigned long)g_stat.kept_reused_left,
                          (unsigned long)g_stat.kept_changed, (unsigned long)g_stat.kept_stale,
                          (unsigned long)g_stat.kept_busy, (unsigned long)g_stat.kept_failed,
                          (unsigned long)g_stat.kept_skipped, (unsigned long)g_stat.kept_refused,
                          (unsigned long)g_stat.kept_locked);
        }
    }
}

static bool plain(uint64_t addr, uint64_t size)
{
    if (!size || size > UINT64_MAX - addr) {
        return false;
    }
    uint64_t end = addr + size;
    while (addr < end) {
        MemoryInfo mi;
        u32 pi;
        if (R_FAILED(svcQueryMemory(&mi, &pi, addr)) ||
            (mi.type != MemType_Heap &&
             !(mi.type == MemType_ModuleCodeMutable && o2n_heap_inside(addr, end - addr))) ||
            mi.perm != Perm_Rw || mi.attr || mi.addr > addr || mi.size > UINT64_MAX - mi.addr ||
            mi.addr + mi.size <= addr) {
            return false;
        }
        addr = mi.addr + mi.size;
    }
    return true;
}

static uint32_t protect(uint64_t addr, uint64_t size, bool writable)
{
    uint32_t rc = svcSetMemoryPermission((void *)(uintptr_t)addr, size, writable ? Perm_Rw : Perm_R);
    if (rc && writable) {
        O2N_ERR("memory reclaim: restoring read/write on 0x%lx+0x%lx failed: 0x%x",
                (unsigned long)addr, (unsigned long)size, rc);
        o2n_gate_stop_what(o2n_commit_rc_waits(rc) ? O2N_STOP_MEMORY : O2N_STOP_CRASH,
                           rc, addr, 0, "reclaim permission rollback failed");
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

static const O2nReclaimOps k_ops = {plain, protect, o2n_heap_unmap, plain_all_zero};

static RefaultTable g_refault_own, g_refault_lazy;

static uint32_t refault_ms(void)
{
    return (uint32_t)(armGetSystemTick() / 19200);
}

/* The all-ones slab number encodes a pending raw write still in RAM.
   Match the restore path's from_card test in zram_pool.c. */
static bool own_on_sd(const O2nZramPage *page)
{
    return page->slab >= O2N_ZRAM_SLABS && page->slab != 1023u;
}

static void own_saved(uint64_t addr)
{
    O2nZram *z = &g_o2n_zram;
    uint32_t idx = (addr - z->base) >> O2N_GB_SHIFT;
    refault_saved(&g_refault_own, idx, refault_ms(), own_on_sd(&z->pages[idx]));
}

/* Called under the physical owner. Match the restore cooldown, never a
   rejected store or a freshly tracked mapping (zram_pool.c page flags). */
static O2nHotDecision own_observe(RefaultEntry *e, uint32_t ms, uint64_t left, bool candidate)
{
    O2nZram *z = &g_o2n_zram;
    if (!e || !z->pages || e->id > z->count) {
        return O2N_HOT_ALLOW;
    }
    O2nZramPage *p = &z->pages[e->id - 1];
    if (p->bytes) {
        e->sd = own_on_sd(p);
        return O2N_HOT_ALLOW;
    }
    enum { COOL = 4, REJECT = 32, NEW_PAGE = 64 };
    if (e->age == O2N_AGE_COUNT) {
        e->tag = p->tag;
    }
    if (!p->heat || p->tag != e->tag || (p->flags & (REJECT | NEW_PAGE)) ||
        (e->age == O2N_AGE_COUNT && !(p->flags & COOL))) {
        e->id = 0;
        return O2N_HOT_ALLOW;
    }
    return refault_resident(&g_refault_own, e, ms, left, candidate && g_pass_failed, candidate);
}

static O2nHotDecision own_guard(uint64_t addr, uint64_t left)
{
    O2nZram *z = &g_o2n_zram;
    uint64_t idx = (addr - z->base) >> O2N_GB_SHIFT;
    if (idx >= z->count) {
        return O2N_HOT_ALLOW;
    }
    uint32_t ms = refault_ms();
    RefaultEntry *e = refault_slot(&g_refault_own, idx, ms, false);
    return own_observe(e, ms, left, true);
}

bool o2n_reclaim_lazy_held(uint64_t idx, uint64_t left)
{
    uint32_t ms = refault_ms();
    RefaultEntry *e = refault_slot(&g_refault_lazy, idx, ms, false);
    if (!e || o2n_commit_zrec(&g_o2n_commit, idx)) {
        return false;
    }
    O2nHotDecision decision = refault_resident(&g_refault_lazy, e, ms,
                                              left == UINT64_MAX ? free_bytes() : left,
                                              g_pass_failed, true);
    if (decision == O2N_HOT_BYPASS) {
        o2n_lzram_clear_refault_skip(idx);
    }
    return decision == O2N_HOT_HOLD;
}

/* A zero run can span several physical chunks. Keep the whole run if
   splitting it would invalidate a finalized-pool note. */
static bool guarded_run(uint64_t addr, uint64_t size, bool own)
{
    O2nCommit *c = &g_o2n_commit;
    uint64_t base = own ? g_o2n_zram.base : c->base;
    unsigned shift = own ? O2N_GB_SHIFT : c->shift;
    if (!size || addr < base || (own ? !g_o2n_zram.map : !__atomic_load_n(&c->zrec, __ATOMIC_ACQUIRE))) {
        return false;
    }
    uint32_t ms = refault_ms();
    uint64_t last = (addr - base + size - 1) >> shift;
    for (uint64_t idx = (addr - base) >> shift; idx <= last; idx++) {
        if (!own) {
            if (o2n_reclaim_lazy_held(idx, UINT64_MAX)) {
                return true;
            }
            continue;
        }
        RefaultEntry *e = refault_slot(&g_refault_own, idx, ms, false);
        if (!e) {
            continue;
        }
        if (own_observe(e, ms, free_bytes(), true) == O2N_HOT_HOLD) {
            return true;
        }
    }
    return false;
}

/* Bounded sampling. Candidate checks also observe returns between ticks.
   The tier is the last observed location before the record disappeared. */
static void refault_poll(bool own, uint64_t tick_ms, uint64_t left)
{
    uint32_t ms = refault_ms();
    O2nCommit *c = &g_o2n_commit;
    if (__atomic_load_n(&c->zrec, __ATOMIC_ACQUIRE)) {
        for (unsigned i = 0; i < 1024; i++) {
            RefaultEntry *e = &g_refault_lazy.slots[g_refault_lazy.cursor++ % REFAULT_SLOTS];
            if (!e->id) {
                continue;
            }
            uint32_t idx = e->id - 1;
            uint32_t rec = o2n_commit_zrec(c, idx);
            if (rec == O2N_ZREC_BUSY) {
                continue;
            }
            if (rec) {
                e->sd = o2n_heap_card_record(rec);
            } else if (o2n_commit_mapped(c, c->base + ((uint64_t)idx << c->shift)) &&
                       !o2n_commit_has_holes(c, c->base + ((uint64_t)idx << c->shift))) {
                refault_resident(&g_refault_lazy, e, ms, 0, false, false);
            } else {
                refault_retire(&g_refault_lazy, e);
            }
        }
    }
    if (own && g_o2n_zram.map && o2n_gb_try_reclaim(&g_o2n_phys_owner)) {
        o2n_net_sample(&g_net_scan, (O2nNetSample){
            .ms = tick_ms, .free_bytes = left,
            .reclaimed = __atomic_load_n(&g_o2n_gb.reclaimed, __ATOMIC_RELAXED),
            .restored = __atomic_load_n(&g_o2n_gb.taken, __ATOMIC_RELAXED),
            .saves = g_o2n_zram.heat_stats.cold_saves, .fast = g_o2n_zram.fast_refaults_30s,
        });
        for (unsigned i = 0; i < 1024; i++) {
            RefaultEntry *e = &g_refault_own.slots[g_refault_own.cursor++ % REFAULT_SLOTS];
            if (e->id) {
                own_observe(e, ms, 0, false);
            }
        }
        o2n_phys_released();
    }
}

/* With the game paused, verify finalized-pool zeroes from run *next until
   reaching want or the pause budget. Keep notes for live overlaps and
   failed unmaps. Retire notes for reused, nonzero, or unavailable memory.
   Return 1 if runs remain, 2 if the keep lock is busy, -1 on interruption. */
static int kept_batch(uint32_t *next, int64_t want, int64_t *got, u64 t0, uint64_t pause_ns)
{
    if (!o2n_nvn_kept_trylock()) {
        g_stat.kept_locked++;
        return 2;
    }
    O2nGbKeep *k = &g_o2n_gb_keep;
    uint32_t i = *next;
    int more = 0;
    O2nZram *z = &g_o2n_zram;
    bool compress = z->map && !z->disabled && tight_kept(free_bytes());
    while (i < k->n && *got < want) {
        const O2nGbKept e = k->e[i];
        if (o2n_gb_kept_reused(k, &g_o2n_gb, e.addr, e.size)) {
            /* Preserve the existing per-chunk reuse bits. */
            g_stat.kept_reused_left++;
            o2n_gb_keep_remove(k, &g_o2n_gb, i);
        } else if (in_spans(e.addr, e.size) || held_by_svc(e.addr, e.size) ||
                   __atomic_load_n(&z->publishing_pools, __ATOMIC_ACQUIRE) ||
                   o2n_zram_device_pinned(z, e.addr, e.size) || guarded_run(e.addr, e.size, true)) {
            g_stat.kept_skipped++;
            i++;
        } else {
            bool valid = o2n_gb_kept_current(&g_o2n_gb, &e, e.addr, e.size) &&
                         o2n_gb_kept_valid(k, &g_o2n_gb, e.addr, e.size);
            g_stat.kept_stale += !valid;
            /* An unchanged hash cannot establish that later pools will not
               use the data again. Verify zeroes under read-only protection. */
            O2nGbKeptZero r = o2n_gb_reclaim_kept_zero(k, &g_o2n_gb, &e, &k_ops);
            if (r.bytes) {
                *got += (int64_t)r.bytes;
                g_stat.kept_runs++;
                g_stat.kept_bytes += r.bytes;
                o2n_nvn_kept_given(r.bytes);
            }
            if (r.result == O2N_RECLAIM_RESTORE_FAILED) {
                g_stat.kept_failed++;
                more = -1;
                break;
            }
            if (compress && valid && r.result == O2N_RECLAIM_NOT_ZERO) {
                uint16_t now = o2n_zram_seconds();
                uint64_t off = 0;
                for (; off < e.size && *got < want; off += OWN_CHUNK) {
                    if (armTicksToNs(armGetSystemTick() - t0) >= pause_ns ||
                        o2n_card_pending(z->card)) {
                        break;
                    }
                    uint64_t a = e.addr + off;
                    uint64_t slabs = z->slabs;
                    if (z->card) {
                        o2n_card_raw_mode(z->card, free_bytes(), g_pass_failed);
                    }
                    O2nReclaimResult saved = o2n_zram_save_kept(z, &g_o2n_gb, k, a, now, &k_ops);
                    if (z->card) {
                        z->card->raw_emergency = false;
                    }
                    uint64_t released = saved == O2N_RECLAIM_DONE ? OWN_CHUNK : 0;
                    if (released && o2n_zram_out(z, a)) {
                        own_saved(a);
                        g_stat.kept_packed += released;
                    }
                    *got += reclaim_delta(released, slabs, z->slabs);
                    if (saved == O2N_RECLAIM_RESTORE_FAILED) {
                        g_stat.kept_failed++;
                        more = -1;
                        goto unlock;
                    }
                }
                if (off < e.size) {
                    o2n_gb_keep_consume(k, &g_o2n_gb, i, off);
                    if (*got < want) {
                        more = off && !o2n_card_pending(z->card) ? 1 : -1;
                    }
                    break;
                }
            }
            if (r.result == O2N_RECLAIM_FAILED) {
                g_stat.kept_failed++;
                i++;
            } else if (!compress && valid && r.result == O2N_RECLAIM_NOT_ZERO &&
                       z->map && !z->disabled) {
                /* A zero-only pass cannot retire the only proof that a
                   pool-only pin can be released under tighter pressure. */
                i++;
            } else {
                g_stat.kept_changed += r.result == O2N_RECLAIM_NOT_ZERO;
                g_stat.kept_busy += valid && r.result == O2N_RECLAIM_BUSY;
                o2n_gb_keep_remove(k, &g_o2n_gb, i);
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
    while (at < end && resource_ready()) {
        if (yield_to_restore(false) || !o2n_pause_try()) {
            break;
        }
        u64 t0 = armGetSystemTick();
        PausedGame game;
        bool ok = R_SUCCEEDED(pause_game(&game));
        Run range = {at, end - at};
        ok = ok && o2n_gate_inflight(check_pool_hold, &range) && range.size;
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
    uint64_t addr, hash, gpu_target;
    uint32_t serial;
    uint16_t stamp;
} g_cold[COLD_MAX];
static unsigned g_head, g_count, g_old, g_seen, g_cold_limit, g_raw_retained;
static O2nRawSpill g_raw_spill;
static unsigned g_raw_rate;
static bool g_raw_adaptive = true;
static bool g_raw_thrash; /* pack policy published under the physical owner */
static O2nMemCounters g_mem_prev;
static int64_t g_net;
/* Physical and zero batches are serialized by g_busy. The supervisor
   owns the tick plan, including the independent writer and lazy slice. */
static O2nReclaimSched g_pack_sched, g_tick_sched;
static O2nReclaimPlan g_tick_plan, g_last_plan;
static bool g_pack_deferred;
static bool card_raw_ready(void);
static void card_flush_raw(void);
static bool cold_raw_pressure(uint64_t left, bool urgent);

static uint64_t sd_read_ticks(void)
{
    uint64_t ticks = 0;
    for (unsigned i = 0; i < O2N_CARDQ_KINDS; ++i) {
        ticks += __atomic_load_n(&g_o2n_cardq.read_ticks[i], __ATOMIC_RELAXED);
    }
    return ticks;
}

static O2nRawWindows g_raw_windows;

/* Under the physical owner. Keep a short read-load sample as well as the
   sustained pack-policy signal. Check live demand separately at admission. */
static O2nRawPressure raw_pressure(O2nZram *z, bool urgent)
{
    static uint64_t from, prev_ticks, prev_write, prev_incomp, prev_packs, prev_young;
    static uint64_t stage_residence_us;
    static unsigned read_pct, churn_pct, write_pct;
    static bool backlog, io_valid, read_stalled;
    uint64_t ms = armGetSystemTick() / 19200;
    if (!from || ms - from >= O2N_RAW_WINDOW_MS) {
        uint64_t ticks = sd_read_ticks();
        uint64_t writes = __atomic_load_n(&g_o2n_cardq.piece_ticks, __ATOMIC_RELAXED);
        uint64_t packs = z->heat_stats.cold_saves, young = z->fast_refaults_30s;
        /* Sample the oldest live stage once per window. Leave M08's
           publication histogram and interval maxima to the logger. */
        const O2nZramCard *c = z->card;
        stage_residence_us = 0;
        if (c->raw_pending && c->read_clock) {
            uint64_t now = c->read_clock(), oldest = now;
            for (unsigned i = 0; i < o2n_zram_raw_slots(c); ++i) {
                if (c->raw_stamp[i] && c->raw_stamp[i] < oldest) {
                    oldest = c->raw_stamp[i];
                }
            }
            stage_residence_us = armTicksToNs(now - oldest) / 1000;
        }
        bool fresh = o2n_raw_io_fresh(from, ms);
        bool prior_busy = io_valid && read_pct >= 10;
        io_valid = fresh;
        if (from) {
            write_pct = o2n_pack_percent(o2n_mem_diff(writes, prev_write), (ms - from) * 19200);
            read_pct = o2n_pack_percent(o2n_mem_diff(ticks, prev_ticks), (ms - from) * 19200);
            read_stalled = fresh && prior_busy && read_pct >= 10;
            uint64_t saved = o2n_mem_diff(packs, prev_packs);
            churn_pct = saved >= O2N_PACK_CHURN_MIN ?
                        o2n_pack_percent(o2n_mem_diff(young, prev_young), saved) : 0;
        }
        prev_packs = packs;
        prev_young = young;
        backlog = z->incomp_chunks != prev_incomp;
        prev_incomp = z->incomp_chunks;
        prev_ticks = ticks;
        prev_write = writes;
        from = ms;
    }
    return (O2nRawPressure){
        .manual_rate = g_raw_rate, .adaptive = g_raw_adaptive, .falling = g_raw_falling,
        .io_valid = io_valid, .read_stalled = read_stalled, .write_pct = write_pct,
        .stage_residence_us = stage_residence_us,
        .recent_read_wait = o2n_cardq_recent_wait(
            __atomic_load_n(&g_o2n_cardq.slow_demand_tick, __ATOMIC_ACQUIRE), armGetSystemTick()),
        .urgent = urgent || g_batch_plan.tier >= O2N_SCHED_URGENT,
        .backlog = backlog || z->incomp_chunks != prev_incomp,
        .thrash = g_raw_thrash || z->heat_stats.protect, .read_pct = read_pct, .churn_pct = churn_pct,
    };
}

static O2nRawPlan raw_plan(O2nRawPressure p, const O2nZramCard *c, uint64_t left)
{
    p.free_bytes = left;
    p.elevated = cold_raw_pressure(left, false);
    p.pending = o2n_card_pending(c) || __atomic_load_n(&g_o2n_cardq.readers, __ATOMIC_ACQUIRE);
    p.pending |= __atomic_load_n(&g_o2n_cardq.sync_readers, __ATOMIC_ACQUIRE) != 0;
    p.sd_qdepth = c->raw_pending;
    o2n_card_raw_capacity(c, &p);
    O2nRawPlan plan = o2n_card_raw_plan(c, p);
    if (p.adaptive && !plan.manual && !p.queue_full) {
        o2n_raw_sd_pressure(&p);
        /* Live swap demand is counted at admission. Avoid charging both
           causes or counting a permitted emergency write as a rejection. */
        if (p.sd_congested_read) {
            if (!o2n_card_pending(c)) {
                g_o2n_zram.raw_rejected[O2N_RAW_BLOCK_READ]++;
            }
        } else if (p.io_valid && p.sd_congested_write) {
            g_o2n_zram.raw_rejected[O2N_RAW_BLOCK_WRITE]++;
        }
    }
    o2n_raw_window_plan(&g_raw_spill, &g_raw_windows, plan, armGetSystemTick() / 19200);
    return plan;
}

static O2nReclaimPlan schedule(O2nReclaimSched *sched, uint64_t left, bool fall,
                               bool urgent, bool oom, unsigned ready)
{
    O2nReclaimTier tier = o2n_reclaim_sched_tier(left, fall, urgent, oom);
    return o2n_reclaim_sched_plan(sched, tier, ready, UINT32_MAX);
}

static bool sparse_pending(void)
{
    return g_sparse_seen < g_sparse_n && g_batch_plan.budget[O2N_SCHED_GPU];
}

static bool pack_pending(void)
{
    return sparse_pending() || g_old || (g_seen < g_candidates_n && g_count < g_cold_limit);
}

static bool zram_batch(uint64_t want, u64 t0, uint64_t budget)
{
    O2nZram *z = &g_o2n_zram;
    uint16_t now = o2n_zram_seconds();
    /* A failed map can require immediate packing above the free watermark. */
    bool urgent = g_urgent || g_pass_failed;
    O2nRawPressure pressure_raw = z->card ? raw_pressure(z, urgent) : (O2nRawPressure){0};
    uint64_t left = free_bytes();
    bool ok = true;
    static unsigned turn; /* carry fairness across short pauses under g_busy */
    while (!z->disabled && pack_pending() && !proactive_interrupted() &&
           g_net < (int64_t)want && armTicksToNs(armGetSystemTick() - t0) < budget) {
        /* Give ordinary samples every fourth contested turn. */
        bool ordinary = g_old || (g_seen < g_candidates_n && g_count < g_cold_limit);
        bool priority = sparse_pending() && (!ordinary || ++turn % 4 != 0);
        bool revisit = !priority && g_old != 0;
        unsigned sample = g_head;
        uint64_t a, hash = 0, old_target = 0;
        uint32_t old_serial = 0;
        uint16_t stamp = now;
        if (priority) {
            uint32_t chunk = g_sparse[g_sparse_seen++];
            g_sparse_cursor = chunk + 1;
            a = g_own_lo + (uint64_t)chunk * OWN_CHUNK;
        } else if (revisit) {
            a = g_cold[g_head].addr;
            hash = g_cold[g_head].hash;
            old_target = g_cold[g_head].gpu_target;
            old_serial = g_cold[g_head].serial;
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
        O2nPhysLife *life = g_o2n_gb.life;
        uint32_t serial = o2n_phys_latest(life, a, OWN_CHUNK);
        if (life && !serial) {
            life->unknown++;
            continue;
        }
        bool sparse = false;
        bool pooled = in_spans(a, OWN_CHUNK);
        if (g_phys_first && pooled) {
            if (revisit && old_target && old_serial == serial) {
                /* Leave the GPU sample for a pass that can revalidate it. */
                g_cold[(g_head + g_count++) % COLD_MAX] = g_cold[sample];
            }
            continue;
        }
        uint64_t target = pooled ? o2n_nvn_physical_target(a, left, serial, &sparse) : 0;
        if (priority && !sparse) {
            continue; /* stale hint: never promote an ordinary page */
        }
        if (revisit ? (old_serial != serial || old_target != target) : serial > g_scan_epoch) {
            if (life) {
                life->stale++;
            }
            continue; /* rediscover a new allocation even if its bytes match */
        }
        bool cold_gpu = target != 0;
        if ((!cold_gpu && (o2n_zram_pinned(z, a) || pooled)) ||
            held_by_svc(a, OWN_CHUNK) ||
            o2n_gb_kept_check(&g_o2n_gb_keep, &g_o2n_gb, a, OWN_CHUNK) ||
            o2n_gb_kept_reused(&g_o2n_gb_keep, &g_o2n_gb, a, OWN_CHUNK)) {
            heat->samples[O2N_HEAT_PINNED]++;
            continue;
        }
        /* A drained GPU pool cannot vouch for another device's DMA pin. */
        if (cold_gpu && !o2n_zram_retire_pool_pin(z, a)) {
            heat->samples[O2N_HEAT_PINNED]++;
            continue;
        }
        o2n_card_raw_mode(z->card, left, urgent);
        bool raw_pressure_now = z->card && cold_raw_pressure(left, urgent);
        bool sample_raw = raw_pressure_now && o2n_card_raw_room_mode(z->card, g_raw_rate != 0);
        bool known_raw = raw_pressure_now && o2n_zram_rejected(z, a, now);
        if (known_raw && !sample_raw) {
            o2n_raw_reject(z->raw_rejected, o2n_card_raw_pair(z->card) ?
                           O2N_RAW_CARD : O2N_RAW_BLOCK_PAIRS);
        }
        O2nHotDecision guard = own_guard(a, left);
        bool emergency = own_hot_emergency(left, g_pass_failed, g_batch_plan.tier);
        bool urgent_victim = emergency || guard == O2N_HOT_BYPASS;
        bool pressure = urgent || urgent_victim || left < g_urgent_below || g_batch_plan.tier >= O2N_SCHED_URGENT;
        uint32_t floor = o2n_zram_age_floor(g_steady_cold, left, pressure);
        bool bypass = o2n_zram_age_bypass(left, pressure);
        uint32_t idx = (uint32_t)((a - z->base) >> O2N_GB_SHIFT);
        /* The sampled guard can first observe a restore seconds late. For
           known fast returns use the page's actual restore time instead. */
        unsigned streak = z->pages[idx].fast_streak;
        bool accelerated = urgent || bypass || priority ||
                           (g_pack_burst && !g_age_pressure && !(g_heat_safe && heat->protect));
        bool skip_age = o2n_pack_skip_age(streak, left, urgent_victim, accelerated);
        if ((streak && !o2n_zram_hot_ready(z, a, now, emergency)) ||
            (floor && o2n_zram_recent_restore(z, idx, now, left)) ||
            (guard == O2N_HOT_HOLD && !(streak && emergency)) ||
            !(guard == O2N_HOT_BYPASS && !streak ? o2n_zram_eligible(z, a, z->pages[idx].tag) :
                                                   o2n_zram_sample_eligible(z, a, now, sample_raw)) ||
            zero_cooling(a, now) ||
            (!streak && !o2n_zram_mature_mode(z, a, now, skip_age, g_age_pressure))) {
            heat->samples[O2N_HEAT_HOT]++;
            z->raw_rejected[O2N_RAW_HOT] += known_raw && sample_raw;
            continue;
        }
        unsigned density = z->hot_backoff ? o2n_heat_density(heat, idx, now) : 0;
        if (density >= 6 && !bypass && !priority) {
            heat->samples[O2N_HEAT_HOT]++;
            z->raw_rejected[O2N_RAW_HOT] += known_raw && sample_raw;
            continue;
        }
        uint16_t age = now - stamp;
        bool raw_cold = sample_raw && guard == O2N_HOT_ALLOW && o2n_zram_raw_cold(z, a, now);
        bool raw_probe = false;
        O2nRawReject reason = O2N_RAW_HOT;
        if (raw_cold) {
            pressure_raw.backlog |= known_raw;
            O2nRawPlan plan = raw_plan(pressure_raw, z->card, left);
            reason = o2n_card_raw_admission(z->card, &g_raw_spill);
            if (reason == O2N_RAW_REJECTIONS) {
                if (!revisit || age < plan.cold_sec) {
                    reason = O2N_RAW_AGE;
                } else {
                    reason = O2N_RAW_QUOTA;
                    raw_probe = g_raw_spill.pass_left && g_raw_spill.window_left;
                }
            }
        }
        /* Preserve an existing sample without rehashing on every pause
           while a known incompressible chunk waits for age or write budget. */
        bool raw_wait = sample_raw && !raw_probe && known_raw;
        if (raw_wait) {
            o2n_raw_reject(z->raw_rejected, reason);
            if (!raw_sample_room(g_raw_retained, g_cold_limit)) {
                continue;
            }
            if (revisit && raw_cold) {
                g_raw_retained++;
                g_cold[(g_head + g_count++) % COLD_MAX] = g_cold[sample];
            }
            if (revisit || !raw_cold) {
                continue;
            }
        }
        if (!plain(a, OWN_CHUNK)) {
            continue;
        }
        uint64_t current = o2n_gb_hash((void *)(uintptr_t)a, OWN_CHUNK);
        bool same = revisit && hash == current;
        bool predictive_zero = g_phys_first && g_proactive && !density &&
                               plain_all_zero((const void *)(uintptr_t)a, OWN_CHUNK);
        O2nHeatClass state = priority || predictive_zero ? O2N_HEAT_COLD :
                             o2n_heat_class(false, false, same, density, age,
                                            bypass || !z->hot_backoff);
        /* During auto thrash even tight and predictive scans must see
           stable bytes. Preserve zero and emergency reclaim. */
        if (!priority && !predictive_zero && !g_pack_burst && age < floor &&
            (state == O2N_HEAT_COLD || state == O2N_HEAT_FROZEN)) {
            state = O2N_HEAT_WARM;
        }
        if (!priority && !predictive_zero && !bypass && state == O2N_HEAT_COLD && z->hot_backoff &&
            (o2n_heat_delay(heat, g_heat_safe, density, age) ||
             (!cold_gpu && own_backoff(heat, density, age, floor, left, g_urgent_below,
                                       g_batch_plan.tier, urgent_victim || g_age_pressure || g_pack_burst)))) {
            /* Retain the original stamp on requeue so protection expires. */
            heat->protected_samples++;
            state = O2N_HEAT_WARM;
        }
        heat->samples[state]++;
        bool save = state == O2N_HEAT_COLD || state == O2N_HEAT_FROZEN;
        O2nRawSpill *raw = NULL;
        if (save && raw_probe && same) {
            O2nLedgerQuery headroom = memory_query(false);
            left = headroom.free_bytes;
            O2nRawPlan plan = raw_plan(pressure_raw, z->card, left);
            reason = o2n_card_raw_admission(z->card, &g_raw_spill);
            if (reason == O2N_RAW_REJECTIONS) {
                if (!headroom.valid || !cold_raw_pressure(left, urgent)) {
                    reason = O2N_RAW_CARD;
                } else if (age < plan.cold_sec) {
                    reason = O2N_RAW_AGE;
                } else if (!g_raw_spill.pass_left || !g_raw_spill.window_left) {
                    reason = O2N_RAW_QUOTA;
                } else {
                    raw = &g_raw_spill;
                }
            }
            if (!raw && known_raw) {
                raw_wait = true;
                o2n_raw_reject(z->raw_rejected, reason);
            }
        } else if (raw_probe && known_raw) {
            z->raw_rejected[same ? O2N_RAW_HOT : O2N_RAW_CHANGED]++;
        }
        bool defer = save && !raw_wait && !o2n_reclaim_sched_take(&g_batch_plan,
                                                                cold_gpu ? O2N_SCHED_GPU : O2N_SCHED_OWN);
        g_pack_deferred |= defer;
        bool requeue = state == O2N_HEAT_WARM || defer || raw_wait;
        if (save && !requeue) {
            uint64_t before = z->slabs;
            o2n_card_raw_mode(z->card, left, urgent);
            uint64_t incomp = z->incomp_chunks;
            O2nReclaimResult r = o2n_zram_save_hashed(z, &g_o2n_gb, a, now, &k_ops, current, raw);
            if (raw_pressure_now && !raw && !known_raw && z->incomp_chunks != incomp) {
                o2n_raw_reject(z->raw_rejected, sample_raw ? reason :
                               o2n_card_raw_pair(z->card) ? O2N_RAW_CARD : O2N_RAW_BLOCK_PAIRS);
            }
            int64_t delta = reclaim_delta(r == O2N_RECLAIM_DONE ? OWN_CHUNK : 0, before, z->slabs);
            g_net += delta;
            if (sparse) {
                o2n_nvn_cold_saved(delta, r == O2N_RECLAIM_DONE);
            }
            if (r == O2N_RECLAIM_DONE) {
                if (!o2n_zram_out(z, a)) {
                    zero_return(a, OWN_CHUNK, now);
                } else {
                    own_saved(a);
                }
            } else if (r == O2N_RECLAIM_RESTORE_FAILED) {
                ok = false;
                break;
            }
            /* Re-sample after giving back a page or changing slab backing.
               Skipped pages leave the pause's pressure sample unchanged. */
            if (r == O2N_RECLAIM_DONE || z->slabs != before) {
                left = free_bytes();
            }
            if (r == O2N_RECLAIM_DONE && z->card && !z->card->disabled && card_raw_ready()) {
                break; /* release the owner so the writer can take this batch */
            }
            requeue = raw_cold && r == O2N_RECLAIM_NOT_ZERO && o2n_zram_rejected(z, a, now);
        }
        if (requeue && g_count < COLD_MAX) {
            /* Recheck the epoch, target and hash next pass. */
            if (revisit && !same) {
                heat->changed++;
                continue; /* a writer wins; rediscover on a later scan */
            }
            if (raw_wait || (raw_cold && o2n_zram_rejected(z, a, now))) {
                if (!raw_sample_room(g_raw_retained, g_cold_limit)) {
                    continue;
                }
                g_raw_retained++;
            }
            unsigned i = (g_head + g_count++) % COLD_MAX;
            g_cold[i].addr = a;
            g_cold[i].hash = current;
            g_cold[i].serial = serial;
            g_cold[i].gpu_target = target;
            g_cold[i].stamp = stamp;
        }
    }
    if (z->card) {
        z->card->raw_emergency = false;
    }
    return ok;
}

/* One pause: the game's threads stopped, the runs from *next on reclaimed
   until the time is up or want is met (kept: the data finalized pools left
   instead, *more as kept_batch returns). Returns false if the game could
   not be paused safely. */
static bool batch(uint32_t *next, int64_t want, int64_t *got, uint64_t pause_ns, bool kept, bool compress,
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
    bool own = !compress && !kept && *next < g_nruns && *next >= g_first_own_run;
    bool needs_physical = own || compress || kept;
    bool owns_physical = false;
    if (needs_physical && (!g_own_on ||
        __atomic_load_n(&g_o2n_phys_owner, __ATOMIC_ACQUIRE))) {
        if (kept) {
            g_stat.kept_refused++;
        }
        g_stat.own_refused += own;
        return false;
    }
    if (!o2n_pause_try()) {
        return false;
    }
    u64 t0 = armGetSystemTick();
    PausedGame game;
    Result rc = pause_game(&game);
    bool ok = R_SUCCEEDED(rc);
    if (!ok) {
        __atomic_store_n(&g_stat.last_rc, rc, __ATOMIC_RELAXED);
    }
    /* Never own physical memory during the potentially blocking pause
       acquisition. Revalidate under a nonblocking owner acquisition once
       every game thread is stopped. A concurrent restore wins this turn. */
    if (ok && expired(deadline)) {
        ok = false;
    }
    if (ok && needs_physical) {
        owns_physical = o2n_gb_try_reclaim(&g_o2n_phys_owner);
        ok = owns_physical;
        if (!ok) {
            g_stat.kept_refused += kept;
            g_stat.own_refused += own;
        }
    }
    if (ok) {
        memset(g_skip, 0, g_skip_words * sizeof(uint64_t));
        if (owns_physical) {
            own_spans(false);
            memset(g_held_own, 0, g_own_words * sizeof(uint64_t));
        } else {
            o2n_nvn_pool_spans(skip_range, NULL);
        }
        if (!o2n_gate_inflight(owns_physical ? held_range : skip_range, NULL)) {
            __atomic_add_fetch(&g_stat.refused, 1, __ATOMIC_RELAXED);
            g_stat.kept_refused += kept;
            ok = false;
        }
        const uint64_t at = __atomic_load_n(&g_o2n_misalign.at, __ATOMIC_ACQUIRE);
        if (at) {
            (owns_physical ? held_range : skip_range)(NULL, at & ~15ull, 16);
        }
    }
    if (ok && compress) {
        g_stat.pauses++;
        ok = zram_batch(want - *got, t0, pause_ns);
    } else if (ok && kept) {
        g_stat.pauses++;
        *more = kept_batch(next, want, got, t0, pause_ns);
        ok = *more >= 0;
    } else if (ok) {
        g_stat.pauses++;
        uint32_t first = *next;
        while (*next < g_nruns && *got < want) {
            /* Check before consuming the cursor, including when prior runs
               were skipped or setup exhausted the regular pause budget. */
            if (armTicksToNs(armGetSystemTick() - t0) >= pause_ns) {
                g_stat.pause_budget_yields++;
                /* Setup alone can consume the slice on a fragmented map.
                   End this pass if there was no progress, so it cannot
                   repeatedly pause the game without checking a run. */
                ok = *next != first;
                break;
            }
            const Run *r = &g_runs[*next];
            /* Heap-only pauses leave the owner available for physical faults.
               Start a fresh batch on reaching the first own-memory run. */
            bool own_run = *next >= g_first_own_run;
            if (own_run != own) {
                break;
            }
            (*next)++;
            if (own) {
                if ((g_o2n_gb.life && !o2n_phys_covers(g_o2n_gb.life, g_scan_epoch, r->addr, r->size)) ||
                    in_spans(r->addr, r->size) || held_by_svc(r->addr, r->size) ||
                    __atomic_load_n(&g_o2n_zram.publishing_pools, __ATOMIC_ACQUIRE) ||
                    o2n_zram_device_pinned(&g_o2n_zram, r->addr, r->size) ||
                    o2n_gb_kept_reused(&g_o2n_gb_keep, &g_o2n_gb, r->addr, r->size) ||
                    guarded_run(r->addr, r->size, true)) {
                    g_stat.own_skipped++;
                    continue;
                }
                switch (o2n_gb_reclaim(&g_o2n_gb, r->addr, r->size, &k_ops)) {
                case O2N_RECLAIM_DONE:
                    *got += (int64_t)r->size;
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
            if (skipped(r->addr) || guarded_run(r->addr, r->size, false)) {
                g_stat.skipped++;
                continue;
            }
            switch (o2n_commit_reclaim(&g_o2n_commit, r->addr, r->size, &k_ops)) {
            case O2N_RECLAIM_DONE:
                *got += (int64_t)r->size;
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
    if (owns_physical) {
        o2n_phys_released();
    }
    ok = resume_game(&game) && ok;
    uint64_t ns = armTicksToNs(armGetSystemTick() - t0);
    o2n_pause_unlock();
    if (owns_physical && compress) {
        card_flush_raw();
    }
    progress();
    __atomic_add_fetch(&g_stat.pause_ns_total, ns, __ATOMIC_RELAXED);
    if (ns > g_stat.pause_ns_max) {
        g_stat.pause_ns_max = ns;
    }
    return ok;
}

/* The copy is prepared before taking the pause lock. In alias mode the
   lock serializes with restores and drains while game threads keep running. */
uint64_t o2n_reclaim_lazy_publish(uint64_t addr, uint32_t rec, uint64_t target)
{
    if (!o2n_commit_inside(&g_o2n_commit, addr)) {
        o2n_lzram_forget(rec);
        return 0;
    }
    uint32_t idx = (addr - g_o2n_commit.base) >> g_o2n_commit.shift;
    if (o2n_reclaim_lazy_held(idx, UINT64_MAX) ||
        (target && !o2n_gpu_cold_pressure(true, free_bytes())) ||
        yield_to_restore(g_pass_failed) || !o2n_pause_try()) {
        o2n_lzram_forget(rec);
        return 0;
    }
    PausedGame game = {.n = 0};
    const bool alias = o2n_heap_alias_on();
    uint64_t got = 0;
    if ((alias || !pause_game(&game)) && o2n_gate_threads_complete()) {
        got = o2n_lzram_publish(addr, rec, target);
        if (got) {
            refault_saved(&g_refault_lazy, idx, refault_ms(), o2n_heap_card_record(rec));
        }
    } else {
        o2n_lzram_forget(rec);
    }
    if (!alias) {
        /* Keep accounting for a committed publish even on a fatal stop. */
        resume_game(&game);
    }
    o2n_pause_unlock();
    return got;
}

static void lower(O2nLowPrio *l, volatile uint32_t *flag, u32 prio)
{
    l->flag = flag;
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
    l->low = have_prio && __atomic_compare_exchange_n(flag, &off, 1, false, __ATOMIC_ACQ_REL,
                                                      __ATOMIC_ACQUIRE);
    if (l->low && R_FAILED(svcSetThreadPriority(CUR_THREAD_HANDLE, prio))) {
        l->low = false;
        uint32_t on = 1;
        __atomic_compare_exchange_n(flag, &on, 0, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
    } else if (l->low && __atomic_load_n(flag, __ATOMIC_ACQUIRE) == 2) {
        /* The watchdog raced the initial demotion. */
        scan_set_priority(RECLAIM_READ_PRIORITY);
    }
}

void o2n_low_enter(O2nLowPrio *l, volatile uint32_t *flag)
{
    lower(l, flag, RECLAIM_SCAN_PRIORITY);
}

static void low_enter(O2nLowPrio *l)
{
    o2n_low_enter(l, &g_o2n_reclaim_low);
}

/* The priority first, then the cores: the reverse of low_enter. Back on core
   0 alone while still low, the supervisor waits there behind the game's
   threads, and a background pass leaves once for every chunk it packs: in
   a battle that held a pass for over 5 s, with enough CPU now and then that
   the run watchdog never saw it starve. */
void o2n_low_leave(const O2nLowPrio *l)
{
    if (l->low) {
        scan_restore_priority(l->flag, (u32)l->prio);
        uint32_t on = 1; /* 2 stays */
        __atomic_compare_exchange_n(l->flag, &on, 0, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
    }
    if (l->wide) {
        svcSetThreadCoreMask(CUR_THREAD_HANDLE, -3, l->mask);
    }
}

static void prescan_low(uint64_t want, bool regular, bool heap_zero)
{
    O2nLowPrio lp;
    low_enter(&lp);
    if (regular) {
        /* Both rotating cursors get a turn, even on a fragmented heap.
           This scan runs below the game, before pausing any threads. */
        g_scan_until = armGetSystemTick() + armNsToTicks(O2N_RECLAIM_BG_PAUSE_NS);
        prescan_split(want, O2N_RECLAIM_BG_PAUSE_NS, heap_zero);
        g_scan_until = 0;
    } else {
        prescan_split(want, 0, heap_zero);
    }
    o2n_low_leave(&lp);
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
    if (!g_o2n_zram.map || expired(deadline) || !o2n_gb_try_reclaim(&g_o2n_phys_owner)) {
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

/* Called outside the pause and physical-owner locks, with g_busy held. */
static bool oompass_allowed(O2nOomPass *p, uint64_t start_free)
{
    if (!p || (__atomic_load_n(&g_o2n_commit.oom_want, __ATOMIC_ACQUIRE) & O2N_WAIT_GPU)) {
        return false;
    }
    uint64_t left = free_bytes();
    return !(start_free > left && start_free - left >= (128ull << 20));
}

static bool oompass_check(O2nOomPass *p, int64_t net, uint64_t start_free)
{
    if (!p) {
        return false;
    }
    uint64_t waits = __atomic_load_n(&g_o2n_commit.oom_waits, __ATOMIC_ACQUIRE);
    return o2n_oompass_done(p, waits, net) && oompass_allowed(p, start_free);
}

/* All pass accounting is bounded by RECLAIM_MAX_PASS plus one heap tick. */
static uint64_t oompass_target(O2nOomPass *p, int64_t base, uint64_t want, uint64_t start_free)
{
    return oompass_limit(p, base, want, oompass_allowed(p, start_free));
}

/* Only the supervisor compresses. All callers hold g_busy, which also
   protects the candidate list. zram_batch rechecks each page while paused. */
static bool pack_stage(uint64_t want, bool background, bool gentle, bool loading,
                       uint64_t gap_ns, bool gap_first, uint64_t deadline,
                       O2nOomPass *oompass, int64_t base, uint64_t start_free, bool *adaptive_done)
{
    uint32_t next = 0;
    int more = 0;
    bool tight = o2n_pack_tight(free_bytes());
    /* Batch whole chunks independently of zero-scan pacing. batch() still
       clips each pause to the remaining pass deadline. */
    uint64_t pause_ns = o2n_reclaim_pack_pause_ns(g_batch_plan.tier, loading);
    if (gentle) {
        gap_ns = RECLAIM_BG_GAP_NS;
    }
    g_cold_limit = gentle && !tight ? 256 : COLD_MAX;
    unsigned rounds = gentle ? (tight ? 4u : 2u) : background ? (tight ? 8u : 4u) : 8u;
    g_old = g_count;
    g_pack_deferred = false;
    g_raw_spill.pass_used = 0;
    g_raw_retained = 0;
    g_seen = 0;
    g_net = 0;
    for (unsigned i = 0; i < rounds && pack_pending() &&
         g_net < (int64_t)want && resource_ready(); i++) {
        int64_t got = 0;
        if (oompass_check(oompass, base + g_net, start_free)) {
            *adaptive_done = true;
            break;
        }
        uint64_t target = oompass_target(oompass, base, want, start_free);
        unsigned old = g_old, seen = g_seen, sparse = g_sparse_seen;
        if (expired(deadline) || oom_hurry(background) ||
            ((i || gap_first) && !batch_gap(gap_ns, deadline)) ||
            !batch(&next, target, &got, pause_ns, false, true, &more, deadline, false)) {
            return false;
        }
        if (old == g_old && seen == g_seen && sparse == g_sparse_seen) {
            return false; /* pause setup exhausted its budget */
        }
        if (oompass_check(oompass, base + g_net, start_free)) {
            *adaptive_done = true;
            break;
        }
    }
    g_pack_deferred |= g_sparse_seen < g_sparse_n && !g_batch_plan.budget[O2N_SCHED_GPU];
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

void o2n_reclaim_pack_setup(bool early, uint32_t burst_mode, bool raw_spill_adaptive, unsigned raw_rate)
{
    g_pack_early = early;
    g_raw_adaptive = raw_spill_adaptive;
    g_raw_rate = raw_rate;
    O2nRawPlan initial = o2n_raw_spill_plan((O2nRawPressure){.manual_rate = raw_rate});
    g_raw_spill = (O2nRawSpill){.quota = initial.quota, .pending_limit = initial.pending_limit,
                               .manual = initial.manual, .sync_readers = &g_o2n_cardq.sync_readers};
    g_mem_prev.ms = armGetSystemTick() / 19200;
    g_mem_prev.free_bytes = free_bytes();
    g_early_last = 0;
    g_pack_mode = burst_mode <= O2N_PACK_BURST_AUTO ? burst_mode : O2N_PACK_BURST_OFF;
    g_pack_policy = (O2nPackPolicy){0};
    g_steady_cold = 0;
    if (early) {
        O2N_INFO("memory_pack_early: below 2048 MiB, 500 ms (250 ms below 350 MiB, 100 ms falling below urgent, "
                 "2 s on high-headroom refaults)");
    }
}

/* Start from the same headroom sample under g_busy. A full pass may speed
   up zero scans independently of the age threshold for compressed pages. */
static void scan_pressure(uint64_t left, bool falling, bool early)
{
    g_zero_pressure = left < g_urgent_below;
    g_urgent = !early && left < O2N_ZRAM_PRESSURE;
    g_age_pressure = falling || g_zero_pressure || g_urgent;
    g_raw_falling = falling;
    g_heat_safe = left >= (128ull << 20);
    g_pack_burst = pack_early_recent(left);
    g_allow_hint = false;
}

static bool pack_ready(void)
{
    return g_ready && g_o2n_commit.enabled && g_own_on && g_o2n_zram.map;
}

/* Packing alone scans physical candidates for 4 ms. Only early work yields
   CPU priority. Graphics requests retain foreground pauses and gaps. */
static bool pack_only(uint64_t want, uint64_t left, bool falling, bool early, uint64_t deadline)
{
    unsigned ready = g_phys_first ? O2N_SCHED_BIT(O2N_SCHED_OWN) : O2N_SCHED_PACK;
    g_batch_plan = schedule(&g_pack_sched, left, falling, !early,
                            g_phys_first && left < PACK_HEADROOM, ready);
    scan_pressure(left, falling, early);
    if (g_phys_first) {
        g_urgent = !early;
        g_pack_burst = false;
        g_age_pressure |= g_proactive;
    }
    if (!early) {
        g_heat_safe = false;
        g_pack_burst = o2n_pack_ask_burst(g_pack_mode, g_pack_early, left, g_urgent_below);
    }
    scan_begin(0);
    O2nLowPrio lp;
    if (early) {
        low_enter(&lp);
    }
    g_scan_until = armGetSystemTick() + armNsToTicks(g_phys_first ? 6000000ull : RECLAIM_OWN_SCAN_NS);
    if (deadline && deadline < g_scan_until) {
        g_scan_until = deadline;
    }
    own_scan();
    scan_read_finish(&g_o2n_commit);
    g_scan_until = 0;
    if (early) {
        o2n_low_leave(&lp);
    }
    return pack_stage(want, early, early, false, RECLAIM_GAP_NS,
                      false, deadline, NULL, 0, 0, NULL) && !g_pack_deferred;
}

/* All producers hold g_busy. Keep the largest outstanding shortfall. */
static void pack_shortfall(uint64_t bytes)
{
    if (bytes > __atomic_load_n(&g_pack_ask, __ATOMIC_RELAXED)) {
        __atomic_store_n(&g_pack_ask, bytes, __ATOMIC_RELEASE);
    }
}

static void finish_reclaim(uint64_t got)
{
    if (got) {
        __atomic_add_fetch(&g_stat.bytes, got, __ATOMIC_RELAXED);
        o2n_commit_oom_freed(&g_o2n_commit);
    }
    g_o2n_reclaim_step = "none";
    __atomic_store_n(&g_busy, 0, __ATOMIC_RELEASE);
    progress();
}

static int64_t pack_physical(u64 now, uint64_t target, bool velocity, bool proactive, bool oom,
                             bool falling)
{
    static u64 last;
    uint64_t gap = proactive ? PACK_PREDICT_GAP_NS : PACK_PHYS_GAP_NS;
    if ((last && armTicksToNs(now - last) < gap) ||
        o2n_card_pending(g_o2n_zram.card) || o2n_restore_lock_wanted() ||
        __atomic_exchange_n(&g_busy, 1, __ATOMIC_ACQUIRE)) {
        return 0;
    }
    int64_t net = 0;
    uint64_t left = free_bytes(), got = 0;
    if (left < target) {
        last = now;
        g_early_last = now;
        g_predict_slices += proactive;
        g_predict_overlap += velocity && !proactive;
        g_phys_first = true;
        g_o2n_reclaim_step = "physical pressure packing";
        bool urgent = !proactive || left < g_urgent_below || g_tick_plan.tier >= O2N_SCHED_URGENT;
        uint64_t slice = physical_slice_ns(left, urgent, falling, oom);
        uint64_t deadline = slice ? armGetSystemTick() + armNsToTicks(slice) : 0;
        g_pass_failed = oom;
        g_proactive = proactive;
        pack_only(target - left, left, falling || !proactive, proactive, deadline);
        /* Give ordinary slices a real gap even after a slow suspension. */
        if (!oom && !velocity && !falling) {
            last = armGetSystemTick();
        }
        g_proactive = false;
        g_pass_failed = false;
        g_phys_first = false;
        net = g_net;
        got = reclaimed_bytes(net);
        if (proactive) {
            g_predict_net += g_net;
            g_predict_productive += got != 0;
        } else if (velocity) {
            g_predict_overlap_net += g_net;
        }
        __atomic_add_fetch(&g_phys_passes, 1, __ATOMIC_RELAXED);
        __atomic_add_fetch(&g_phys_bytes, got, __ATOMIC_RELAXED);
    }
    finish_reclaim(got);
    return net;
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
        !pack_ready() || __atomic_exchange_n(&g_busy, 1, __ATOMIC_ACQUIRE)) {
        return;
    }
    bool throttle = left >= g_urgent_below &&
                    o2n_pack_throttle(&g_o2n_zram.pack_feedback, o2n_zram_seconds(), left);
    if (throttle && elapsed < 2000000000ull) {
        g_early_skips++;
        __atomic_store_n(&g_busy, 0, __ATOMIC_RELEASE);
        return;
    }
    was_fast = fast;
    g_early_last = now;
    g_o2n_reclaim_step = "early packing";
    pack_only((throttle ? 4ull : 16ull) << 20, left, falling, true, 0);
    finish_reclaim(reclaimed_bytes(g_net));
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
    uint64_t got = 0;
    if (ask && pack_ready()) {
        g_o2n_reclaim_step = "graphics packing";
        /* The gap used pre-lock headroom. Refresh it after claiming the request. */
        bool done = pack_only(ask, free_bytes(), falling, false, 0);
        got = reclaimed_bytes(g_net);
        /* Retry interrupted work, not an exhausted scan. */
        if (!done && got < ask) {
            pack_shortfall(ask - got);
        }
        if (done || got) {
            g_pack_last = now;
        }
        g_pack_stages++;
        g_pack_bytes += got;
        g_pack_ns += armTicksToNs(armGetSystemTick() - now);
    }
    finish_reclaim(got);
}

static uint64_t pass(uint64_t want, bool bg_pauses, bool failed, uint64_t deadline, bool *busy,
                     bool service, O2nBurstPlan plan, bool falling, bool proactive, bool *completed,
                     O2nOomPass *oompass, uint64_t heap_got)
{
    if (completed) {
        *completed = false;
    }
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
    static uint64_t last_spare, last_end; /* protected by g_busy */
    if (oompass) {
        uint64_t now = armGetSystemTick();
        oompass->spare = o2n_oompass_spare(last_spare,
                                          last_end ? armTicksToNs(now - last_end) : UINT64_MAX);
    }
    bool adaptive_done = false;
    int64_t net = 0;
    uint64_t yields = g_stat.prescan_budget_yields; /* serialized by g_busy */
    g_pass_failed = failed;
    g_proactive = proactive;
    uint64_t available = free_bytes();
    if (service) {
        O2nReclaimSched local = {0};
        g_batch_plan = schedule(&local, available, falling, true, failed, O2N_SCHED_BIT(O2N_SCHED_ZERO));
    } else {
        g_batch_plan = g_tick_plan;
    }
    int64_t initial = (int64_t)(heap_got < RECLAIM_MAX_PASS ? heap_got : RECLAIM_MAX_PASS);
    adaptive_done = oompass_check(oompass, initial, available);
    if (!bg_pauses) {
        o2n_nvn_kept_flush_ask();
        __atomic_add_fetch(&g_stat.urgent_passes, 1, __ATOMIC_RELAXED);
        if (failed) {
            __atomic_add_fetch(&g_stat.waited_passes, 1, __ATOMIC_RELAXED);
        }
    }
    g_o2n_reclaim_step = "prescan";
    scan_pressure(available, falling, false);
    bool constrained = failed || service || !g_heat_safe;
    g_zero_pressure = g_zero_pressure || !bg_pauses || constrained;
    g_heat_safe = !constrained;
    g_pack_burst = g_pack_burst || plan == O2N_BURST_FULL;
    bool band = plan == O2N_BURST_BAND;
    bool band_hurry = band && o2n_pack_band_hurry(available);
    g_allow_hint = !failed && available >= (96ull << 20);
    bool background = bg_pauses && !band_hurry;
    bool regular = background && !failed && !service;
    /* A high configured urgent watermark still controls the batches.
       Bound both rotating prescans in steady auto mode. */
    bool watch = g_pack_mode == O2N_PACK_BURST_AUTO && plan == O2N_BURST_NO &&
                 o2n_reclaim_watch_scan(g_batch_plan.tier, available, RECLAIM_URGENT,
                                        failed || service || falling || proactive ||
                                        proactive_interrupted());
    bool low_prescan = background || watch ||
                       (plan != O2N_BURST_FULL && !band_hurry && g_last_cpu_got < RECLAIM_NOW_WORTH);
    /* A low-yield heap sweep need not run on every compression round.
       Keep own-memory discovery, including sparse GPU targets, independent. */
    u64 scan_at = armGetSystemTick();
    O2nRpace pace = o2n_rpace(available, 0, g_last_cpu_got);
    bool heap_zero = failed || service || falling || proactive || deadline ||
                     g_batch_plan.tier >= O2N_SCHED_URGENT || g_pack_burst || band ||
                     available < (96ull << 20) || !g_zero_scan_at ||
                     o2n_rpace_scan(&pace, armTicksToNs(scan_at - g_zero_scan_at), g_zero_scan_got);
    if (heap_zero) {
        g_zero_scan_at = scan_at;
    }
    uint64_t scan_want = deadline ? want : want + want / 4;
    bool truncated = false;
    if (deadline) {
        /* Leave time for the give-back batches within the service deadline. */
        uint64_t end = armGetSystemTick() + 19200 * 6;
        g_scan_until = end < deadline ? end : deadline;
        prescan_split(scan_want, 0, true);
        truncated = expired(g_scan_until);
        g_scan_until = 0;
    } else if (!service && g_o2n_zram.card && available < (96ull << 20)) {
        /* Keep the supervisor available for card completions and restore
           waiters. Give each rotating cursor its own time slice so a
           fragmented heap cannot starve the game's physical ranges. */
        O2nLowPrio lp;
        if (band && !band_hurry) {
            low_enter(&lp);
        }
        g_scan_until = armGetSystemTick() + armNsToTicks(8000000);
        prescan_split(scan_want, RECLAIM_OWN_SCAN_NS, true);
        /* No service deadline here. Keep the failed-map fallback available. */
        g_scan_until = 0;
        if (band && !band_hurry) {
            o2n_low_leave(&lp);
        }
    } else if (low_prescan) {
        prescan_low(scan_want, regular || watch, heap_zero);
    } else {
        prescan_split(scan_want, 0, heap_zero);
    }
    g_o2n_reclaim_step = "reclaim batches";
    bool light = background && available >= O2N_RPACE_LIGHT;
    uint64_t pause_ns = light ? 1500000ull : background ? RECLAIM_BG_PAUSE_NS : RECLAIM_PAUSE_NS;
    pause_ns = o2n_reclaim_pause_budget(pause_ns, background, failed, service);
    uint64_t gap_ns = light ? 45000000ull : background ? RECLAIM_BG_GAP_NS : RECLAIM_GAP_NS;
    bool paced = o2n_reclaim_paced(failed, service, falling, available);
    if (paced) {
        o2n_reclaim_pace(&pause_ns, &gap_ns);
    }
    uint64_t regular_ns = deadline ? 0 : o2n_reclaim_regular_ns(paced, available);
    uint64_t zero_until = 0;
    if (regular_ns) {
        uint64_t start = armGetSystemTick();
        deadline = start + armNsToTicks(regular_ns);
        zero_until = start + armNsToTicks(regular_ns / 2);
    }
    uint32_t next = 0;
    bool stopped = false;
    int more = 0;
    while (!adaptive_done && !expired(deadline) && next < g_nruns && net < (int64_t)want &&
           resource_ready() && o2n_reclaim_sched_take(&g_batch_plan, O2N_SCHED_ZERO)) {
        if (oompass_check(oompass, initial + net, available)) {
            adaptive_done = true;
            break;
        }
        uint64_t target = oompass_target(oompass, initial, want, available);
        if (oom_hurry(bg_pauses || paced) ||
            !batch(&next, target, &net, pause_ns, false, false, &more, deadline,
                   paced || regular)) {
            stopped = true;
            break;
        }
        if (oompass_check(oompass, initial + net, available)) {
            adaptive_done = true;
            break;
        }
        /* pack_stage supplies its own first gap. Sleep here only if there
           is another zero batch, leaving the next cursor for a later pass. */
        if (next < g_nruns && net < (int64_t)want) {
            if (zero_until && armGetSystemTick() + armNsToTicks(gap_ns + pause_ns) >= zero_until) {
                break;
            }
            if (!batch_gap(gap_ns, deadline)) {
                stopped = true;
                break;
            }
        }
    }
    if (net < (int64_t)want && g_first_own_run < g_nruns && next < g_nruns) {
        /* A stopped, expired or resource-limited pass may still have queued
           own runs. Revalidate them starting at the first untested address. */
        uint32_t first = next > g_first_own_run ? next : g_first_own_run;
        g_own_cursor = g_runs[first].addr;
    }
    g_last_cpu_got = reclaimed_bytes(net); /* zero runs only, no slab costs yet */
    if (heap_zero) {
        g_zero_scan_got = g_last_cpu_got;
    }
    bool pending_pack = false;
    if (!adaptive_done && !service && !stopped && net < (int64_t)want && g_own_on && g_o2n_zram.map) {
        bool gentle = band ? !band_hurry :
                      plan != O2N_BURST_FULL && !failed && free_bytes() >= (96ull << 20);
        bool loading = plan == O2N_BURST_FULL || band_hurry;
        stopped = !pack_stage(want - (uint64_t)net, bg_pauses || paced, gentle, loading, gap_ns,
                              next != 0, deadline, oompass, initial + net, available, &adaptive_done);
        net += g_net;
        pending_pack = !g_o2n_zram.disabled && (g_pack_deferred || pack_pending());
    }
    /* Before a failed allocation, give finalized data one bounded turn.
       Failed maps retain the existing multi-batch zero-page fallback. */
    uint64_t kept_want = want < RECLAIM_NOW_WORTH ? want : RECLAIM_NOW_WORTH;
    if (!adaptive_done && !truncated && !expired(deadline) &&
        o2n_reclaim_kept_needed(failed || (!service && tight_kept(available)), stopped,
                                reclaimed_bytes(net), kept_want) &&
        g_own_on &&
        __atomic_load_n(&g_o2n_gb_keep.n, __ATOMIC_RELAXED)) {
        uint32_t knext = 0, locked = 0;
        more = 1;
        for (unsigned rounds = 0; more && !expired(deadline) && net < (int64_t)kept_want &&
             resource_ready() && rounds < 64; rounds++) {
            if (oompass_check(oompass, initial + net, available)) {
                adaptive_done = true;
                break;
            }
            uint64_t target = oompass_target(oompass, initial, kept_want, available);
            if (!batch(&knext, target, &net, pause_ns, true, false, &more, deadline, false)) {
                stopped = true;
                break;
            }
            if (oompass_check(oompass, initial + net, available)) {
                adaptive_done = true;
                break;
            }
            if (!failed || (more == 2 && ++locked > 8)) {
                break;
            }
            if (more && net < (int64_t)kept_want && !batch_gap(gap_ns, deadline)) {
                stopped = true;
                break;
            }
        }
    }
    if (completed) {
        *completed = pass_complete(stopped || adaptive_done, truncated || yields != g_stat.prescan_budget_yields,
                                   expired(deadline), next < g_nruns || g_own_unlisted || pending_pack,
                                   more != 0);
    }
    if (oompass) {
        last_spare = oompass->spare;
        last_end = armGetSystemTick();
        O2N_INFO("memory reclaim: oom adaptive=%s spare=%lu KiB net=%ld KiB baseline=%ld KiB waits=%lu",
                 adaptive_done ? "spare" : "limit", (unsigned long)(oompass->spare >> 10),
                 (long)((initial + net) / 1024), (long)(oompass->got / 1024),
                 (unsigned long)oompass->waits);
    }
    uint64_t got = reclaimed_bytes(net);
    if (service && got < want && g_own_on && g_o2n_zram.map) {
        pack_shortfall(want - got);
        __atomic_add_fetch(&g_pack_asks, 1, __ATOMIC_RELAXED);
        o2n_mem_request(O2N_WAIT_GPU);
    }
    __atomic_add_fetch(&g_stat.passes, 1, __ATOMIC_RELAXED);
    g_stat.last_bytes = got;
    g_proactive = false;
    g_pass_failed = false;
    finish_reclaim(got);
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
        if (o2n_reclaim_release_reserve(0)) {
            O2nLedgerQuery refreshed = memory_query(false);
            if (refreshed.valid) {
                return refreshed.free_bytes;
            }
        }
        return left;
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
            O2nLedgerQuery refreshed = memory_query(false);
            left = refreshed.valid ? refreshed.free_bytes : left - n;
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
    if (got < want && left < (64ull << 20) && left + got < (64ull << 20)) {
        got += compact(left + got, deadline);
    }
    if (got < want) {
        got += pass(want - got, false, true, deadline, busy, true, O2N_BURST_NO, false, false, NULL, NULL, 0);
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
    /* The supervisor can pack verified physical pages while this thread
       handles the bounded synchronous retry. Keep the retry budget intact. */
    if (g_pack_early && pack_ready()) {
        pool_hint(burst_hint_bytes > needed_bytes ? burst_hint_bytes : needed_bytes);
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
    bool warm, heap;
    bool open, failed, audit;
} g_card;

static bool cold_raw_pressure(uint64_t left, bool urgent)
{
    bool elevated = left < (160ull << 20) || left < g_urgent_below || g_raw_falling ||
                    g_batch_plan.tier >= O2N_SCHED_URGENT;
    return o2n_card_raw_pressure(left, g_card.below, urgent) || ((g_raw_adaptive || g_raw_rate) && elevated);
}

static Thread g_reader, g_writer;
static bool g_reader_live, g_reader_stop;
static bool g_writer_live, g_writer_stop;
static bool g_card_abandoned;
static uint32_t g_writer_busy;

static void card_reader(void *arg);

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
    return o2n_gb_try_reclaim(&g_o2n_phys_owner);
}

#include "card_writer.inc"

static bool card_raw_ready(void)
{
    const O2nZramCard *c = g_o2n_zram.card;
    return c && g_reader_live && g_writer_live &&
           !__atomic_load_n(&g_writer_busy, __ATOMIC_ACQUIRE) &&
           o2n_zram_raw_flush_due_limit(c, card_batch_limit(c));
}

static void card_flush_raw(void)
{
    if (card_raw_ready()) {
        /* Skip heap spill here. card_tick tries the owner, picks raw
           copies first and signals the writer after releasing the owner. */
        const O2nReclaimPlan raw = {0};
        (void)card_tick(g_pass_failed, free_bytes(), true, false, &raw);
    }
}

static bool card_take_owner(const bool *stop)
{
    while (stop && !__atomic_load_n(stop, __ATOMIC_ACQUIRE)) {
        if (card_owner()) {
            return true;
        }
        o2n_phys_wait((uint64_t)(uintptr_t)armGetTls(), CARD_OWNER_NS);
    }
    return false;
}

void o2n_reclaim_card_setup(const char *dir, uint32_t mib, uint32_t below, uint32_t piece_kib,
                           uint32_t layout, bool warm, bool heap)
{
    g_card_piece = shared_write_bytes(piece_kib);
    g_card.sd = fsdevGetDeviceFileSystem("sdmc");
    g_card.mib = mib;
    g_card.below = (uint64_t)below << 20;
    g_card.layout = layout == O2N_CARD_LAYOUT_SCATTER ? O2N_CARD_LAYOUT_SCATTER : O2N_CARD_LAYOUT_LOG;
    g_card.warm = warm;
    g_card.heap = heap;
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
    return g_card.sd && g_card.mib && g_card.mib <= 1024
               ? o2n_zram_card_storage_bytes(count, g_card.layout) : 0;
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
            step = "fsFsOpenFile(ReadWrite)";
            rc = card_open_shared();
            if (R_SUCCEEDED(rc)) {
                O2nZramCard *c = (O2nZramCard *)(uintptr_t)addr;
                memset(c, 0, bytes);
                O2nCardLink *links = g_card.layout == O2N_CARD_LAYOUT_LOG
                                         ? ((O2nZramCardStorage *)c)->links : (O2nCardLink *)(c + 1);
                o2n_zram_card_init_layout(z, c, links, g_card.mib, g_card.layout);
                c->warm_off = !g_card.warm;
                c->heap_enabled = g_card.heap && c->log.nslots;
                c->read_clock = armGetSystemTick;
                c->signal = card_signal;
                g_card.audit = z->audit != NULL;
                __atomic_store_n(&g_reader_stop, false, __ATOMIC_RELEASE);
                __atomic_store_n(&g_writer_stop, false, __ATOMIC_RELEASE);
                Result tr = card_start_worker(&g_reader, card_reader, 24);
                g_reader_live = R_SUCCEEDED(tr);
                Result tw = g_reader_live ? card_start_worker(&g_writer, card_writer, 26) : tr;
                g_writer_live = g_reader_live && R_SUCCEEDED(tw);
                O2N_INFO("zram demand reader: async=%u rc=%x, writer=%u rc=%x file=shared-rw",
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
    bool heap_turn = false;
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
        bool run = o2n_card_read_next(z, &r, ahead, &heap_turn);
        bool heap = run && !r.id;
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
        bool ok = card_read_slot(c, r.slot, c->input, r.bytes, r.crc, r.demand);
        uint64_t finished = armGetSystemTick();
        o2n_cardq_end(&g_o2n_cardq, O2N_CARDQ_PACK, behind, finished - start);
        __atomic_store_n(&g_read_ns, armTicksToNs(finished - start), __ATOMIC_RELEASE);
        __atomic_store_n(&g_read_start, 0, __ATOMIC_RELEASE);
        if (!card_take_owner(&g_reader_stop)) {
            return;
        }
        bool completed = !heap && o2n_card_read_finish(z, &r, ok);
        if (heap) {
            o2n_heap_card_read_done(c, r.slot + 1, ok);
        }
        o2n_phys_released();
        if (r.demand && r.queued_at && (heap || completed)) {
            o2n_read_latency_add(&g_read_latency[heap], armTicksToNs(armGetSystemTick() - r.queued_at));
        }
        if (completed) {
            o2n_card_result(c);
            if (r.demand && ok) {
                ahead = o2n_card_ahead_next(&tracker, r.id, z->count, o2n_card_pending(c),
                                            free_bytes());
            }
        }
        __atomic_store_n(&g_read_publish_ns, armTicksToNs(armGetSystemTick() - finished),
                         __ATOMIC_RELEASE);
        __atomic_add_fetch(&g_read_done, 1, __ATOMIC_RELEASE);
    }
}

#define RECLAIM_OOM_EMPTY_GAP_NS 100000000ull
#define RECLAIM_OOM_GAP_NS 20000000ull
#define PACK_HURRY (96ull << 20)
#define PACK_BURST_TO (384ull << 20)

static u64 g_oom_pass_at;
static uint64_t g_oom_pass_got;
static uint64_t g_heap_only_passes, g_restore_short_polls, g_heap_pressure_bytes;
static u64 g_pack_oom_at;

static O2nBurstPlan pack_plan(uint64_t left, bool oom, bool press, bool recent)
{
    if (left >= PACK_BURST_BELOW) {
        return O2N_BURST_NO;
    }
    return o2n_pack_burst_plan(g_pack_mode, &g_pack_policy, oom, press, left < PACK_HURRY, recent);
}

static uint64_t reclaim_target(uint64_t left, bool oom, O2nBurstPlan plan, bool proactive,
                               uint64_t physical_target)
{
    if (!oom && physical_target) {
        return left < physical_target ? physical_target - left : 0;
    }
    if (proactive) {
        return 32ull << 20;
    }
    uint64_t deficit = left < RECLAIM_BELOW ? RECLAIM_BELOW - left : 0;
    if (oom) {
        return deficit + RECLAIM_OOM_WANT;
    }
    if (plan == O2N_BURST_BAND || plan == O2N_BURST_FULL) {
        return (plan == O2N_BURST_BAND ? O2N_PACK_BAND_TO : PACK_BURST_TO) - left;
    }
    return g_pressure && left < PACK_HURRY ? PACK_HURRY - left : deficit + (64ull << 20);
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
    if (from) {
        const O2nChurnSample sample = {
            .packs = packs - prev_packs,
            .young = young - prev_young,
            .card_ns = armTicksToNs(read_ticks - prev_read_ticks),
            .window_ns = elapsed,
        };
        o2n_pack_policy_window(&g_pack_policy, &sample);
        g_raw_thrash = g_pack_policy.thrash;
        o2n_phys_released();
        g_steady_cold = packing_floor(g_pack_mode, &g_pack_policy);
        static const char *const modes[] = {"off", "on", "urgent", "auto"};
        static const char *const plans[] = {"none", "full", "band", "held", "urgent-only"};
        O2nBurstPlan plan = pack_plan(left, oom, fall, recent);
        O2N_INFO("memory packing policy: %s %s, plan=%s, packs=%lu young=%lu churn=%u%%, "
                 "SD reads=%lu ms (%u%%), cold floor=%u s",
                 modes[g_pack_mode], g_pack_policy.thrash ? "thrash" : "calm", plans[plan],
                 (unsigned long)sample.packs, (unsigned long)sample.young, g_pack_policy.churn_pct,
                 (unsigned long)(sample.card_ns / 1000000), g_pack_policy.card_pct, g_steady_cold);
    } else {
        o2n_phys_released();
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
    O2nLedgerQuery sample = memory_query(false);
    if (!sample.valid) {
        return;
    }
    uint64_t left = sample.free_bytes;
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
    if (left < O2N_SCHED_CRITICAL) {
        g_pressure = true;
    } else if (left >= (96ull << 20)) {
        g_pressure = false;
    }
    O2nOomPass adaptive = {.waits = __atomic_load_n(&g_o2n_commit.oom_waits, __ATOMIC_ACQUIRE)};
    uint32_t requests = o2n_wait_take(&g_o2n_commit.oom_want);
    bool oom = (requests & O2N_WAIT_PRESSURE) != 0;
    if (oom) {
        g_pack_oom_at = t;
    }
    bool recent = g_pack_oom_at &&
                  armTicksToNs(t - g_pack_oom_at) < O2N_PACK_OOM_RECENT_S * 1000000000ull;
    bool fall = pack_falling(&g_pack_free, t / 19200, left, g_urgent_below);
    uint64_t card_fast_below = g_pack_mode == O2N_PACK_BURST_AUTO ? PACK_HURRY :
                               (g_pack_early ? 384ull : 128ull) << 20;
    bool fast = o2n_pack_card_fast(g_pack_mode, fall, left < card_fast_below, recent);
    uint64_t map_hint = __atomic_load_n(&g_pool_hint, __ATOMIC_ACQUIRE);
    uint64_t forecast_hint = t < g_pool_until && g_pool_margin > map_hint ? g_pool_margin : map_hint;
    uint64_t physical_target = g_pack_early && pack_ready() && !g_o2n_zram.disabled
                                   ? physical_pack_target(left, fall, forecast_hint,
                                                          (requests & O2N_WAIT_GPU) != 0,
                                                          g_urgent_below) : 0;
    /* Prediction alone buys a bounded non-pool slice. Do not promote
       heap discovery or relax refault protection on a velocity hint. */
    bool hold = hold_extra_pack(g_pack_mode, g_pack_policy.thrash, left, fall, oom, forecast_hint);
    uint64_t steady_target = hold ? physical_target : 0;
    if (hold) {
        physical_target = 0;
    }
    bool velocity_hint = !hold && g_pack_free.predict && g_pack_early && pack_ready() &&
                         !g_o2n_zram.disabled && !oom && !requests && !g_pressure;
    bool predict = velocity_hint && !physical_target;
    pack_policy_tick(t, left, oom, fall || physical_target, recent);
    o2n_pressure_sample(&g_pressure_sample, t, left, map_hint, fall, oom);
    bool map_pressure = map_hint && !o2n_gb_phys_fits(left, map_hint);
    if (g_o2n_zram.card) {
        heap_map_request(&g_o2n_zram.card->heap, left, requests);
    }
    unsigned ready = O2N_SCHED_BIT(O2N_SCHED_ZERO);
    if (g_own_on && g_o2n_zram.map) {
        ready |= O2N_SCHED_PACK;
    }
    if (o2n_lzram_requested() || o2n_lzram_sweep_pending()) {
        ready |= O2N_SCHED_BIT(O2N_SCHED_LAZY);
    }
    if (g_o2n_zram.card) {
        ready |= O2N_SCHED_BIT(g_o2n_zram.card->heap.restore_rescue ?
                               O2N_SCHED_RESCUE : O2N_SCHED_SPILL);
    }
    /* Preview the tick without aging domains on polls that never reach
       a pass. Only a dispatched pass advances the fairness counters. */
    O2nReclaimSched next_sched = g_tick_sched;
    g_tick_plan = schedule(&next_sched, left, fall, g_pressure || map_pressure || physical_target,
                           oom, ready);
    __atomic_store_n(&g_live_tier, g_tick_plan.tier, __ATOMIC_RELEASE);
    bool demand = card_tick(oom, left, fast || map_pressure || physical_target,
                            map_pressure, &g_tick_plan);
    if (!__atomic_exchange_n(&g_busy, 1, __ATOMIC_ACQUIRE)) {
        refault_poll(!demand && !oom && !o2n_restore_lock_wanted(), t / 19200, left);
        __atomic_store_n(&g_busy, 0, __ATOMIC_RELEASE);
    }
    if (o2n_wait_yield_to_card(requests, demand)) {
        return;
    }
    /* Do not queue behind faults or card reads. Recheck headroom while
       owning the physical mappings, then release after at most one map. */
    static u64 last_prime;
    if (!demand && g_ready && g_own_on && g_pack_early && g_o2n_zram.map && !oom &&
        (!last_prime || armTicksToNs(t - last_prime) >= (velocity_hint ? PACK_PHYS_GAP_NS : 100000000ull)) &&
        !requests && (!map_hint || velocity_hint) && !recent && !g_pressure &&
        (!physical_target || velocity_hint) && left >= PACK_HEADROOM &&
        !__atomic_load_n(&g_writer_busy, __ATOMIC_ACQUIRE) &&
        !o2n_restore_lock_wanted() && card_owner()) {
        last_prime = t;
        O2nLedgerQuery before = memory_query(false);
        if (before.valid && o2n_zram_prime_mode(&g_o2n_zram, before.free_bytes, velocity_hint)) {
            g_predict_primes += velocity_hint;
            if (velocity_hint) {
                g_predict_net -= O2N_ZRAM_SLAB;
            }
            O2nLedgerQuery after = memory_query(false);
            left = after.valid ? after.free_bytes : before.free_bytes - O2N_ZRAM_SLAB;
        }
        o2n_phys_released();
    }
    /* Give verified direct mappings a bounded turn before the heap scans.
       A demand read or a restore waiter may still take the next turn. */
    int64_t physical_net = 0;
    if ((physical_target || predict) && !demand) {
        physical_net = pack_physical(t, predict ? left + PACK_HEADROOM : physical_target,
                                     velocity_hint, predict, oom, fall);
        O2nLedgerQuery refreshed = memory_query(false);
        if (refreshed.valid) {
            left = refreshed.free_bytes;
        }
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
    uint64_t compact_got = left < (160ull << 20) ? compact(left, 0) : 0;
    left += compact_got;
    O2nBurstPlan plan = g_own_on && g_o2n_zram.map
                            ? pack_plan(left, oom, fall || physical_target, recent) : O2N_BURST_NO;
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
        O2nLedgerQuery refreshed = memory_query(false);
        if (refreshed.valid) {
            left = refreshed.free_bytes;
        }
        if (left >= PACK_BURST_BELOW || (plan == O2N_BURST_BAND && left >= O2N_PACK_BAND_TO)) {
            plan = O2N_BURST_NO;
            burst = false;
        }
    } else if (!oom && !burst && !ahead && !physical_target && g_pack_early && left >= RECLAIM_URGENT) {
        pack_early(left, fall);
    }
    uint64_t heap_got = 0;
    static u64 last_heap;
    static uint64_t last_heap_got;
    bool enabled = g_pack_early && g_pack_mode == O2N_PACK_BURST_AUTO;
    bool busy = demand || requests || o2n_restore_lock_wanted();
    bool urgent_heap = g_tick_plan.tier >= O2N_SCHED_URGENT || burst ||
                       __atomic_load_n(&g_o2n_commit.oom_want, __ATOMIC_ACQUIRE);
    bool heap_due = o2n_reclaim_heap_scan_due(left, last_heap_got, urgent_heap,
                                last_heap ? armTicksToNs(t - last_heap) : UINT64_MAX);
    bool discover = heap_due && o2n_lzram_requested() &&
                    __atomic_load_n(&g_o2n_commit.limit, __ATOMIC_ACQUIRE);
    if (g_ready && (o2n_lzram_sweep_pending() || discover) &&
        !__atomic_exchange_n(&g_busy, 1, __ATOMIC_ACQUIRE)) {
        if (discover) {
            last_heap = t;
        }
        g_pass_failed = oom;
        bool runway = o2n_heap_runway(enabled, g_urgent_below, left, busy || g_pressure);
        bool topup = o2n_heap_topup(enabled, g_pressure, busy, left);
        bool early = plan == O2N_BURST_FULL || o2n_pack_burst(g_pack_early, left, g_urgent_below);
        heap_got = o2n_lzram_tick(left, oom, early, runway, topup,
                                  discover ? g_tick_plan.budget[O2N_SCHED_LAZY] : 0);
        if (discover) {
            last_heap_got = heap_got;
        }
        g_pass_failed = false;
        __atomic_store_n(&g_busy, 0, __ATOMIC_RELEASE);
    }
    if (!oom && (!g_ready || (!ahead && left >= RECLAIM_BELOW))) {
        return;
    }
    u64 now = armGetSystemTick();
    /* Ordinary zero-page passes use the upstream headroom/yield cadence.
       The physical packing and failed-map paths have their own wakeups. */
    uint64_t every = o2n_rpace(left, 0, g_last_got).every_ns;
    /* Revisit sampled pages before a texture burst can consume the
       remaining headroom, even when the last zero scan yielded little. */
    if (g_own_on && g_o2n_zram.map &&
        (left < (192ull << 20) || burst ||
         (left < RECLAIM_URGENT && pack_early_recent(left)))) {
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
    if (g_tick_plan.tier >= O2N_SCHED_URGENT && fall && g_own_on && g_o2n_zram.map) {
        every = 100000000ull;
    }
    if (g_pressure) {
        every = (left < (40ull << 20) ? 50ull : 100ull) * 1000000;
    }
    if (!o2n_reclaim_sched_due(g_tick_plan.tier, g_last_pass != 0,
                               armTicksToNs(now - g_last_pass), every)) {
        return;
    }
    g_last_pass = now;
    g_tick_sched = next_sched;
    g_last_plan = g_tick_plan;
    if (oom) {
        g_stat.oom_passes++;
    }
    bool proactive = ahead && !burst && left >= RECLAIM_URGENT;
    uint64_t want = reclaim_target(left, oom, plan, proactive, hold ? steady_target : physical_target);
    bool ran = false;
    uint64_t refused0 = __atomic_load_n(&g_stat.refused, __ATOMIC_RELAXED);
    uint32_t rc0 = __atomic_exchange_n(&g_stat.last_rc, 0, __ATOMIC_RELAXED);
    /* Ring the graphics service before any batch pauses the game threads.
       Waiting for a GPU fence must also happen outside those pauses. */
    uint64_t gpu_before = 0, gpu_total = 0, ticket = 0;
    g_pool_passes += forecast;
    if (oom || forecast || left < RECLAIM_URGENT) {
        ticket = o2n_nvn_range_reclaim_request(oom, &gpu_before);
    }
    bool background = g_tick_plan.tier < O2N_SCHED_URGENT &&
                      (proactive || plan == O2N_BURST_BAND || (!burst && left >= g_urgent_below));
    O2nOomPass *adaptive_ptr = (requests & O2N_WAIT_MAP) && !(requests & O2N_WAIT_GPU) &&
                               !fall && !forecast ? &adaptive : NULL;
    /* Leave time for the next physical slice and card completion. */
    uint64_t slice = physical_target ? physical_slice_ns(left, !background || left < g_urgent_below,
                                                         fall, oom) : 0;
    uint64_t deadline = slice ? armGetSystemTick() + armNsToTicks(slice) : 0;
    uint64_t cpu_got = pass(want, background, oom, deadline, NULL, false, plan, fall, proactive, &ran,
                            adaptive_ptr, heap_got);
    if (proactive) {
        g_ahead_runs++;
        g_ahead_bytes += cpu_got;
        g_ahead_ticks += armGetSystemTick() - now;
    }
    bool gpu_done = !ticket || o2n_nvn_range_reclaim_done(ticket, &gpu_total);
    uint64_t relief = reclaimed_bytes(physical_net + (int64_t)(cpu_got + compact_got + heap_got));
    if (oom && relief < RECLAIM_NOW_WORTH && !gpu_done) {
        /* At the fault reserve, let the supervisor service the next restore
           pressure pass while the graphics thread works on its ticket. */
        bool spill_active = __atomic_load_n(&g_writer_busy, __ATOMIC_ACQUIRE);
        bool short_poll = (relief && (requests & O2N_WAIT_MAP) && !(requests & O2N_WAIT_GPU)) ||
                          (spill_active && left <= O2N_GB_FAULT_RESERVE) ||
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
        g_heap_only_passes += !got && !compact_got && physical_net <= 0 && heap_got;
        g_heap_pressure_bytes += heap_got;
        /* The physical-first slice already signalled its own releases, but
           must also count for backoff and the waiting map's empty budget. */
        g_oom_pass_got = reclaimed_bytes(physical_net + (int64_t)(got + heap_got + compact_got));
        if (g_o2n_zram.card) {
            heap_map_result(&g_o2n_zram.card->heap, adaptive_ptr != NULL, g_oom_pass_got, left);
        }
        g_oom_pass_at = armGetSystemTick();
        if (g_oom_pass_got) {
            __atomic_add_fetch(&g_o2n_commit.oom_answers, 1, __ATOMIC_RELEASE);
        }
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
        if (!g_oom_pass_got && (gpu_done || o2n_gfx_stuck()) &&
            (ran || !g_ready || !g_o2n_commit.enabled)) {
            __atomic_add_fetch(&g_o2n_commit.oom_empty, 1, __ATOMIC_RELEASE);
            __atomic_add_fetch(&g_o2n_commit.oom_answers, 1, __ATOMIC_RELEASE);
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
    if (last_rc == O2N_GATE_PAUSE_SLOW) {
        O2N_INFO("memory reclaim: a slow thread pause ended this pass early");
    } else if (last_rc) {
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
    return released + pass(want - released, false, failed, 0, NULL, true, O2N_BURST_NO, false, false, NULL, NULL, 0);
}

uint64_t o2n_heap_taken(void)
{
    return __atomic_load_n(&__malloc_current_mallinfo.arena, __ATOMIC_RELAXED);
}

uint64_t o2n_heap_in_use(uint64_t age_ns)
{
    static uint64_t counted, inside; /* when the free blocks were counted, their bytes */
    const uint64_t now = armGetSystemTick();
    const uint64_t at = __atomic_load_n(&counted, __ATOMIC_RELAXED);
    if (!at || armTicksToNs(now - at) >= age_ns) {
        const struct mallinfo mi = mallinfo();
        __atomic_store_n(&inside, (uint64_t)mi.fordblks, __ATOMIC_RELAXED);
        __atomic_store_n(&counted, now, __ATOMIC_RELAXED);
    }
    const uint64_t taken = o2n_heap_taken(), in = __atomic_load_n(&inside, __ATOMIC_RELAXED);
    return taken > in ? taken - in : 0;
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

/* Rebase each export so a lost log window cannot poison later snapshots.
   Sources are disjoint mapped storage classes, with offsets in their own
   packed resident set. No lifetime is inferred across samples. */
static void ledger_status(bool final, bool physical, uint64_t slabs, uint32_t slots,
                          uint64_t version)
{
    static O2nLedgerStream stream;
    static uint32_t sequence;
    uint32_t seq = ++sequence;
    uint64_t tick = armGetSystemTick();
    uint64_t restore, lazy = o2n_ledger_lazy(&restore);
    uint64_t arena = o2n_ledger_arena(), video = o2n_ledger_video();
    uint64_t reserve = o2n_reclaim_reserve_bytes(), audio = o2n_ledger_audio();
    O2nZram *z = &g_o2n_zram;
    uint64_t card = z->card ? o2n_reclaim_card_space(z->count) : 0;
    O2nLedgerQuery q = memory_query(false);
    uint64_t again;
    O2nLedgerBatch *b = &stream.bank[stream.active];
    if (z->map && (__atomic_load_n(&g_o2n_phys_owner, __ATOMIC_ACQUIRE) ||
                   version != __atomic_load_n(&g_o2n_phys_progress, __ATOMIC_ACQUIRE))) {
        physical = false;
        slabs = 0;
        slots = 0;
    }
    b->incomplete = !physical || audio > video || audio != o2n_ledger_audio() ||
                    video != o2n_ledger_video() || arena != o2n_ledger_arena() ||
                    lazy != o2n_ledger_lazy(&again) || restore != again ||
                    reserve != o2n_reclaim_reserve_bytes() ||
                    __atomic_load_n(&g_reserve_busy, __ATOMIC_ACQUIRE);
    uint64_t bytes[] = {slabs, card, lazy, restore, video, arena, reserve};
    for (unsigned i = 0; i < sizeof(bytes) / sizeof(bytes[0]); i++) {
        if (bytes[i]) {
            O2nLedgerSpan s = {{1, i + 1, (uint64_t)seq + 1}, 0, bytes[i]};
            o2n_ledger_append(b, s);
        }
    }
    b = o2n_ledger_flip(&stream);
    O2nLedgerResult result = o2n_ledger_reconcile(b, q);
    O2N_INFO("memory ledger: parts seq=%u slab=%lu card=%lu lazy=%lu restore=%lu video=%lu "
             "audio=%lu arena=%lu reserve=%lu romfs=%lu slots=%u physical=%u",
             seq, (unsigned long)slabs, (unsigned long)card, (unsigned long)lazy,
             (unsigned long)restore, (unsigned long)video, (unsigned long)audio,
             (unsigned long)arena, (unsigned long)reserve, (unsigned long)o2n_ledger_romfs(),
             slots, (unsigned)physical);
    for (uint32_t i = 0; i < b->count; i++) {
        const O2nLedgerSpan *s = &b->spans[i];
        O2N_INFO("memory ledger: change seq=%u boot=%u source=%u serial=%lu offset=%lu bytes=%lu",
                 seq, s->root.boot, s->root.source, (unsigned long)s->root.serial,
                 (unsigned long)s->offset, (unsigned long)s->bytes);
    }
    O2N_INFO("memory ledger: seq=%u tick=%lu frame=%u final=%u valid=%u rc=%u total=%lu used=%lu "
             "resident=%lu delta=%ld records=%u dropped=%u incomplete=%u",
             seq, (unsigned long)tick, (unsigned)__atomic_load_n(&g_o2n_gfx.frames, __ATOMIC_RELAXED),
             (unsigned)final, (unsigned)result.valid, (unsigned)q.rc, (unsigned long)q.total,
             (unsigned long)q.used, (unsigned long)result.resident, (long)result.delta,
             b->count, b->dropped, (unsigned)result.incomplete);
}

static void refault_status(const char *domain, const RefaultTable *table)
{
    for (unsigned sd = 0; sd < 2; sd++) {
        const uint64_t *n = table->buckets[sd];
        O2N_INFO("refault sampled: %s %s age_s=[0,2)/[2,5)/[5,8)/[8,30)/30+ %lu/%lu/%lu/%lu/%lu",
                 domain, sd ? "SD" : "RAM", (unsigned long)n[0], (unsigned long)n[1],
                 (unsigned long)n[2], (unsigned long)n[3], (unsigned long)n[4]);
    }
    O2N_INFO("hot guard: %s armed=%lu held=%lu bypass=%lu expired=%lu tracking_lost=%lu", domain,
             (unsigned long)table->armed, (unsigned long)table->held, (unsigned long)table->bypass,
             (unsigned long)table->expired, (unsigned long)table->lost);
}

/* Snapshot the owner-only counters with the other zram stats. Walk NVN
   and format the line only after releasing the physical owner. */
static void memory_pressure_status(O2nMemCounters *now, unsigned quota, unsigned limit, unsigned pending,
                                   unsigned peak, unsigned slots, unsigned capacity, unsigned pairs)
{
    now->free_bytes = free_bytes();
    now->read_ms = sd_read_ticks() / 19200;
    now->write_ms = __atomic_load_n(&g_o2n_cardq.piece_ticks, __ATOMIC_RELAXED) / 19200;
    for (unsigned i = 0; i < 4; ++i) {
        now->raw.tier_windows[i] = __atomic_load_n(&g_raw_windows.tier_windows[i], __ATOMIC_RELAXED);
    }
    now->raw.emergency_promotions = __atomic_load_n(&g_raw_windows.emergency_promotions, __ATOMIC_RELAXED);
    O2nMemDelta d = o2n_mem_telemetry_delta(&g_mem_prev, now);
    g_mem_prev = *now;
    /* Same protected spans as the pinned total, including overlapping aliases. */
    O2nNvnPinned pinned = {0};
    o2n_nvn_gpu_pinned(&pinned);
    uint64_t gpu = o2n_nvn_pinned_total(&pinned);
    O2N_INFO_LONG("memory pressure: incomp_chunks=%lu incomp_kib_s=%lu raw_tier=%u raw_quota=%u "
                  "raw_written=%lu raw_kib_s=%lu rej_age=%lu rej_hot=%lu rej_quota=%lu "
                  "rej_staging=%lu rej_card=%lu rej_read_prio=%lu rej_changed=%lu "
                  "reclaimed_kib=%lu restored_kib=%lu net_kib=%ld free_mib=%lu free_delta_mib=%ld "
                  "sd_qdepth=%u/%u log_slots=%u/%u sd_read_ms=%lu sd_write_ms=%lu "
                  "refaults=%lu gpu_pinned_mib=%lu reserve_mib=%lu free_pairs=%u "
                  "raw_tier_windows=%lu/%lu/%lu/%lu raw_emergency_promotions=%lu "
                  "raw_block_read=%lu raw_block_write=%lu raw_block_pairs=%lu "
                  "rej_pending_limit=%lu rej_stage_full=%lu",
                  (unsigned long)d.incomp_chunks, (unsigned long)d.incomp_kib_s, quota / 4, quota,
                  (unsigned long)d.raw_written, (unsigned long)d.raw_kib_s,
                  (unsigned long)d.rejected[O2N_RAW_AGE], (unsigned long)d.rejected[O2N_RAW_HOT],
                  (unsigned long)d.rejected[O2N_RAW_QUOTA], (unsigned long)d.rejected[O2N_RAW_STAGING],
                  (unsigned long)d.rejected[O2N_RAW_CARD], (unsigned long)d.rejected[O2N_RAW_READ_PRIO],
                  (unsigned long)d.rejected[O2N_RAW_CHANGED], (unsigned long)d.reclaimed_kib,
                  (unsigned long)d.restored_kib, (long)d.net_kib, (unsigned long)d.free_mib,
                  (long)d.free_delta_mib, pending, peak, slots, capacity, (unsigned long)d.sd_read_ms,
                  (unsigned long)d.sd_write_ms, (unsigned long)d.refaults, (unsigned long)(gpu >> 20),
                  (unsigned long)((O2N_GB_FAULT_RESERVE + O2N_GB_IPC_RESERVE) >> 20), pairs,
                  (unsigned long)d.raw.tier_windows[0], (unsigned long)d.raw.tier_windows[1],
                  (unsigned long)d.raw.tier_windows[2], (unsigned long)d.raw.tier_windows[3],
                  (unsigned long)d.raw.emergency_promotions,
                  (unsigned long)d.rejected[O2N_RAW_BLOCK_READ], (unsigned long)d.rejected[O2N_RAW_BLOCK_WRITE],
                  (unsigned long)d.rejected[O2N_RAW_BLOCK_PAIRS], (unsigned long)d.rejected[O2N_RAW_PENDING_LIMIT],
                  (unsigned long)d.rejected[O2N_RAW_STAGE_FULL]);
    O2N_INFO("memory pressure: gpu_pinned_kib=%lu flags 0xe2=%lu 0xa1=%lu 0x21=%lu other=%lu",
             (unsigned long)(gpu >> 10), (unsigned long)(pinned.bytes[O2N_NV_PIN_E2] >> 10),
             (unsigned long)(pinned.bytes[O2N_NV_PIN_A1] >> 10),
             (unsigned long)(pinned.bytes[O2N_NV_PIN_21] >> 10),
             (unsigned long)(pinned.bytes[O2N_NV_PIN_OTHER] >> 10));
    static const char *const rates[] = {"1", "2", "4", "8"};
    const char *mode = g_raw_rate ? rates[o2n_raw_tier_index(quota)] : g_raw_adaptive ? "auto" : "legacy";
    O2N_INFO("zram card: raw_rate_mode=%s raw_target_kib_s=%u raw_admitted_kib_s=%lu raw_actual_kib_s=%lu "
             "raw_pending_limit=%u raw_pending_peak=%u raw_block_romfs=%lu",
             mode, quota * 64000u / O2N_RAW_WINDOW_MS, (unsigned long)d.raw_admitted_kib_s,
             (unsigned long)d.raw_kib_s, limit, peak, (unsigned long)d.rejected[O2N_RAW_BLOCK_ROMFS]);
}

static unsigned long card_us(uint64_t ticks)
{
    return (unsigned long)(armTicksToNs(ticks) / 1000);
}

static void card_timing_status(O2nZramCard *c)
{
    if (!c) {
        return;
    }
    O2N_INFO("zram card: batch_limit=%u write_piece_kib=%u",
             __atomic_load_n(&g_write_batch_limit, __ATOMIC_RELAXED),
             __atomic_load_n(&g_write_piece_kib, __ATOMIC_RELAXED));
    O2nCardSample write = o2n_card_sample(&g_card_write_lock);
    O2nCardSample flush = o2n_card_sample(&g_card_flush_lock);
    O2nCardSample read = o2n_card_sample(&g_card_read_lock);
    O2nCardSample stage = o2n_card_sample(&c->residence);
    O2nCardSample batch = o2n_card_sample(&c->batch_records);
    O2N_INFO_LONG("zram card: write_lock_max_us=%lu flush_lock_max_us=%lu read_lock_wait_us=%lu "
                  "read_lock_wait_count=%lu stage_residence_us=%lu stage_residence_mean_us=%lu "
                  "write_batch_records=%lu write_batch_records_max=%lu ext_read_yields=%lu "
                  "write_lock_run_max_us=%lu flush_lock_run_max_us=%lu read_lock_wait_run_max_us=%lu "
                  "read_lock_wait_run_count=%lu stage_residence_run_max_us=%lu stage_residence_run_mean_us=%lu "
                  "write_batch_records_run_mean=%lu write_batch_records_run_max=%lu",
                  card_us(write.peak), card_us(flush.peak), card_us(read.peak), (unsigned long)read.count,
                  card_us(stage.peak), card_us(stage.mean), (unsigned long)batch.mean, (unsigned long)batch.peak,
                  (unsigned long)__atomic_load_n(&g_card_ext_read_yields, __ATOMIC_RELAXED),
                  card_us(write.run_peak), card_us(flush.run_peak), card_us(read.run_peak),
                  (unsigned long)read.run_count, card_us(stage.run_peak), card_us(stage.run_mean),
                  (unsigned long)batch.run_mean, (unsigned long)batch.run_peak);
}

void o2n_reclaim_log_status(bool final)
{
    card_timing_status(g_o2n_zram.card);
    o2n_lzram_log_status(final);
    refault_status("own", &g_refault_own);
    refault_status("lazy", &g_refault_lazy);
    O2N_INFO("reclaim velocity: drop_MiB_s_50/100/250ms=%lu/%lu/%lu predict=%u slices=%lu net_KiB=%ld "
             "primed_slabs=%lu productive=%lu overlap=%lu overlap_net_KiB=%ld",
             (unsigned long)g_pack_free.rate[0], (unsigned long)g_pack_free.rate[1],
             (unsigned long)g_pack_free.rate[2], (unsigned)g_pack_free.predict,
             (unsigned long)g_predict_slices, (long)(g_predict_net / 1024),
             (unsigned long)g_predict_primes, (unsigned long)g_predict_productive,
             (unsigned long)g_predict_overlap, (long)(g_predict_overlap_net / 1024));
    char wait_line[512];
    o2n_mem_wait_brief(wait_line, sizeof(wait_line));
    O2N_INFO_LONG("memory waits: %s", wait_line);
    const uint64_t *samples = g_pressure_sample.samples;
    O2N_INFO("memory shadow: normal=%lu watch=%lu tight=%lu recovering=%lu peak_hint_KiB=%lu",
             (unsigned long)samples[0], (unsigned long)samples[1], (unsigned long)samples[2],
             (unsigned long)samples[3], (unsigned long)(g_pressure_sample.peak_hint >> 10));
    for (unsigned i = 0; i < 2; ++i) {
        uint64_t n;
        uint32_t p95 = o2n_read_latency_p95(&g_read_latency[i], &n);
        if (n) {
            O2N_INFO("card demand latency: %s count=%lu p95_ms%s%u", i ? "heap" : "physical",
                     (unsigned long)n, p95 == UINT32_MAX ? ">" : "<=", p95 == UINT32_MAX ? 8192u : p95);
        }
    }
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
                 "flushes=%lu, flush_errors=%lu, freed_KiB=%lu, raw_spilled=%lu, slab_fallback=%lu",
                 (unsigned long)(c ? __atomic_load_n(&c->spilled_chunks, __ATOMIC_RELAXED) : 0),
                 (unsigned long)(c ? __atomic_load_n(&c->staged_back, __ATOMIC_RELAXED) : 0),
                 (unsigned long)(c ? __atomic_load_n(&c->card_bytes, __ATOMIC_RELAXED) : 0),
                 (unsigned long)(c ? __atomic_load_n(&c->card_io_errors, __ATOMIC_RELAXED) : 1),
                 (unsigned long)__atomic_load_n(&g_card_flushes, __ATOMIC_RELAXED),
                 (unsigned long)__atomic_load_n(&g_card_flush_errors, __ATOMIC_RELAXED),
                 (unsigned long)(__atomic_load_n(&g_card_freed, __ATOMIC_RELAXED) >> 10),
                 (unsigned long)(c ? __atomic_load_n(&c->raw_spilled, __ATOMIC_RELAXED) : 0),
                 (unsigned long)(c ? __atomic_load_n(&c->fallback_chunks, __ATOMIC_RELAXED) : 0));
        if (c) {
            O2N_INFO("zram card: shared demand reads=%lu max_file_lock_us=%lu",
                     (unsigned long)__atomic_load_n(&g_card_demand_reads, __ATOMIC_RELAXED),
                     (unsigned long)(armTicksToNs(__atomic_load_n(&g_card_demand_lock_ticks,
                                                                  __ATOMIC_RELAXED)) / 1000));
            O2N_INFO("slab fallback: emergency_staged=%lu policy_denied=%lu",
                     (unsigned long)__atomic_load_n(&c->emergency_chunks, __ATOMIC_RELAXED),
                     (unsigned long)__atomic_load_n(&c->fallback_denied, __ATOMIC_RELAXED));
        }
    }
    if (c && __atomic_load_n(&c->heap.age, __ATOMIC_ACQUIRE)) {
        O2N_INFO("heap card emergency request: pressure=%lu deferred=%lu recovered=%lu",
                 (unsigned long)__atomic_load_n(&c->heap.emergency_requests, __ATOMIC_RELAXED),
                 (unsigned long)__atomic_load_n(&c->heap.emergency_deferred, __ATOMIC_RELAXED),
                 (unsigned long)__atomic_load_n(&c->heap.emergency_recovered, __ATOMIC_RELAXED));
        O2N_INFO("heap card emergency: scans=%lu queued=%lu published=%lu blocked=%lu full=%lu budget=%lu empty=%lu",
                 (unsigned long)__atomic_load_n(&c->heap.emergency_scans, __ATOMIC_RELAXED),
                 (unsigned long)__atomic_load_n(&c->heap.emergency_queued, __ATOMIC_RELAXED),
                 (unsigned long)__atomic_load_n(&c->heap.emergency_spilled, __ATOMIC_RELAXED),
                 (unsigned long)__atomic_load_n(&c->heap.emergency_blocked, __ATOMIC_RELAXED),
                 (unsigned long)__atomic_load_n(&c->heap.emergency_full, __ATOMIC_RELAXED),
                 (unsigned long)__atomic_load_n(&c->heap.emergency_budget, __ATOMIC_RELAXED),
                 (unsigned long)__atomic_load_n(&c->heap.emergency_empty, __ATOMIC_RELAXED));
        O2N_INFO("heap card: spilled=%lu restored=%lu released_KiB=%lu cache_acquires=%lu evictions=%lu",
                 (unsigned long)__atomic_load_n(&c->heap.spilled, __ATOMIC_RELAXED),
                 (unsigned long)__atomic_load_n(&c->heap.restored, __ATOMIC_RELAXED),
                 (unsigned long)(__atomic_load_n(&c->heap.saved, __ATOMIC_RELAXED) >> 10),
                 (unsigned long)__atomic_load_n(&c->heap.read_hits, __ATOMIC_RELAXED),
                 (unsigned long)__atomic_load_n(&c->heap.read_evictions, __ATOMIC_RELAXED));
    }
    if (g_reserve.target) {
        O2N_INFO("memory reserve: held %lu/%lu MiB, acquisitions %u, releases %u",
                 (unsigned long)(o2n_reclaim_reserve_bytes() >> 20),
                 (unsigned long)(g_reserve.target >> 20),
                 __atomic_load_n(&g_reserve.acquisitions, __ATOMIC_RELAXED),
                 __atomic_load_n(&g_reserve.releases, __ATOMIC_RELAXED));
    }
    O2N_INFO("memory reclaim: m12_throttled=%lu m12_bypass=%lu m12_net_kib=%ld m12_fast=%lu "
             "m12_free_delta_mib=%ld", (unsigned long)g_net_throttled, (unsigned long)g_net_bypassed,
             (long)g_net_scan.net_kib, (unsigned long)g_net_scan.fast, (long)g_net_scan.free_delta_mib);
    O2N_INFO("memory reclaim: zero_budget_reductions %lu, early_pack_skips %lu",
             (unsigned long)g_zero_feedback.reduced, (unsigned long)g_early_skips);
    O2N_INFO("memory reclaim: pause budget yields %lu, prescan budget yields %lu (regular slice %lu us)",
             (unsigned long)g_stat.pause_budget_yields,
             (unsigned long)g_stat.prescan_budget_yields,
             (unsigned long)(O2N_RECLAIM_BG_PAUSE_NS / 1000));
    O2N_INFO("memory reclaim: scan_read_bursts=%lu scan_read_prio_boosts=%lu "
             "scan_read_fault_overlaps=%lu scan_low_fault_overlap=%lu",
             (unsigned long)g_scan_reads.bursts, (unsigned long)g_scan_reads.boosted,
             (unsigned long)g_scan_reads.overlap, (unsigned long)g_scan_reads.low_overlap);
    O2N_INFO("memory reclaim: zero_region_skips %lu, zero_cool_skips %lu",
             (unsigned long)g_zero_region_skips, (unsigned long)g_zero_cool_skips);
    O2N_INFO("memory reclaim: burst_passes %lu, burst_reclaimed %lu bytes, futile_skips %lu",
             (unsigned long)__atomic_load_n(&g_burst_passes, __ATOMIC_RELAXED),
             (unsigned long)__atomic_load_n(&g_burst_reclaimed, __ATOMIC_RELAXED),
             (unsigned long)__atomic_load_n(&g_futile_skips, __ATOMIC_RELAXED));
    O2N_INFO("memory reclaim: physical pressure passes %lu, reclaimed %lu KiB",
             (unsigned long)__atomic_load_n(&g_phys_passes, __ATOMIC_RELAXED),
             (unsigned long)(__atomic_load_n(&g_phys_bytes, __ATOMIC_RELAXED) >> 10));
    if (g_o2n_gb.life && o2n_gb_try_reclaim(&g_o2n_phys_owner)) {
        const O2nPhysLife *life = g_o2n_gb.life;
        uint32_t ranges = life->count, peak = life->peak, missed = life->missed;
        uint32_t serial = life->serial, grouped = life->grouped;
        uint64_t pages = life->pages, stale = life->stale, unknown = life->unknown;
        o2n_phys_released();
        O2N_INFO("physical ownership: ranges=%u peak=%u epoch=%u tracked_KiB=%lu "
                 "missed=%u grouped=%u stale_samples=%lu unknown_samples=%lu", ranges, peak, serial,
                 (unsigned long)(pages * (O2N_COMMIT_PAGE / 1024)), missed, grouped,
                 (unsigned long)stale, (unsigned long)unknown);
    }
    bool physical = z->map && o2n_gb_try_reclaim(&g_o2n_phys_owner);
    if (!physical) {
        ledger_status(final, !z->map, 0, 0, 0);
    } else {
        uint64_t n = z->chunks, bytes = z->payload, slabs = z->slabs, faults = z->faults;
        O2nZramStats stats = o2n_zram_stats(z);
        uint64_t repeats = z->repeats, hits = z->cooldown_hits, compacted = z->compacted_slabs;
        uint64_t moved = z->moved_chunks, reclaimed = z->compacted_bytes;
        unsigned spares = z->spares;
        uint64_t denied = z->slab_denied, errors = z->slab_errors, stores = z->store_failures;
        uint64_t policy = c ? __atomic_load_n(&c->fallback_denied, __ATOMIC_RELAXED) : 0;
        uint64_t age = z->age_skips, fast5 = z->fast_refaults_5s, fast30 = z->fast_refaults_30s;
        uint64_t reject5 = z->hot_rejects_5s, reject30 = z->hot_rejects_30s;
        uint64_t skips = z->skips, races = z->races, failures = z->failures;
        uint64_t samples[O2N_HEAT_COUNT];
        memcpy(samples, z->heat_stats.samples, sizeof(samples));
        uint32_t slots = c ? c->log.taken : 0, raw = c ? c->raw_pending : 0;
        uint32_t capacity = c ? c->log.nslots : 0;
        uint32_t pairs = c && c->packed_log ? c->log.free_pairs : 0;
        unsigned peak = z->raw_peak, quota = o2n_raw_quota(&g_raw_spill);
        unsigned limit = c ? o2n_card_cold_slots(c) : 0;
        if (limit > g_raw_spill.pending_limit) {
            limit = g_raw_spill.pending_limit;
        }
        z->raw_peak = raw;
        O2nMemCounters memory = {
            .ms = armGetSystemTick() / 19200, .incomp_chunks = z->incomp_chunks,
            .raw_admitted = g_raw_spill.admitted,
            .raw_written = c ? __atomic_load_n(&c->raw_spilled, __ATOMIC_RELAXED) : 0,
            .reclaimed_bytes = __atomic_load_n(&g_o2n_gb.reclaimed, __ATOMIC_RELAXED),
            .restored_bytes = __atomic_load_n(&g_o2n_gb.taken, __ATOMIC_RELAXED),
            .refaults = faults,
        };
        memcpy(memory.rejected, z->raw_rejected, sizeof(memory.rejected));
        uint64_t written = c ? c->heap.written : 0;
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
        uint64_t version = __atomic_load_n(&g_o2n_phys_progress, __ATOMIC_RELAXED) + 1;
        o2n_phys_released();
        ledger_status(final, true, slabs, slots, version);
        memory_pressure_status(&memory, quota, limit, raw, peak, slots, capacity, pairs);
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
        if (capacity) {
            O2N_INFO("card occupancy: log_slots=%u/%u raw_pending=%u heap_written_KiB=%lu metadata_KiB=%lu",
                     slots, capacity, raw, (unsigned long)(written >> 10),
                     (unsigned long)(o2n_reclaim_card_space(z->count) >> 10));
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
        O2N_INFO("memory zram: hot_rejects_5s=%lu hot_rejects_30s=%lu",
                 (unsigned long)reject5, (unsigned long)reject30);
        O2N_INFO("memory zram: failed stores %lu (raw staging unavailable %lu, policy denied %lu)",
                 (unsigned long)stores, (unsigned long)(stores - policy), (unsigned long)policy);
        O2N_INFO("memory zram: Application slabs %lu MiB", (unsigned long)(slabs >> 20));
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
    const uint64_t most = __atomic_load_n(&__malloc_max_sbrked_mem, __ATOMIC_RELAXED);
    if (most > g_heap_logged || final) {
        g_heap_logged = most;
        O2N_INFO("memory: the runtime heap had at most %lu KiB taken (of %lu MiB), %lu KiB in use "
                 "now",
                 (unsigned long)(most >> 10), (unsigned long)(O2N_LAUNCHER_HEAP >> 20),
                 (unsigned long)(o2n_heap_in_use(0) >> 10));
    }
    if (!g_ready || !__atomic_load_n(&g_stat.passes, __ATOMIC_RELAXED)) {
        return;
    }
    O2nLedgerQuery ram = memory_query(false), kernel = memory_query(true);
    if (!ram.valid || !kernel.valid) {
        O2N_INFO("memory reclaim: ram_valid=%u ram_rc=%u kernel_valid=%u kernel_rc=%u",
                 (unsigned)ram.valid, (unsigned)ram.rc, (unsigned)kernel.valid, (unsigned)kernel.rc);
        return;
    }
    static const char *const tiers[] = {"normal", "watch", "tight", "urgent", "oom"};
    O2N_INFO_LONG("memory reclaim: %lu MiB given back in %lu passes (%lu pauses, longest %lu us; %lu "
             "for memory pressure); %lu MiB free, system resource %lu KiB left%s, "
             "sched=%s zero=%u lazy=%u own=%u gpu=%u sd=%u rescue=%u",
             (unsigned long)(o2n_reclaim_bytes() >> 20), (unsigned long)__atomic_load_n(&g_stat.passes, __ATOMIC_RELAXED),
             (unsigned long)g_stat.pauses, (unsigned long)(g_stat.pause_ns_max / 1000),
             (unsigned long)g_stat.oom_passes, (unsigned long)(ram.free_bytes >> 20),
             (unsigned long)(kernel.free_bytes >> 10), final ? "; final" : "",
             tiers[g_last_plan.tier], g_last_plan.budget[O2N_SCHED_ZERO],
             g_last_plan.budget[O2N_SCHED_LAZY], g_last_plan.budget[O2N_SCHED_OWN],
             g_last_plan.budget[O2N_SCHED_GPU], g_last_plan.budget[O2N_SCHED_SPILL],
             g_last_plan.budget[O2N_SCHED_RESCUE]);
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
    return !probe_query(&mi, addr) &&
           (mi.type == MemType_Heap ||
            (mi.type == MemType_ModuleCodeMutable && o2n_heap_inside(addr, size))) &&
           mi.perm == Perm_Rw &&
           mi.attr == 0 && mi.addr <= addr && addr + size <= mi.addr + mi.size;
}

static uint32_t probe_map(uint64_t addr, uint64_t size)
{
    return probe_result(o2n_commit_svc_map(addr, size));
}

static uint32_t probe_unmap(uint64_t addr, uint64_t size)
{
    return probe_result(o2n_heap_unmap(addr, size));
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
    if (o2n_heap_inside(addr, size)) {
        return probe_unmap(addr, size);
    }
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
    if (slab) {
        O2nLedgerQuery sample = memory_query(false);
        if (!sample.valid) {
            return O2N_COMMIT_RC_RESTORE;
        }
        if (!o2n_zram_slab_allow(z, sample.free_bytes, size, g_phys_first)) {
            z->slab_denied++;
            return O2N_COMMIT_RC_LIMIT;
        }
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
    z->hot_rejects_5s = z->hot_rejects_30s = 0;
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
    static O2nPhysLife life;
    life.pools = o2n_nvn_live_pool_spans;
    g_o2n_gb.life = &life;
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
    g_own_words = o2n_gb_words(g_own_exclusion_end - g_own_lo);
    if (g_own_words) {
        g_own_pools = calloc(2 * g_own_words, sizeof(uint64_t));
        if (g_own_pools) {
            g_held_own = g_own_pools + g_own_words;
        } else {
            O2N_ERR("memory reclaim: no memory for own-memory exclusions (%zu words)", g_own_words);
            g_own_lo = g_own_hi = g_own_exclusion_end = 0;
            g_own_words = 0;
        }
    }
    o2n_commit_set_holes(c, holes);
    if (!self_test()) {
        o2n_commit_set_holes(c, NULL);
        free(g_own_pools);
        g_own_pools = g_held_own = NULL;
        free(holes);
        O2N_ERR("memory reclaim: self-test failed; reclaims are off");
        return false;
    }
    g_refault_lazy.release_skip = o2n_lzram_clear_refault_skip;
    g_ready = true;
    return true;
}
#endif /* O2N_RECLAIM_BUDGET_TEST */
