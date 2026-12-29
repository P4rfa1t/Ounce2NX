#pragma once

/*
 * Memory reclaim: when the process runs short, all-zero pages of the game's
 * lazy heap are given back to the system (src/runtime/reclaim.c). A page the
 * game touches again is mapped afresh and reads zero, as before.
 *
 * A pass first finds runs of zero pages while the game runs, then pauses the
 * game's threads for a few milliseconds at a time and, for each run that no
 * SVC in flight names (o2n_gate_inflight) and that lies outside every NVN
 * memory pool, makes it read-only, checks it again and unmaps it
 * (o2n_commit_reclaim). Pages the kernel or a device holds (IPC, transfer
 * memory, device mappings) fail the kernel's checks and are kept.
 */

#include <stdbool.h>
#include <stdint.h>

#include "o2n/commit.h"
#include "o2n/gpu_cold_pool.h"
/* Configure once before starting the game. */
void o2n_reclaim_audit_enable(bool enabled, bool hold);
void o2n_reclaim_card_setup(const char *dir, uint32_t mib, uint32_t below, uint32_t piece_kib,
                           uint32_t layout, bool warm, bool heap);
uint64_t o2n_reclaim_card_space(uint64_t count);
void o2n_reclaim_card_start(void);
void o2n_reclaim_card_stop(void);
void o2n_reclaim_set_reserve_mib(uint32_t mib);
uint64_t o2n_reclaim_reserve_bytes(void);
uint64_t o2n_reclaim_release_reserve(uint64_t want);

/* The caller serializes changes and publishes held only after the SVC succeeds. */
typedef struct {
    uint64_t target, held, released_at_ms;
    uint32_t acquisitions, releases;
} O2nReserve;

static inline bool o2n_reserve_urgent(bool failed, uint64_t free_bytes)
{
    return failed || free_bytes < (32ull << 20);
}

static inline uint64_t o2n_reserve_take(const O2nReserve *r, uint64_t free_bytes,
                                       uint64_t mark, uint64_t now_ms, uint32_t frame)
{
    uint64_t missing = r->target - r->held;
    if (!frame || (r->releases && now_ms - r->released_at_ms < 10000) ||
        free_bytes < mark + (64ull << 20) + missing) {
        return 0;
    }
    return missing;
}

static inline uint64_t o2n_reserve_give(const O2nReserve *r, uint64_t want)
{
    uint64_t n = want < (16ull << 20) ? (16ull << 20) : want;
    return n >= r->held ? r->held : (n + 4095) & ~4095ull;
}

static inline void o2n_reserve_publish(O2nReserve *r, uint64_t held, uint64_t now_ms)
{
    if (held < r->held) {
        r->released_at_ms = now_ms;
        __atomic_add_fetch(&r->releases, 1, __ATOMIC_RELAXED);
    } else if (held > r->held) {
        __atomic_add_fetch(&r->acquisitions, 1, __ATOMIC_RELAXED);
    }
    __atomic_store_n(&r->held, held, __ATOMIC_RELEASE);
}

/* Allocates the pass's bookkeeping and turns partial-chunk reclaims on.
   Launcher thread, after the lazy heap is set up. Returns false (and logs)
   if it cannot; reclaims are then off. */
bool o2n_reclaim_init(void);

/* With lazy memory: passes also give back all-zero 64 KiB chunks of the
   memory the game maps itself (o2n_gb_reclaim), after a boot self-test; a
   game that maps nothing itself is not touched by it. Launcher thread,
   after o2n_reclaim_init. Returns false if the test ran and failed. */
bool o2n_reclaim_own(void);
bool o2n_reclaim_boot_ok(void);
const char *o2n_reclaim_boot_status(void);

/* The exception entry requests OOM passes only while supervise() can run them. */
extern uint32_t g_o2n_reclaim_supervised;

typedef struct {
    uint64_t tls, pc, far;
} O2nReclaimProbe;

#ifdef __SWITCH__
__attribute__((always_inline, target("general-regs-only")))
#endif
static inline bool o2n_reclaim_probe_matches(const O2nReclaimProbe *p, uint64_t tls,
                                            uint64_t pc, uint64_t far, uint32_t esr)
{
    return p->tls && tls == p->tls && pc == p->pc && far == p->far &&
           (esr >> 26) == 0x24 && !(esr & (1u << 10)); /* EL0 data abort, FAR valid */
}

