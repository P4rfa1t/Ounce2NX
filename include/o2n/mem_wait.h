#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* oom_want is still the address used for arbitration. Bit zero is also
   published by the exception assembly. Consumers exchange, never clear. */
enum {
    O2N_WAIT_MAP = 1u,
    O2N_WAIT_CARD = 2u,
    O2N_WAIT_LOCK = 4u,
    O2N_WAIT_THREADS = 8u,
    O2N_WAIT_GPU = 16u,
    O2N_WAIT_RESTORE = 32u,
    O2N_WAIT_PRESSURE = O2N_WAIT_MAP | O2N_WAIT_GPU,
};

/* Cover several 20 ms relief samples even if the fault loses its core.
   A successful peer must never cancel another waiter's window. */
#define O2N_RESTORE_WINDOW_TICKS (64ull * 19200ull)

static inline void o2n_restore_mark(uint64_t *last, uint64_t tick)
{
    uint64_t old = __atomic_load_n(last, __ATOMIC_RELAXED);
    while (tick > old && !__atomic_compare_exchange_n(last, &old, tick, false,
                                                       __ATOMIC_RELEASE, __ATOMIC_RELAXED)) {
    }
}

static inline bool o2n_restore_recent(uint64_t last, uint64_t now)
{
    return last && now - last < O2N_RESTORE_WINDOW_TICKS;
}

bool o2n_restore_lock_wanted(void);

/* Supervisor diagnostics only. Forecast margins are possible future demand,
   never additional resident bytes. Require a full second of stable headroom. */
typedef enum {
    O2N_PRESSURE_NORMAL, O2N_PRESSURE_WATCH, O2N_PRESSURE_TIGHT, O2N_PRESSURE_RECOVER
} O2nPressureState;

typedef struct {
    O2nPressureState state;
    uint64_t stable_since, peak_hint, samples[4];
} O2nPressureSample;

static inline void o2n_pressure_sample(O2nPressureSample *s, uint64_t tick, uint64_t free_bytes,
                                       uint64_t hint, bool falling, bool failed)
{
    uint64_t after = free_bytes > hint ? free_bytes - hint : 0;
    if (hint > s->peak_hint) {
        s->peak_hint = hint;
    }
    if (failed || after < (96ull << 20) ||
        (s->state == O2N_PRESSURE_TIGHT && after < (160ull << 20))) {
        s->state = O2N_PRESSURE_TIGHT;
    } else if (falling || after < (256ull << 20)) {
        s->state = O2N_PRESSURE_WATCH;
    } else if (s->state != O2N_PRESSURE_NORMAL) {
        if (s->state != O2N_PRESSURE_RECOVER) {
            s->state = O2N_PRESSURE_RECOVER;
            s->stable_since = tick;
        } else if (tick - s->stable_since >= 19200000ull) {
            s->state = O2N_PRESSURE_NORMAL;
        }
    }
    s->samples[s->state]++;
}

/* One SD reader. Count demand latency from enqueue through publication.
   Report the upper edge of the p95 bucket in ms, UINT32_MAX above 8192 ms. */
typedef struct { uint64_t bins[15]; } O2nReadLatency;

static inline void o2n_read_latency_add(O2nReadLatency *h, uint64_t ns)
{
    unsigned bin = 0;
    while (bin < 14 && ns > (1000000ull << bin)) {
        ++bin;
    }
    __atomic_add_fetch(&h->bins[bin], 1, __ATOMIC_RELAXED);
}

static inline uint32_t o2n_read_latency_p95(const O2nReadLatency *h, uint64_t *count)
{
    uint64_t bins[15], n = 0;
    for (unsigned i = 0; i < 15; ++i) {
        bins[i] = __atomic_load_n(&h->bins[i], __ATOMIC_RELAXED);
        n += bins[i];
    }
    *count = n;
    uint64_t rank = n - n / 20;
    for (unsigned i = 0; i < 14; ++i) {
        if (rank <= bins[i]) {
            return n ? 1u << i : 0;
        }
        rank -= bins[i];
    }
    return UINT32_MAX;
}

