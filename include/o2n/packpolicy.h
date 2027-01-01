/*
 * memory_pack_burst = auto (src/runtime/reclaim.c pack_burst and card_tick):
 * how hard the runtime packs memory when no map has failed and the free
 * memory is not falling fast. Portable: tested on the host
 * (tests/pack_policy.c).
 *
 * Zelda's game budget keeps its free memory near 100 MiB in plain play, so
 * the fixed edge of 96 MiB (PACK_HURRY) started a burst again and again.
 * Such a burst reads above every game thread, takes chunks as cold after 1
 * to 2 s and packs until 384 MiB are free; the card's copies of the store
 * went too, up to 384 MiB. EVT210c: 204 burst stages, 24305 of 42888 packed
 * chunks came back by touch, 9138 card reads took 56.8 s on the threads that
 * needed them, and one burst tick in 200 started for a fast fall.
 *
 * auto keeps every burst for a map that found no memory and for a fast fall,
 * as on, and all of on for O2N_PACK_OOM_RECENT_S after a map failed. For
 * less than PACK_HURRY free alone, otherwise:
 * - while the packing thrashes (below), no burst, and the steady packing
 *   takes chunks as cold only after O2N_PACK_THRASH_COLD_S;
 * - otherwise a gentle burst: stages up to O2N_PACK_BAND_TO free (not
 *   384 MiB) with the steady ages and back-offs (a chunk cold after 5 s, one
 *   that came back left alone for its time), at the low priority of the
 *   background passes down to O2N_PACK_BAND_HURRY_BELOW free;
 * - and the card's copies of the store go by the in-play limits
 *   (memory_pack_card_below), not the scene-load ones: more chunks stay
 *   packed in memory, where coming back takes no card read (6 ms each in
 *   EVT210c, on the thread that touched the chunk).
 *
 * Thrash: of the chunks packed lately, many came back within
 * O2N_PACK_YOUNG_S, or card reads took much of the time. Measured over
 * 10-second windows, each counting half as much as the one after it.
 * It ends after O2N_PACK_CALM_WINDOWS calm windows in a row.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#define O2N_PACK_BURST_OFF 0u
#define O2N_PACK_BURST_ON 1u
#define O2N_PACK_BURST_URGENT 2u
#define O2N_PACK_BURST_AUTO 3u

#define O2N_PACK_POLICY_WINDOW_NS 10000000000ull
#define O2N_PACK_YOUNG_S 30u           /* a chunk back within this of its packing */
#define O2N_PACK_CHURN_MIN 64u         /* chunks packed (weighted) below which churn says nothing */
#define O2N_PACK_CHURN_HIGH 40u        /* % back young: thrash */
#define O2N_PACK_CHURN_LOW 20u         /* % back young: calm */
#define O2N_PACK_CARD_HIGH 15u         /* % of the window's time in card reads: thrash */
#define O2N_PACK_CARD_LOW 5u           /* % in card reads: calm */
#define O2N_PACK_CALM_WINDOWS 2u       /* calm windows in a row that end a thrash */
#define O2N_PACK_THRASH_COLD_S 10u     /* cold age of the steady packing in a thrash */
#define O2N_PACK_OOM_RECENT_S 60u      /* a failed map this recent: all as on */
#define O2N_PACK_BAND_TO (160ull << 20) /* a gentle burst packs up to this free */
#define O2N_PACK_BAND_HURRY_BELOW (64ull << 20) /* below it a gentle burst reads in a hurry */

/* Extra seconds after the restore cooldown. Repeated fast faults on the
   same mapping outweigh transient neighbour heat. Cap the extra hold at
   two minutes, also used by the raw spill admission check. */
#define O2N_PACK_REFAULT_MAX_S 120u
static inline unsigned o2n_pack_refault_hold(unsigned streak, unsigned seconds,
                                             unsigned heat, unsigned density)
{
    if (density >= 6 || streak >= 3 || (streak == 2 && seconds <= 5)) {
        return O2N_PACK_REFAULT_MAX_S;
    }
    if (streak == 2) {
        return 105u;
    }
    return (streak && seconds <= 5) || heat > 1 ? 90u : 60u;
}