/* Supervisor thread, every poll: a pass when the free memory is below the
   reclaim mark (and the last pass is not too recent). */
void o2n_reclaim_tick(void);
/* Pace ordinary lazy-heap discovery independently of card polling and sweeps. */
bool o2n_reclaim_heap_scan_due(uint64_t left, uint64_t last_got, bool pressure,
                               uint64_t elapsed_ns);
bool o2n_reclaim_texture_idle(uint64_t left);
/* Whether a pass for a failed map (oom_want, o2n/commit.h) may run now: the
   last one was 20 ms ago and gave memory back, or 100 ms ago. With
   memory_wait_wake the supervisor runs its tick at once when it may. */
bool o2n_reclaim_oom_ready(void);

/* Absolute system ticks. A busy supervisor is observed, never joined. */
void o2n_reclaim_note_image(uint64_t addr, uint64_t size, uint32_t serial);
uint32_t o2n_reclaim_generation(void);
uint64_t o2n_reclaim_emergency(uint64_t want, uint64_t deadline, bool *busy);

/* GPU service thread, after releasing the physical owner. Pass the current
   deficit (including reserve), estimated total burst deficit and an absolute
   tick deadline (zero uses the default 23 ms slice). Returns bytes reclaimed.
   Busy callers can observe generation as for emergency. Set final_retry only
   on an urgent last attempt to allow one bypass per empty-sweep cooldown. */
uint64_t o2n_reclaim_burst_gpu_backing(uint64_t needed_bytes, uint64_t burst_hint_bytes,
                                       uint32_t frame_id, uint64_t deadline,
                                       bool final_retry, bool *busy);

/* Above the low watermark an OOM wake may just mean a blocked restore.
   Bound the supervisor sweep, not the caller's own emergency deadline. */
static inline uint64_t o2n_reclaim_slice_ns(bool failed, bool service, uint64_t available)
{
    return failed && !service && available >= (128ull << 20) ? 16000000ull : 0;
}

/* Regular supervisor pauses share the budget with their setup. A single
   protect/scan/unmap operation must still finish before threads resume. */
#define O2N_RECLAIM_BG_PAUSE_NS 2000000ull
static inline uint64_t o2n_reclaim_pause_budget(uint64_t requested, bool background,
                                               bool failed, bool service)
{
    return background && !failed && !service && requested > O2N_RECLAIM_BG_PAUSE_NS
               ? O2N_RECLAIM_BG_PAUSE_NS : requested;
}

/* Keep the fast path for a rapid fall or the last 32 MiB, even inside
   the hurry band. Service requests and failed maps retain their deadlines. */
static inline bool o2n_reclaim_paced(bool failed, bool service, bool falling, uint64_t available)
{
    return !failed && !service && !falling && available > (32ull << 20);
}

/* Limit stable supervisor sweeps above the low watermark. Reserve the
   second half for compression so fragmented zero runs cannot starve it. */
static inline uint64_t o2n_reclaim_regular_ns(bool paced, uint64_t available)
{
    return paced && available >= (128ull << 20) ? 120000000ull : 0;
}

static inline void o2n_reclaim_pace(uint64_t *pause_ns, uint64_t *gap_ns)
{
    if (*pause_ns > 4000000ull) {
        *pause_ns = 4000000ull;
    }
    if (*gap_ns < 16000000ull) {
        *gap_ns = 16000000ull;
    }
}

/* A failed allocation can use zeroed finalized data after a complete zero-page scan
   even when that scan found some, but fewer than the target bytes. */
static inline bool o2n_reclaim_kept_needed(bool failed, bool stopped, uint64_t got,
                                           uint64_t want)
{
    return failed && !stopped && got < want;
}

/* A pass now, aiming for want bytes, from a runtime thread. After a failed
   map, a short zero-page scan may be topped up with finalized-pool data
   with no observed reuse. The supervisor packs any remaining shortfall.
   Returns only the bytes given back synchronously. Rate limited. */
uint64_t o2n_reclaim_now(uint64_t want, bool failed);

/* Service thread: give back whole, all-zero lazy chunks in this range.
   The caller has excluded GPU mappings and keeps them out until return. */
uint64_t o2n_reclaim_pool_zeros(uint64_t addr, uint64_t size);

/* Times the game's threads were paused for a reclaim so far (any thread). */
uint64_t o2n_reclaim_pauses(void);
/* Nanoseconds the game's threads were held for reclaim batches so far. */
uint64_t o2n_reclaim_pause_ns(void);
/* Passes so far in the urgent form (not the background one), and of those
   the ones made for a thread waiting for memory or a failed map. */
