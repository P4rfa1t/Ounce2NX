#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "o2n/giveback.h"

typedef struct {
    uint32_t slot, gen, pool, serial;
    uint32_t next, failures;
    bool critical;
} O2nRtHeal;

typedef struct {
    uintptr_t owner, address;
    uint32_t slot, gen, pool, serial;
} O2nRtDescriptor;

typedef struct {
    uint32_t frame, attempts;
} O2nRtBudget;

/* One service-thread writer, concurrent readers on game threads. Each
   queued image owns exactly one bit and one reference on its pool. */
static inline void o2n_rt_publish(uint32_t *bits, uint32_t *counts, uint32_t slot,
                                  uint32_t pool, bool active)
{
    uint32_t *word = &bits[(slot - 1) / 32];
    uint32_t bit = 1u << ((slot - 1) % 32);
    if (active) {
        __atomic_add_fetch(&counts[pool - 1], 1, __ATOMIC_RELEASE);
        __atomic_fetch_or(word, bit, __ATOMIC_RELEASE);
    } else {
        __atomic_fetch_and(word, ~bit, __ATOMIC_RELEASE);
        __atomic_sub_fetch(&counts[pool - 1], 1, __ATOMIC_RELEASE);
    }
}

static inline bool o2n_rt_degraded(const uint32_t *bits, uint32_t slot)
{
    return __atomic_load_n(&bits[(slot - 1) / 32], __ATOMIC_ACQUIRE) & (1u << ((slot - 1) % 32));
}

static inline bool o2n_rt_matches(const O2nRtHeal *h, uint32_t slot, uint32_t gen,
                                  uint32_t pool, uint32_t serial)
{
    return h->slot == slot && h->gen == gen && h->pool == pool && h->serial == serial;
}

/* Descriptor storage and image storage can belong to different pools. */
static inline bool o2n_rt_owns(const O2nRtDescriptor *d, const O2nRtHeal *h)
{
    return d->address && d->slot == h->slot && d->gen == h->gen;
}

static inline bool o2n_rt_forget(O2nRtDescriptor *d, uintptr_t owner, uintptr_t address,
                                 uint32_t pool, uint32_t serial)
{
    if (d->address && ((owner && d->owner == owner) || d->address == address ||
                       (pool && d->pool == pool && d->serial == serial))) {
        d->address = 0;
        return true;
    }
    return false;
}

static inline bool o2n_rt_storage(const O2nRtDescriptor *d, uint32_t serial,
                                  uintptr_t base, uint64_t size)
{
    return d->serial == serial && base && size >= 32 && d->address >= base &&
           d->address - base <= size - 32;
}

static inline bool o2n_rt_missing(uint32_t colors, unsigned bound, bool depth, bool bound_depth)
{
    return (depth && !bound_depth) || (colors >> bound) != 0;
}

static inline bool o2n_rt_attempt(O2nRtHeal *h, O2nRtBudget *b, uint32_t frame,
                                  bool bind, bool background, uint64_t available, uint64_t need)
{
    if (bind && !h->critical) {
        h->critical = true;
        h->next = frame;
    }
    if ((int32_t)(frame - h->next) < 0 ||
        (background && (available <= O2N_GB_FAULT_RESERVE ||
                        need >= available - O2N_GB_FAULT_RESERVE))) {
        return false;
    }
    if (b->frame != frame) {
        b->frame = frame;
        b->attempts = 0;
    }
    if (b->attempts >= 2) {
        return false;
    }
    b->attempts++;
    if (h->failures < 5) {
        h->failures++;
    }
    h->next = frame + (1u << h->failures);
    return true;
}

/* A repeated whole-pool address request is demand, not speculative growth.
   The caller holds the physical owner and excludes aliases, partial GPU
   ranges and CPU waiters. Keep the normal fault reserve plus the same
   4 MiB cushion used in o2n_gb_shortfall, even for already resident data. */
#define O2N_RT_POOL_RETRY_MAX (16ull << 20)
static inline bool o2n_rt_pool_retry(const O2nGiveback *g, uint32_t epoch, uint64_t addr,
                                      uint64_t size, uint64_t free, uint64_t need)
{
    const uint64_t cushion = 4ull << 20;
    return g && g->bits && size && size <= O2N_RT_POOL_RETRY_MAX && need <= size &&
           addr >= g->base && size <= g->size && addr - g->base <= g->size - size &&
           !((addr | size) & (O2N_GB_CHUNK - 1)) &&
           o2n_gb_phys_fits(free, need + cushion) &&
           o2n_phys_covers(g->life, epoch, addr, size);
}

/* Share only evidence of a fruitless wait, never a mapping result. The
   frame and the low 32 bits of monotonic milliseconds fit one atomic word.
   Short attempts cannot extend this window. */
#define O2N_RT_RECHECK_MS 8u
static inline uint64_t o2n_rt_stall_stamp(uint32_t frame, uint32_t ms)
{
    return ((uint64_t)frame << 32) | ms;
}

static inline bool o2n_rt_deep_deficit(O2nGbAttempt a)
{
    return a.need && a.available < O2N_GB_FAULT_RESERVE;
}

static inline bool o2n_rt_short_retry(uint64_t stamp, uint32_t frame, uint32_t ms,
                                       O2nGbAttempt a, bool ordinary, bool progress)
{
    return stamp && ordinary && !progress && frame == (uint32_t)(stamp >> 32) &&
           ms - (uint32_t)stamp < 200u && o2n_rt_deep_deficit(a);
}

#define O2N_RT_BACKING_MS 320u
#define O2N_RT_PRESSURE_MS 1500u

/* Absolute budgets from the first attempt. Only extend small requests
   blocked by the reserve, never a lock timeout with enough memory or
   an unrelated kernel refusal. Probes, healing and present have <= 2 tries. */
static inline unsigned o2n_rt_backing_ms(bool enabled, bool limit, bool critical,
                                         unsigned tries, uint64_t size, O2nGbAttempt a,
                                         bool call_room)
{
    if (!enabled || !limit || tries <= 2 || (!critical && size > (64ull << 20))) {
        return 0;
    }
    if (call_room && size <= (16ull << 20) && !o2n_gb_phys_fits(a.available, a.need)) {
        return O2N_RT_PRESSURE_MS;
    }
    return O2N_RT_BACKING_MS;
}

/* The burst policy adds the cushion once. Use the full backing demand
   as the hint, even if only a small part is missing. */
static inline bool o2n_rt_priority(bool critical, unsigned passes, unsigned calls, unsigned tries)
{
    return critical || passes == 1 || calls + 1 == tries;
}