/* Ordinary bursts and sparse scans can skip the new-page age check.
   The caller includes critical headroom in urgent for known fast returns. */
static inline bool o2n_pack_skip_age(unsigned streak, uint64_t left, bool urgent, bool accelerated)
{
    return urgent || (!streak && (left < (128ull << 20) || accelerated));
}

/* One window's counts (deltas). */
typedef struct {
    uint64_t packs;     /* chunks packed */
    uint64_t young;     /* chunks back within O2N_PACK_YOUNG_S of their packing */
    uint64_t card_ns;   /* time in card reads (they take the pack lock: one at a time) */
    uint64_t window_ns; /* the window's length */
} O2nChurnSample;

typedef struct {
    uint64_t packs, young; /* weighted: each window counts half as much as the next */
    uint32_t churn_pct;    /* young * 100 / packs, 0 below O2N_PACK_CHURN_MIN */
    uint32_t card_pct;     /* the last window's share of time in card reads */
    uint32_t calm;         /* calm windows in a row while thrashing */
    bool thrash;
    uint32_t thrashes;     /* times a thrash began */
} O2nPackPolicy;

static inline uint64_t o2n_pack_weighted_count(uint64_t previous, uint64_t current)
{
    previous /= 2;
    return current > UINT64_MAX - previous ? UINT64_MAX : previous + current;
}

static inline uint32_t o2n_pack_percent(uint64_t value, uint64_t total)
{
    if (!total) {
        return 0;
    }
    if (value >= total) {
        return 100;
    }
    if (value <= UINT64_MAX / 100u) {
        return (uint32_t)(value * 100u / total);
    }

    /* Find the largest percentage whose rounded-up threshold fits. */
    const uint64_t whole = total / 100u, remainder = total % 100u;
    uint32_t low = 0, high = 100;
    while (high - low > 1) {
        const uint32_t mid = (low + high) / 2;
        const uint64_t threshold = whole * mid + (remainder * mid + 99u) / 100u;
        if (value >= threshold) {
            low = mid;
        } else {
            high = mid;
        }
    }
    return low;
}

static inline void o2n_pack_policy_window(O2nPackPolicy *p, const O2nChurnSample *s)
{
    if (!p || !s) {
        return;
    }
    p->packs = o2n_pack_weighted_count(p->packs, s->packs);
    p->young = o2n_pack_weighted_count(p->young, s->young);
    p->churn_pct = p->packs >= O2N_PACK_CHURN_MIN ? o2n_pack_percent(p->young, p->packs) : 0;
    p->card_pct = o2n_pack_percent(s->card_ns, s->window_ns);
    const bool high = p->churn_pct >= O2N_PACK_CHURN_HIGH || p->card_pct >= O2N_PACK_CARD_HIGH;
    const bool low = p->churn_pct < O2N_PACK_CHURN_LOW && p->card_pct < O2N_PACK_CARD_LOW;
    if (!p->thrash) {
        if (high) {
            p->thrash = true;
            p->calm = 0;
            if (p->thrashes < UINT32_MAX) {
                p->thrashes++;
            }
        }
        return;
    }
    if (!low) {
        p->calm = 0;
    } else if (p->calm >= O2N_PACK_CALM_WINDOWS - 1) {
        p->thrash = false;
        p->calm = 0;
    } else {
        p->calm++;
    }
}

typedef enum {
    O2N_BURST_NO,     /* no burst */
    O2N_BURST_FULL,   /* a burst up to the usual target */
    O2N_BURST_BAND,   /* a gentle burst (auto) */
    O2N_BURST_HELD,   /* none: low free memory alone, while thrashing (auto) */
    O2N_BURST_URGENT_ONLY /* none: low free memory alone (urgent) */
} O2nBurstPlan;

/* Whether a burst runs now. mode: memory_pack_burst; oom: a map found no
   memory; fall: the free memory falls fast; low: less than PACK_HURRY free
   (with free memory under the burst edge already checked by the caller);
   oom_recent: a map failed within O2N_PACK_OOM_RECENT_S. */