uint64_t o2n_reclaim_urgent_passes(void);

static inline bool o2n_gpu_cold_pressure(bool enabled, uint64_t left)
{
    return enabled && left < (192ull << 20);
}

static inline bool o2n_gpu_cold_allowed(uint64_t size, uint32_t idle, int live,
                                        bool writable, bool fenced)
{
    return size >= O2N_GPU_COLD_MIN && idle >= 300 && live == 0 && !writable && fenced;
}

/* The graphics mailbox must yield after a short backing attempt even when
   reclaim is still making progress. The supervisor's urgent work continues. */
#define O2N_GPU_BACKING_MAX_MS 200u

static inline unsigned o2n_gpu_backing_cap(unsigned ms)
{
    return ms < O2N_GPU_BACKING_MAX_MS ? ms : O2N_GPU_BACKING_MAX_MS;
}

/* Partial or full backing alone is not evidence of a drained texture pool.
   In particular 0xe2 carries NVN_POOL_SHADER_CODE, so a drained texture
   history cannot establish that no shader code or opaque addresses exist. */
static inline bool o2n_gpu_cold_partial(uint32_t flags, uint64_t size, uint64_t pages,
                                        uint64_t texture_bytes, bool drained)
{
    return flags == 0x21 && !(size & 65535u) && pages && pages <= size / 4096 &&
           texture_bytes && drained;
}

/* Multiple blockers can apply to one periodic sample. Do not confuse
   the whole-pool LZ4 diagnostics with partial chunk eligibility. */
enum {
    O2N_COLD_FLAGS = 1u, O2N_COLD_BACKING = 2u, O2N_COLD_UNTRACKED = 4u,
    O2N_COLD_TEXTURE = 8u, O2N_COLD_DESC = 16u, O2N_COLD_MAPPED = 32u,
    O2N_COLD_WRITE = 64u, O2N_COLD_FENCE = 128u, O2N_COLD_RECENT = 256u,
    O2N_COLD_UNKNOWN_DESC = 512u
};

typedef struct {
    uint64_t bytes, pages, texture_bytes;
    uint32_t flags, idle;
    int live;
    bool known, tracked, active, descriptors, mapped, writable, fenced;
} O2nColdSample;

static inline unsigned o2n_gpu_cold_blockers(O2nColdSample s)
{
    unsigned mask = 0;
    if (s.flags != 0x21) mask |= O2N_COLD_FLAGS;
    if (!s.known || s.bytes < O2N_GPU_COLD_MIN || (s.bytes & 65535u) ||
        !s.pages || s.pages > s.bytes / 4096) mask |= O2N_COLD_BACKING;
    if (!s.tracked || !s.texture_bytes) mask |= O2N_COLD_UNTRACKED;
    if (s.active) mask |= O2N_COLD_TEXTURE;
    if (s.live > 0 || s.descriptors) mask |= O2N_COLD_DESC;
    if (s.live < 0) mask |= O2N_COLD_UNKNOWN_DESC;
    if (s.mapped) mask |= O2N_COLD_MAPPED;
    if (s.writable) mask |= O2N_COLD_WRITE;
    if (!s.fenced) mask |= O2N_COLD_FENCE;
    if (s.idle < 300) mask |= O2N_COLD_RECENT;
    return mask;
}

void o2n_reclaim_pack_setup(bool early, uint32_t burst_mode);

/* Opt-in loading bursts may consume the slab reserve before a new page
   reaches normal age. Still require two stable samples and all pin checks. */
static inline bool o2n_pack_burst(bool early, uint64_t left, uint64_t urgent_below)
{
    return early && left < urgent_below;
}

/* Explicit graphics shortfall requests burst packing whenever a burst mode
   is enabled below urgent_below, or via the early-packing fallback when off. */
static inline bool o2n_pack_ask_burst(uint32_t mode, bool early, uint64_t left,
                                      uint64_t urgent_below)
{
    return (mode != 0 && left < urgent_below) ||
           (mode == 0 && o2n_pack_burst(early, left, urgent_below));
}

/* Explicit graphics backing requests bypass the normal 100 ms gap when free
   memory is already low, while still yielding to active SD demand reads. */
static inline bool o2n_pack_ask_ready(uint64_t ask, bool demand)
{
    return ask != 0 && !demand;
}

