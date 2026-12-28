#pragma once

/*
 * The GPU driver's memory for this process: the transfer memory nvdrv got
 * at its Initialize (gfx_service.c, 24 MiB). Every nvmap handle and every
 * GPU mapping of one takes some of it (about 1.5 KiB for a deko3d block:
 * one handle, its pitch mapping and the runtime's block-linear mapping).
 * When it is used up nvdrv answers 0x1000 (libnx: 0x235c) and the GPU
 * driver's side may stop, which takes the whole console down (EVT213: an
 * Atmosphere fatal screen after GetStatus read 0 KiB free; nvdrv never set
 * the 0x1000 error word the runtime waited for). Check each new handle and
 * bound the age and mapping count of the sample used by both GPU mapping
 * wrappers. The separate floors leave room for essential service work.
 * Portable: tested on the host.
 */

#include <stdbool.h>
#include <stdint.h>

/* Free bytes under which: textures with levels left out share their
   window's block instead of a block of their own (LOW); no new nvmap handle
   or GPU mapping is made for a texture (TEX_FLOOR); none for pools, buffers
   and the rest (FLOOR); the game stops, as the Switch 1 SDK stops a game out
   of that memory, since something the runtime does not gate is using it up
   (STOP). The runtime's own blocks the graphics service cannot go on without
   (a queue's command ring and its spill slices) are refused only there.
   The lowest free of EVT210c, which ran on, was 4.2 MiB. EVT214 hung in the
   Spirit Temple's loading: the floor refused a spill slice of queue 2's
   command ring, so the service thread waited for queue 2's GPU, which
   waited for an event queue 1 would set in work the game could not send
   (its thread waited for the service). Textures are refused first now, so
   about 1000 handles stay for the pools a scene makes. */
#define O2N_NV_LOW_BYTES (6u << 20)
#define O2N_NV_TEX_FLOOR_BYTES (9u << 19)
#define O2N_NV_FLOOR_BYTES (3u << 20)
#define O2N_NV_STOP_BYTES (1u << 20)

/* What a new handle or mapping is for (o2n_nv_room_level). */
enum {
    O2N_NV_FOR_ANY,     /* pools, buffers, virtual pools, the runtime's other blocks */
    O2N_NV_FOR_TEXTURE, /* a texture's block or image mappings */
    O2N_NV_FOR_SERVICE, /* what the graphics service cannot go on without */
};

enum {
    O2N_NV_ROOM_OK,
    O2N_NV_ROOM_LOW,
    O2N_NV_ROOM_REFUSE,
    O2N_NV_ROOM_STOP,
};

/* The free bytes under which a handle or mapping for that is refused. */
static inline uint64_t o2n_nv_floor(int what)
{
    return what == O2N_NV_FOR_TEXTURE ? O2N_NV_TEX_FLOOR_BYTES
           : what == O2N_NV_FOR_SERVICE ? O2N_NV_STOP_BYTES
                                        : O2N_NV_FLOOR_BYTES;
}

/* What free bytes of that memory allow for a handle or mapping for what
   (O2N_NV_FOR_*); known false (GetStatus failed, or nvdrv is not up yet):
   OK. */
static inline int o2n_nv_room_level(bool known, uint64_t free_bytes, int what)
{
    if (!known) {
        return O2N_NV_ROOM_OK;
    }
    if (free_bytes < O2N_NV_STOP_BYTES) {
        return O2N_NV_ROOM_STOP;
    }
    if (free_bytes < o2n_nv_floor(what)) {
        return O2N_NV_ROOM_REFUSE;
    }
    return free_bytes < O2N_NV_LOW_BYTES ? O2N_NV_ROOM_LOW : O2N_NV_ROOM_OK;
}

/* One atomic snapshot of free bytes and the sample time in milliseconds.
   Leave the high bit of the byte count for a failed refresh (the transfer
   arena is at most 24 MiB). An unknown sample is distinct from zero free.
   Only the reader that claimed refresh publishes. No caller waits for it. */
#define O2N_NV_UNKNOWN 0x7fffffffu
#define O2N_NV_STALE 0x80000000u
#define O2N_NV_CACHE_INIT { .sample = O2N_NV_UNKNOWN }

typedef struct {
    uint64_t sample;
    uint32_t reading, maps;
    uint32_t refreshes, failures, bursts;
} O2nNvCache;

static inline uint32_t o2n_nv_cached_bytes(uint64_t sample)
{
    return (uint32_t)sample & ~O2N_NV_STALE;
}

static inline int o2n_nv_cached_level(uint64_t sample, int what)
{
    uint32_t bytes = o2n_nv_cached_bytes(sample);
    int level = o2n_nv_room_level(bytes != O2N_NV_UNKNOWN, bytes, what);
    /* Do not issue an unlimited burst against a failed probe. Preserve the
       last known stop level and the command ring's separate floor. */
    if ((sample & O2N_NV_STALE) && what != O2N_NV_FOR_SERVICE && level < O2N_NV_ROOM_REFUSE) {
        return O2N_NV_ROOM_REFUSE;
    }
    return level;
}