static inline O2nBurstPlan o2n_pack_burst_plan(uint32_t mode, const O2nPackPolicy *p, bool oom,
                                              bool fall, bool low, bool oom_recent)
{
    if (mode == O2N_PACK_BURST_OFF || mode > O2N_PACK_BURST_AUTO || !(oom || fall || low)) {
        return O2N_BURST_NO;
    }
    if (oom || fall || mode == O2N_PACK_BURST_ON) {
        return O2N_BURST_FULL;
    }
    if (mode == O2N_PACK_BURST_URGENT) {
        return O2N_BURST_URGENT_ONLY;
    }
    /* auto, low free memory alone */
    if (oom_recent) {
        return O2N_BURST_FULL;
    }
    return p && p->thrash ? O2N_BURST_HELD : O2N_BURST_BAND;
}

/* A gentle burst's stages: at a low priority, or (true) in a hurry. */
static inline bool o2n_pack_band_hurry(uint64_t left)
{
    return left < O2N_PACK_BAND_HURRY_BELOW;
}

/* auto: whether the card's copies go by the scene-load limits for low free
   memory alone (true, as on) or by the in-play ones (memory_pack_card_below). */
static inline bool o2n_pack_card_fast(uint32_t mode, bool fall, bool low, bool oom_recent)
{
    if (fall) {
        return true;
    }
    if (!low) {
        return false;
    }
    return mode != O2N_PACK_BURST_AUTO || oom_recent;
}

/* The steady packing's cold age (seconds). */
static inline uint32_t o2n_pack_calm_cold(uint32_t mode, const O2nPackPolicy *p, uint32_t usual)
{
    return mode == O2N_PACK_BURST_AUTO && p && p->thrash && O2N_PACK_THRASH_COLD_S > usual
               ? O2N_PACK_THRASH_COLD_S
               : usual;
}

#define O2N_CARD_RAW_EXTRA 32u
#define O2N_CARD_RAW_RESERVE 12u

/* Each metric has one producer. Snapshot from the periodic logger only.
   Keep durations in clock ticks until formatting, including sub-us waits. */
typedef struct {
    uint64_t count, sum, peak, interval_peak;
    uint64_t prev_count, prev_sum;
} O2nCardMetric;

typedef struct {
    uint64_t count, mean, peak, run_count, run_mean, run_peak;
} O2nCardSample;

static inline void o2n_card_measure(O2nCardMetric *m, uint64_t value)
{
    if (value > __atomic_load_n(&m->peak, __ATOMIC_RELAXED)) {
        __atomic_store_n(&m->peak, value, __ATOMIC_RELAXED);
    }
    if (value > __atomic_load_n(&m->interval_peak, __ATOMIC_RELAXED)) {
        __atomic_store_n(&m->interval_peak, value, __ATOMIC_RELAXED);
    }
    __atomic_add_fetch(&m->sum, value, __ATOMIC_RELAXED);
    __atomic_add_fetch(&m->count, 1, __ATOMIC_RELEASE);
}

static inline O2nCardSample o2n_card_sample(O2nCardMetric *m)
{
    uint64_t n = __atomic_load_n(&m->count, __ATOMIC_ACQUIRE);
    uint64_t sum = __atomic_load_n(&m->sum, __ATOMIC_RELAXED);
    uint64_t count = n - m->prev_count;
    O2nCardSample s = {
        .count = count, .mean = count ? (sum - m->prev_sum) / count : 0,
        .peak = __atomic_exchange_n(&m->interval_peak, 0, __ATOMIC_RELAXED),
        .run_count = n, .run_mean = n ? sum / n : 0,
        .run_peak = __atomic_load_n(&m->peak, __ATOMIC_RELAXED),
    };
    m->prev_count = n;
    m->prev_sum = sum;
    return s;
}