static inline uint64_t o2n_pack_ask_gap_ns(uint64_t available)
{
    return available < (64ull << 20) ? 20000000ull : 100000000ull;
}

static inline bool o2n_pack_tight(uint64_t left)
{
    return left < (350ull << 20);
}

static inline bool o2n_pack_early_due(bool enabled, uint64_t free_bytes, uint64_t elapsed_ns)
{
    uint64_t gap = o2n_pack_tight(free_bytes) ? 250000000ull : 500000000ull;
    return enabled && free_bytes < (2048ull << 20) && elapsed_ns >= gap;
}

/* Enter a falling low-water window immediately, then bound scan frequency. */
static inline bool o2n_pack_scan_due(bool enabled, uint64_t left, uint64_t elapsed,
                                     bool falling, uint64_t urgent, bool was_fast)
{
    if (enabled && falling && left < urgent && left < (2048ull << 20)) {
        return !was_fast || elapsed >= 100000000ull;
    }
    return o2n_pack_early_due(enabled, left, elapsed);
}

/* reclaim_urgent_below_mib (o2n/config.h). */
void o2n_reclaim_set_urgent_below(uint32_t mib);
uint64_t o2n_reclaim_waited_passes(void);
/* Whether the free memory has read under the reclaim mark at a tick since
   boot. */
bool o2n_reclaim_ran_short(void);
/* Bytes the passes gave back so far (any thread; log figures). */
uint64_t o2n_reclaim_bytes(void);

/* The status line (supervisor). Also the least free memory seen at a tick
   since the last status line, when under the reclaim mark (always at the
   final one), and the least since boot. */
void o2n_reclaim_log_status(bool final);

/* The runtime heap (O2N_LAUNCHER_HEAP) for a log line: what it took from
   the system, what is in use and free in it. With largest, also the
   largest block one allocation gets now, found by taking blocks of the
   heap's free size for a moment: for failure lines only, as another
   thread's allocation can fail meanwhile. */
void o2n_heap_text(char *buf, size_t cap, bool largest);
/* What malloc has of it, free blocks and all: no more than a read. */
uint64_t o2n_heap_taken(void);
/* That less the free blocks in it, which are counted when the last count is
   age_ns old (0: now). A count visits each of them with malloc's lock held:
   not often, and not on a thread the picture waits for. */
uint64_t o2n_heap_in_use(uint64_t age_ns);
/* Whether page-aligned blocks of a and b bytes, then margin bytes more,
   can all be taken now, in that order (a size of 0 is skipped); nothing
   is kept. */
bool o2n_heap_room(uint64_t a, uint64_t b, uint64_t margin);

/* The calling thread's work for a while below the game's threads, on any
   application core. *flag is 1 meanwhile (not entered if it is not 0): the
   run watchdog (boot.c), which finds the supervisor without CPU there, makes
   it 2 and gives the thread its own priority back; o2n_low_leave leaves a 2
   as it is. The thread must hold no lock that spins. */
typedef struct {
    int32_t prio, ideal;
    uint64_t mask;
    volatile uint32_t *flag;
    bool low, wide;
} O2nLowPrio;

void o2n_low_enter(O2nLowPrio *l, volatile uint32_t *flag);
void o2n_low_leave(const O2nLowPrio *l);

/* The reclaim's checks for a give-back in a pause (RAM compression's
   self-test uses them too). */
const O2nReclaimOps *o2n_reclaim_ops(void);

/* Supervisor only. Pair around a single mapping check or chunk read. */
bool o2n_reclaim_read_begin(void);
void o2n_reclaim_read_end(bool boosted);

/* Owner releases from C signal waiters. Assembly releases are detected on
   the short fallback poll. Call only after leaving the exception slot. */
#define O2N_PHYS_POLL_NS 200000ull
static inline uint64_t o2n_phys_wait_slice(uint64_t owner, uint64_t tls, uint64_t elapsed,
                                          uint64_t timeout)
{
    if (!owner || owner == tls || elapsed >= timeout) {
        return 0;
    }
    uint64_t left = timeout - elapsed;
    return left < O2N_PHYS_POLL_NS ? left : O2N_PHYS_POLL_NS;
}

void o2n_phys_wait(uint64_t tls, uint64_t timeout_ns);

/* Taken around anything that pauses the game's threads (the reclaim and
   the stall report), so one never resumes a thread the other paused. */
void o2n_pause_lock(void);
void o2n_pause_unlock(void);