/* A large run of mappings on existing handles can consume the margin in
   less than a millisecond. Count admitted attempts, including the handle
   that triggered the last read and mappings that failed in the driver.
   A rejected mapping never drives the burst counter or bypasses backoff. */
static inline bool o2n_nv_probe_due(uint64_t sample, uint32_t now, uint32_t maps, int what,
                                   bool mapping, bool *burst)
{
    uint32_t age = now - (uint32_t)(sample >> 32);
    uint32_t bytes = o2n_nv_cached_bytes(sample);
    *burst = false;
    if (sample & O2N_NV_STALE) {
        return age >= 2;
    }
    bool low = bytes < O2N_NV_LOW_BYTES;
    if (bytes == O2N_NV_UNKNOWN || age >= (low ? 2u : 16u)) {
        return true;
    }
    if (mapping && bytes >= o2n_nv_floor(what)) {
        uint32_t budget = bytes - o2n_nv_floor(what) < (64u << 10) ? 1u : low ? 8u : 64u;
        *burst = maps >= budget;
    }
    return *burst;
}

static inline bool o2n_nv_probe_begin(O2nNvCache *c)
{
    uint32_t zero = 0;
    if (!__atomic_compare_exchange_n(&c->reading, &zero, 1, false, __ATOMIC_ACQUIRE,
                                     __ATOMIC_RELAXED)) {
        return false;
    }
    /* Count concurrent admissions from before the IPC, never erase them
       when the reply arrives. */
    __atomic_store_n(&c->maps, 0, __ATOMIC_RELAXED);
    return true;
}

static inline uint64_t o2n_nv_probe_end(O2nNvCache *c, uint32_t now, bool ok, uint32_t bytes)
{
    if (!ok) {
        uint64_t prior = __atomic_load_n(&c->sample, __ATOMIC_RELAXED);
        bytes = o2n_nv_cached_bytes(prior) | O2N_NV_STALE;
        __atomic_add_fetch(&c->failures, 1, __ATOMIC_RELAXED);
    }
    uint64_t sample = ((uint64_t)now << 32) | bytes;
    __atomic_store_n(&c->sample, sample, __ATOMIC_RELEASE);
    __atomic_store_n(&c->reading, 0, __ATOMIC_RELEASE);
    return sample;
}

/* Texture blocks whose last texture went, waiting for the GPU to be done
   with them (nvn_dk.c fine_unref, fine_reap): first in, first out, by the
   present each was queued at. One thread. */
#define O2N_FINEQ_MAX 4096u

typedef struct {
    void *range;   /* the caller's (nvn_dk.c NvnRange) */
    uint32_t slot; /* its pool */
    uint32_t gen;  /* the pool's range generation when it was queued */
    uint32_t at;   /* the present it was queued at */
    uint32_t ticket; /* the caller's, to tell this entry from an older one */
} O2nFineItem;

typedef struct {
    O2nFineItem e[O2N_FINEQ_MAX];
    uint32_t head, n;
} O2nFineQ;

/* False when the queue is full (the caller keeps the block). */
static inline bool o2n_fineq_push(O2nFineQ *q, const O2nFineItem *it)
{
    if (!q || !it || q->head >= O2N_FINEQ_MAX || q->n >= O2N_FINEQ_MAX) {
        return false;
    }
    q->e[(q->head + q->n) % O2N_FINEQ_MAX] = *it;
    q->n++;
    return true;
}

/* The oldest item into *out and out of the queue, if it was queued at
   least age presents before now (now wraps); false otherwise. */
static inline bool o2n_fineq_pop_aged(O2nFineQ *q, uint32_t now, uint32_t age, O2nFineItem *out)
{
    if (!q || !out || q->head >= O2N_FINEQ_MAX || !q->n || q->n > O2N_FINEQ_MAX ||
        now - q->e[q->head].at < age) {
        return false;
    }
    *out = q->e[q->head];
    q->head = (q->head + 1) % O2N_FINEQ_MAX;
    q->n--;
    return true;
}

/* The parts of [lo, hi) that none of the n spans [s[i][0], s[i][1]) cover,
   in order, each passed to fn; returns how many. The spans may overlap
   each other and reach outside [lo, hi). nvn_dk.c fine_free: when a
   CPU-uncached texture block goes, only its memory no other block maps is
   made cached again (libnx's nvMapClose would do all of it). */
static inline uint32_t o2n_span_gaps(uint64_t lo, uint64_t hi, const uint64_t (*s)[2], uint32_t n,
                                     void (*fn)(void *ctx, uint64_t lo, uint64_t hi), void *ctx)
{
    uint32_t gaps = 0;
    uint64_t at = lo;
    while (at < hi) {
        /* A span over at moves it to that span's end; else the gap runs to
           the next span's start. */
        uint64_t next = hi;
        bool covered = false;
        for (uint32_t i = 0; i < n && !covered; i++) {
            if (s[i][0] <= at && at < s[i][1]) {
                covered = true;
                at = s[i][1] < hi ? s[i][1] : hi;
            } else if (s[i][0] > at && s[i][0] < next) {
                next = s[i][0];
            }
        }
        if (covered) {
            continue;
        }
        fn(ctx, at, next);
        gaps++;
        at = next;
    }
    return gaps;
}