/* Cold raw writes use 64 KiB chunks and a single window across passes. */
#define O2N_RAW_COLD_SECONDS 15u
#define O2N_RAW_PASS_CHUNKS 4u
#define O2N_RAW_WINDOW_MS 250u
#define O2N_RAW_MAX_CHUNKS 16u /* automatic tiers */
#define O2N_RAW_MANUAL_MAX_CHUNKS 32u

static inline unsigned o2n_raw_tier_index(unsigned quota)
{
    switch (quota) {
    case 8: return 1;
    case O2N_RAW_MAX_CHUNKS: return 2;
    case O2N_RAW_MANUAL_MAX_CHUNKS: return 3;
    default: return 0; /* base (4) */
    }
}

typedef struct {
    uint64_t free_bytes;
    unsigned manual_rate; /* MiB/s, zero for adaptive and legacy */
    bool adaptive, elevated, urgent, falling, backlog;
    bool pending, thrash, queue_full;
    unsigned read_pct, churn_pct, write_pct;
    union {
        bool io_valid;
        bool io_sampled; /* legacy name for a fresh sample */
    };
    bool read_stalled, slots_under_75, has_aligned_pair;
    bool recent_read_wait, sd_congested_read, sd_congested_write;
    unsigned sd_qdepth;
    uint64_t stage_residence_us; /* age of oldest staged record at sample time */
} O2nRawPressure;

typedef struct {
    unsigned quota, cold_sec, pending_limit;
    bool emergency, manual;
} O2nRawPlan;

static inline unsigned o2n_raw_pending_limit(unsigned quota)
{
    return quota >= O2N_RAW_MAX_CHUNKS ? 16 : quota >= 8 ? 12 : 8;
}

static inline O2nRawPlan o2n_raw_plan(unsigned quota, unsigned cold_sec, bool emergency)
{
    return (O2nRawPlan){quota, cold_sec, o2n_raw_pending_limit(quota), emergency, false};
}

static inline bool o2n_raw_io_fresh(uint64_t from, uint64_t ms)
{
    return from && ms > from && ms - from <= 2 * O2N_RAW_WINDOW_MS;
}

/* Classify SD pressure independently of RAM refaults. A lock tail alone
   shortens writes. With sustained read load it also stops promotion.
   Treat a backed-up batch older than two windows as a slow drain. */
static inline void o2n_raw_sd_pressure(O2nRawPressure *p)
{
    p->sd_congested_read = p->pending || p->read_stalled || p->read_pct >= O2N_PACK_CARD_HIGH ||
                           (p->recent_read_wait && p->read_pct >= 10);
    bool slow = p->sd_qdepth >= 8 && p->stage_residence_us >= 2ull * O2N_RAW_WINDOW_MS * 1000;
    bool emergency = p->free_bytes < (48ull << 20) && p->io_valid && p->read_pct < 10 &&
                     !p->sd_congested_read && p->slots_under_75 && p->has_aligned_pair;
    p->sd_congested_write = p->queue_full || slow || p->write_pct >= (emergency ? 75u : 50u);
}