/* NPDM priority range is 24..59. Larger numbers run later. */
#define O2N_RELIEF_PRIORITY 59

typedef enum {
    O2N_RELIEF_SKIP,
    O2N_RELIEF_PAUSE,
    O2N_RELIEF_DEMOTE,
} O2nReliefMode;

static inline O2nReliefMode o2n_relief_mode(uint32_t holds, bool wanted)
{
    return !holds ? O2N_RELIEF_SKIP : wanted ? O2N_RELIEF_DEMOTE : O2N_RELIEF_PAUSE;
}

static inline bool o2n_relief_can_demote(int32_t priority)
{
    return priority >= 0 && priority < O2N_RELIEF_PRIORITY;
}

static inline bool o2n_relief_can_restore(int32_t current)
{
    return current == O2N_RELIEF_PRIORITY;
}

/* Zero means leave the pause lock available for restore. */
static inline int64_t o2n_relief_slice(int64_t remaining, bool wanted)
{
    return wanted || remaining <= 0 ? 0 : remaining < 1000000 ? remaining : 1000000;
}

static inline bool o2n_reclaim_yield(bool wanted, bool failed, uint32_t pending,
                                     uint64_t left, uint64_t urgent)
{
    return wanted && !failed && !(pending & O2N_WAIT_PRESSURE) && left >= urgent;
}

static inline void o2n_wait_post(uint32_t *pending, uint32_t flags)
{
    __atomic_fetch_or(pending, flags, __ATOMIC_RELEASE);
}

static inline uint32_t o2n_wait_take(uint32_t *pending)
{
    return __atomic_exchange_n(pending, 0, __ATOMIC_ACQ_REL);
}

/* Card demand is level-triggered in the card metadata. The reader has its
   own wakeup. Reposting CARD here would wake the supervisor repeatedly.
   Service an independent pressure request in this round, never discard it. */
static inline bool o2n_wait_yield_to_card(uint32_t taken, bool card_work)
{
    return card_work && !(taken & O2N_WAIT_PRESSURE);
}

/* Keep the restore qualifier across pacing without replaying card work. */
static inline uint32_t o2n_wait_repost_pressure(uint32_t taken)
{
    uint32_t pressure = taken & O2N_WAIT_PRESSURE;
    return pressure ? pressure | (taken & O2N_WAIT_RESTORE) : 0;
}

static inline bool o2n_restore_short_poll(uint32_t taken, bool critical, uint64_t cpu, uint64_t heap)
{
    return (taken & (O2N_WAIT_MAP | O2N_WAIT_RESTORE | O2N_WAIT_GPU)) ==
               (O2N_WAIT_MAP | O2N_WAIT_RESTORE) && (critical || cpu || heap);
}

/* A changed owner or release sequence restarts the no-progress timer,
   never the absolute deadline. */
typedef struct {
    uint64_t owner, sequence, since;
} O2nOwnerWatch;

static inline bool o2n_wait_stuck(O2nOwnerWatch *w, uint64_t owner, uint64_t seq,
                                  uint64_t now, uint64_t gap)
{
    if (!owner || owner != w->owner || seq != w->sequence) {
        *w = (O2nOwnerWatch){owner, seq, now};
        return false;
    }
    return now - w->since >= gap;
}

void o2n_mem_wait_brief(char *buf, size_t size);
void o2n_mem_request(uint32_t flags);
/* Count a backing retry that was deliberately excluded from GPU pressure. */
void o2n_gpu_retry_skipped(void);
void o2n_phys_released(void);
void o2n_gpu_forecast(uint64_t bytes);
void o2n_pool_reclaim_request(uint64_t shortfall);

/* Two comparable pools of lookahead, capped at 64 MiB. A hint never
   authorizes a mapping or changes the physical fault reserve. */
static inline uint64_t o2n_pool_margin(uint64_t bytes)
{
    if (bytes < (1ull << 20)) {
        return 0;
    }
    return bytes >= (32ull << 20) ? 64ull << 20 : bytes * 2;
}