static inline O2nRawPlan o2n_raw_spill_plan(O2nRawPressure p)
{
    /* Keep the configured ceiling even during a read pause. Admission
       separately checks live I/O and reservations before spending it. */
    if (p.manual_rate) {
        unsigned quota = O2N_RAW_PASS_CHUNKS * p.manual_rate;
        return (O2nRawPlan){quota, O2N_RAW_COLD_SECONDS, quota, false, true};
    }
    const O2nRawPlan base = o2n_raw_plan(O2N_RAW_PASS_CHUNKS, O2N_RAW_COLD_SECONDS, false);
    o2n_raw_sd_pressure(&p);
    if (!p.adaptive || !p.io_valid || p.sd_congested_read || p.sd_congested_write ||
        !p.has_aligned_pair) {
        return base;
    }
    /* Only the critical exception can reach this band. Keep Tier 1 and
       the full cold age even when RAM churn is low. */
    if (p.write_pct >= 50) {
        return o2n_raw_plan(8, O2N_RAW_COLD_SECONDS, true);
    }
    if (!p.thrash && p.churn_pct < O2N_PACK_CHURN_HIGH) {
        if (p.urgent || p.free_bytes < (160ull << 20) || (p.falling && p.backlog)) {
            return o2n_raw_plan(O2N_RAW_MAX_CHUNKS, 6, false);
        }
        if (p.elevated && (p.backlog || p.falling)) {
            return o2n_raw_plan(8, 10, false);
        }
        return base;
    }
    /* RAM churn keeps the full cold interval. */
    if (!p.slots_under_75) {
        return base;
    }
    if (p.free_bytes < (48ull << 20) && p.read_pct < 10 && p.write_pct < 40) {
        return o2n_raw_plan(O2N_RAW_MAX_CHUNKS, O2N_RAW_COLD_SECONDS, true);
    }
    if (p.free_bytes < (96ull << 20) || p.urgent) {
        return o2n_raw_plan(8, O2N_RAW_COLD_SECONDS, true);
    }
    if (p.backlog && p.free_bytes < (128ull << 20) &&
        p.read_pct < O2N_PACK_CARD_LOW && p.write_pct < 25) {
        return o2n_raw_plan(8, O2N_RAW_COLD_SECONDS, false);
    }
    return base;
}

typedef enum {
    O2N_RAW_AGE, O2N_RAW_HOT, O2N_RAW_QUOTA, O2N_RAW_STAGING,
    O2N_RAW_CARD, O2N_RAW_READ_PRIO, O2N_RAW_CHANGED,
    O2N_RAW_PENDING_LIMIT, O2N_RAW_STAGE_FULL,
    O2N_RAW_BLOCK_READ, O2N_RAW_BLOCK_WRITE, O2N_RAW_BLOCK_PAIRS,
    O2N_RAW_BLOCK_ROMFS, O2N_RAW_REJECTIONS
} O2nRawReject;

static inline void o2n_raw_reject(uint64_t *counts, O2nRawReject reason)
{
    counts[reason]++;
    if (reason == O2N_RAW_PENDING_LIMIT || reason == O2N_RAW_STAGE_FULL) {
        counts[O2N_RAW_STAGING]++;
    } else if (reason == O2N_RAW_BLOCK_PAIRS) {
        counts[O2N_RAW_CARD]++;
    } else if (reason == O2N_RAW_READ_PRIO) {
        counts[O2N_RAW_BLOCK_READ]++;
    }
}

typedef struct {
    uint64_t tier_windows[4], emergency_promotions;
} O2nRawWindows;

typedef struct {
    uint64_t ms, incomp_chunks, raw_written, raw_admitted, rejected[O2N_RAW_REJECTIONS];
    uint64_t reclaimed_bytes, restored_bytes, free_bytes, refaults, read_ms, write_ms;
    O2nRawWindows raw;
} O2nMemCounters;

typedef struct {
    uint64_t incomp_chunks, incomp_kib_s, raw_written, raw_kib_s, raw_admitted_kib_s;
    uint64_t rejected[O2N_RAW_REJECTIONS];
    uint64_t reclaimed_kib, restored_kib, free_mib, refaults, sd_read_ms, sd_write_ms;
    int64_t net_kib, free_delta_mib;
    O2nRawWindows raw;
} O2nMemDelta;

static inline uint64_t o2n_mem_diff(uint64_t now, uint64_t prev)
{
    return now >= prev ? now - prev : 0;
}

/* M12 samples the physical giveback counters independently of log cadence.
   One 64 KiB page per window is marginal. Use a denominator floor so a
   handful of refaults cannot throttle discovery, even with no new saves. */
#define O2N_NET_WINDOW_MS 500u
#define O2N_NET_DROP_MIB_S 64u
#define O2N_NET_DOWNHILL_BELOW (192ull << 20)

typedef struct {
    uint64_t ms, reclaimed, restored, saves, fast, free_bytes;
} O2nNetSample;

typedef struct {
    O2nNetSample prev;
    int64_t net_kib, free_delta_mib;
    uint64_t fast;
    bool stalled;
} O2nNetScan;

static inline int64_t o2n_net_kib(uint64_t reclaimed, uint64_t restored)
{
    return (int64_t)(reclaimed >> 10) - (int64_t)(restored >> 10);
}

static inline void o2n_net_sample(O2nNetScan *s, O2nNetSample now)
{
    O2nNetSample p = s->prev;
    uint64_t ms = o2n_mem_diff(now.ms, p.ms);
    if (p.ms && now.ms >= p.ms && ms < O2N_NET_WINDOW_MS) {
        return;
    }
    s->prev = now;
    s->stalled = false;
    if (!p.ms || !ms || ms > 2 * O2N_NET_WINDOW_MS || now.reclaimed < p.reclaimed ||
        now.restored < p.restored || now.fast < p.fast || now.saves < p.saves) {
        s->net_kib = s->free_delta_mib = 0;
        s->fast = 0;
        return;
    }
    s->net_kib = o2n_net_kib(now.reclaimed - p.reclaimed, now.restored - p.restored);
    s->free_delta_mib = (int64_t)(now.free_bytes >> 20) - (int64_t)(p.free_bytes >> 20);
    s->fast = now.fast - p.fast;
    uint64_t saves = now.saves - p.saves;
    uint64_t base = saves < O2N_PACK_CHURN_MIN ? O2N_PACK_CHURN_MIN : saves;
    s->stalled = s->net_kib <= 64 && o2n_pack_percent(s->fast, base) >= O2N_PACK_CHURN_HIGH &&
                 s->free_delta_mib * 1000 > -(int64_t)(ms * O2N_NET_DROP_MIB_S);
}

static inline uint64_t o2n_mem_chunk_rate(uint64_t chunks, uint64_t ms)
{
    if (!ms) {
        return 0;
    }
    __uint128_t rate = (__uint128_t)chunks * 64000u / ms;
    return rate > UINT64_MAX ? UINT64_MAX : (uint64_t)rate;
}

static inline O2nMemDelta o2n_mem_telemetry_delta(const O2nMemCounters *prev, const O2nMemCounters *now)
{
    uint64_t ms = o2n_mem_diff(now->ms, prev->ms);
    O2nMemDelta d;
    d.incomp_chunks = o2n_mem_diff(now->incomp_chunks, prev->incomp_chunks);
    d.raw_written = o2n_mem_diff(now->raw_written, prev->raw_written);
    d.incomp_kib_s = o2n_mem_chunk_rate(d.incomp_chunks, ms);
    d.raw_kib_s = o2n_mem_chunk_rate(d.raw_written, ms);
    d.raw_admitted_kib_s = o2n_mem_chunk_rate(o2n_mem_diff(now->raw_admitted, prev->raw_admitted), ms);
    for (unsigned i = 0; i < O2N_RAW_REJECTIONS; ++i) {
        d.rejected[i] = o2n_mem_diff(now->rejected[i], prev->rejected[i]);
    }
    for (unsigned i = 0; i < 4; ++i) {
        d.raw.tier_windows[i] = o2n_mem_diff(now->raw.tier_windows[i], prev->raw.tier_windows[i]);
    }
    d.raw.emergency_promotions = o2n_mem_diff(now->raw.emergency_promotions,
                                              prev->raw.emergency_promotions);
    /* Shift byte totals before signed arithmetic, so both operands fit. */
    d.reclaimed_kib = o2n_mem_diff(now->reclaimed_bytes, prev->reclaimed_bytes) >> 10;
    d.restored_kib = o2n_mem_diff(now->restored_bytes, prev->restored_bytes) >> 10;
    d.net_kib = (int64_t)d.reclaimed_kib - (int64_t)d.restored_kib;
    d.free_mib = now->free_bytes >> 20;
    d.free_delta_mib = (int64_t)d.free_mib - (int64_t)(prev->free_bytes >> 20);
    d.refaults = o2n_mem_diff(now->refaults, prev->refaults);
    d.sd_read_ms = o2n_mem_diff(now->read_ms, prev->read_ms);
    d.sd_write_ms = o2n_mem_diff(now->write_ms, prev->write_ms);
    return d;
}