/* Five 50 ms buckets retain 200-250 ms across bucket boundaries. Publish
   the epoch and byte count together so a delayed writer cannot resurrect
   an expired bucket. The supervisor only samples, never clears, the ring. */
#define O2N_GPU_BUCKET_TICKS (50ull * 19200ull)
#define O2N_GPU_BUCKETS 5
#define O2N_GPU_DEMAND_CAP (96ull << 20)
#define O2N_GPU_COUNT_MASK ((1ull << 28) - 1)

typedef struct {
    uint64_t buckets[O2N_GPU_BUCKETS];
} O2nGpuDemand;

static inline void o2n_gpu_demand_add(O2nGpuDemand *d, uint64_t tick, uint64_t bytes)
{
    uint64_t epoch = tick / O2N_GPU_BUCKET_TICKS;
    uint64_t *slot = &d->buckets[epoch % O2N_GPU_BUCKETS];
    uint64_t old = __atomic_load_n(slot, __ATOMIC_RELAXED);
    while ((old >> 28) <= epoch) {
        uint64_t used = (old >> 28) == epoch ? old & O2N_GPU_COUNT_MASK : 0;
        uint64_t sum = bytes >= O2N_GPU_DEMAND_CAP - used ? O2N_GPU_DEMAND_CAP : used + bytes;
        uint64_t next = (epoch << 28) | sum;
        if (__atomic_compare_exchange_n(slot, &old, next, false,
                                        __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
            break;
        }
    }
}

static inline uint64_t o2n_gpu_demand_margin(const O2nGpuDemand *d, uint64_t tick)
{
    uint64_t epoch = tick / O2N_GPU_BUCKET_TICKS, total = 0;
    for (unsigned i = 0; i < O2N_GPU_BUCKETS; i++) {
        uint64_t slot = __atomic_load_n(&d->buckets[i], __ATOMIC_RELAXED);
        if (epoch - (slot >> 28) < O2N_GPU_BUCKETS) {
            total += slot & O2N_GPU_COUNT_MASK;
        }
    }
    if (total < (24ull << 20)) {
        return 0;
    }
    return total >= O2N_GPU_DEMAND_CAP / 2 ? O2N_GPU_DEMAND_CAP : total * 2;
}

/* An extra 512 MiB of runway for sampling stable CPU pages. Only the
   ordinary supervisor may use it, never ahead of demand or a restore. */
static inline bool o2n_heap_runway(bool enabled, uint64_t threshold, uint64_t left, bool busy)
{
    return enabled && !busy && threshold && left >= threshold && left >= (512ull << 20) &&
           left - threshold < (512ull << 20);
}

/* Fill the gap between regular heap ticks only while real headroom is low.
   Leave the fault reserve plus scratch space untouched by this extra work. */
static inline bool o2n_heap_topup(bool enabled, bool pressure, bool busy, uint64_t left)
{
    return enabled && pressure && !busy && left >= (20ull << 20) && left < (96ull << 20);
}

static inline bool o2n_heap_extra_due(uint64_t elapsed_ns, uint64_t since_extra_ns)
{
    return elapsed_ns >= 5000000 && elapsed_ns < 10000000 && since_extra_ns >= 10000000;
}

/* Extra background work only during an observed drop or a large burst.
   A hint is not a failed mapping and must not set the OOM request bit. */
static inline bool o2n_map_lookahead(bool early, uint64_t threshold, uint64_t left,
                                     bool falling, uint64_t margin)
{
    return early && left < threshold && (falling || margin >= (32ull << 20));
}

static inline bool o2n_gpu_lookahead(const O2nGpuDemand *d, uint64_t tick, bool early,
                                     uint64_t threshold, uint64_t left, bool falling, uint64_t hint)
{
    if (early && left <= (768ull << 20)) {
        uint64_t margin = o2n_gpu_demand_margin(d, tick);
        if (margin) {
            return o2n_map_lookahead(early, (768ull << 20) + 1, left, false, margin);
        }
    }
    return o2n_map_lookahead(early, threshold, left, falling, hint);
}

extern uint64_t g_o2n_phys_progress;
