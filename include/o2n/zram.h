#pragma once

#ifdef __ASSEMBLER__
/* Included only for commit_asm.o. A compressed lazy chunk still has its
   mapped bit set. Divert translation faults before the ordinary hole
   repair can map zeroes. Use the existing per-thread unpin stack, never
   call C on Horizon's exception stack. Diagnostic reads retain their
   normal fixups. Only frame-saved registers x2..x8 are scratch here. */
    .pushsection .text.o2n_commit_entry, "ax", %progbits
    .global __wrap___libnx_exception_entry
    .type __wrap___libnx_exception_entry, %function
__wrap___libnx_exception_entry:
    cbz x1, o2n_normal_entry
    adrp x4, g_o2n_commit
    add x4, x4, :lo12:g_o2n_commit
    add x5, x4, #1, lsl #12
    add x5, x5, #200
    ldar x5, [x5]
    cbz x5, o2n_normal_entry
    ldr w3, [x1, #0x6c]
    lsr w6, w3, #26
    cmp w6, #0x24
    b.ne o2n_normal_entry
    and w3, w3, #0x3c
    cmp w3, #4
    b.ne o2n_normal_entry
    ldr x6, [x1, #0x58]
    adr x7, o2n_safe_copy_load
    cmp x6, x7
    b.eq o2n_normal_entry
    adr x7, o2n_safe_all_zero_load
    cmp x6, x7
    b.eq o2n_normal_entry
    ldr x2, [x1, #0x70]
    ldp x6, x7, [x4]
    sub x6, x2, x6
    cmp x6, x7
    b.hs o2n_normal_entry
    ldr w7, [x4, #0x18]
    lsr x6, x6, x7
    add x5, x5, x6, lsl #2
    ldar w5, [x5]
    cbz w5, o2n_normal_entry
    b .Lrestore_pinned
    .size __wrap___libnx_exception_entry, . - __wrap___libnx_exception_entry
    .popsection
#define __wrap___libnx_exception_entry o2n_normal_entry
#else

#include "o2n/giveback.h"
#include "o2n/cardlog.h"
#include "o2n/packpolicy.h"

#define O2N_ZRAM_CAP (192ull << 20)
#define O2N_ZRAM_SLAB (256u << 10)
#define O2N_ZRAM_UNIT 1024u
#define O2N_ZRAM_UNITS (O2N_ZRAM_SLAB / O2N_ZRAM_UNIT)
#define O2N_ZRAM_SPARES 2u

/* Card prefetch can keep extra empty slabs. Release one only if it can
   cover the shortfall without dipping into the normal fault spares. */
static inline bool o2n_zram_can_trim(uint64_t left, unsigned spares)
{
    const uint64_t need = O2N_GB_FAULT_RESERVE + O2N_GB_CHUNK;
    return spares > O2N_ZRAM_SPARES && left < need && need - left <= O2N_ZRAM_SLAB;
}

typedef enum {
    O2N_POOL_OWNER, O2N_POOL_INFO, O2N_POOL_RESERVE, O2N_POOL_CARD,
    O2N_POOL_PAUSE, O2N_POOL_THREADS, O2N_POOL_RESTORE, O2N_POOL_CAUSES
} O2nPoolCause;

typedef struct {
    uint32_t failures[O2N_POOL_CAUSES];
    O2nPoolCause cause;
    uint64_t need_bytes, free_bytes;
    bool emergency;
} O2nPoolStats;
#define O2N_ZRAM_LIMIT (48u << 10)
#define O2N_ZRAM_MAX (1u << 20) /* GB_MAX_ALIAS / 64 KiB */

typedef struct {
    /* After a fast restore the unused slab holds the millisecond fraction.
       Heat 1..5 identifies the last cooldown (30..480 s), even at saturation. */
    uint16_t slab : 10, heat : 3, fast_streak : 2, pool_only : 1;
    uint16_t bytes; /* 0 resident, UINT16_MAX raw card chunk, otherwise LZ4 length */
    uint16_t tag; /* tracking time or cooldown deadline when resident, checksum when compressed */
    union {
        uint8_t offset; /* slot while compressed */
        uint8_t refault_seconds; /* known fast fault age while resident */
    };
    uint8_t flags;
} O2nZramPage;

#ifdef __cplusplus
static_assert(sizeof(O2nZramPage) == 8, "zram page metadata");
#else
_Static_assert(sizeof(O2nZramPage) == 8, "zram page metadata");
#endif

typedef struct {
    uint64_t used_slots, allocated, align_waste, holes;
    uint32_t sparse25, sparse50;
} O2nZramStats;

typedef bool (*O2nZramExpired)(uint64_t deadline);

#define O2N_ZRAM_PRESSURE (48ull << 20)
#define O2N_ZRAM_ATTEMPTS 8u
#define O2N_ZRAM_SLABS (O2N_ZRAM_CAP / O2N_ZRAM_SLAB)
#define O2N_ZRAM_GROUP 1024u
#define O2N_ZRAM_RECENT 4096u
#define O2N_ZERO_REGION_SHIFT 24u
#define O2N_ZERO_REGIONS 4096u

static inline unsigned o2n_zram_attempts(uint64_t left)
{
    return left < (24ull << 20) ? O2N_ZRAM_ATTEMPTS : left < O2N_ZRAM_PRESSURE ? 6 : 2;
}

/* Only train on completed reads. Leave at least an eighth of the
   rotating scan for rediscovery of both zeros and cold candidates. */
typedef struct {
    unsigned misses;
    uint32_t budget;
    uint64_t reduced;
} O2nZeroFeedback;

static inline uint32_t o2n_zero_budget(O2nZeroFeedback *f, uint32_t full, bool pressure)
{
    if (pressure) {
        f->misses = 0;
    }
    unsigned shift = f->misses / 2;
    f->reduced += shift != 0;
    return f->budget = full >> shift;
}

static inline void o2n_zero_feedback(O2nZeroFeedback *f, uint64_t read, uint64_t zero)
{
    if (zero > read / 256) {
        f->misses = 0;
    } else if (read >= (8u << 20) && f->misses < 6) {
        f->misses++;
    }
}

/* A batch of eight known-age faults within 30 s. Only the physical
   owner trains it. Publish the timestamp separately for the supervisor. */
typedef struct {
    uint16_t start;
    uint8_t count, fast5, fast30;
    uint32_t signal;
} O2nPackFeedback;

static inline void o2n_pack_feedback(O2nPackFeedback *f, uint16_t now, uint16_t age)
{
    if (!f->count || (uint16_t)(now - f->start) > 30) {
        f->start = now;
        f->count = f->fast5 = f->fast30 = 0;
    }
    f->fast5 += age <= 5;
    f->fast30 += age <= 30;
    if (++f->count == 8) {
        uint32_t signal = f->fast5 >= 2 || f->fast30 >= 4 ? 0x10000u | now : 0;
        __atomic_store_n(&f->signal, signal, __ATOMIC_RELAXED);
        f->count = 0;
    }
}

static inline bool o2n_pack_throttle(O2nPackFeedback *f, uint16_t now, uint64_t left)
{
    uint32_t signal = __atomic_load_n(&f->signal, __ATOMIC_RELAXED);
    if (signal && (uint16_t)(now - signal) > 30) {
        __atomic_compare_exchange_n(&f->signal, &signal, 0, false, __ATOMIC_RELAXED,
                                    __ATOMIC_RELAXED);
        return false;
    }
    return signal && left >= (512ull << 20);
}

/* One decision per region per pass. Only completed reads train the next
   interval. A hit anywhere in the region cancels the entire miss streak. */
typedef struct {
    uint64_t mapping;
    uint32_t pass;
    uint8_t delay, remaining;
    bool skip : 1, sampled : 1, hit : 1;
} O2nZeroRegion;

static inline bool o2n_zero_skip(O2nZeroRegion *r, uint32_t pass, uint64_t mapping, bool urgent)
{
    if (r->mapping != mapping) {
        r->mapping = mapping;
        r->delay = r->remaining = 0;
        r->skip = r->sampled = r->hit = false;
    }
    if (r->pass != pass) {
        r->pass = pass;
        r->sampled = r->hit = false;
        r->skip = r->remaining && !urgent;
        r->remaining -= r->skip;
    }
    return r->skip && !urgent;
}

static inline void o2n_zero_sample(O2nZeroRegion *r, bool hit)
{
    if (hit) {
        r->hit = true;
        r->delay = r->remaining = 0;
    } else if (!r->hit && !r->sampled) {
        r->delay = r->delay >= 16 ? 16 : r->delay ? 2 * r->delay : 2;
        r->remaining = r->delay;
    }
    r->sampled = true;
}

static inline void o2n_own_zero_sample(O2nZeroRegion *r, bool hit, const O2nZeroFeedback *f)
{
    o2n_zero_sample(r, hit);
    if (!r->hit && f->misses >= 2) {
        r->remaining = r->delay * 2;
    }
}

/* Supervisor only. A chunk observed resident shortly after a successful
   zero return was remapped by a fault or an explicit backing request. */
typedef struct {
    uint32_t chunk;
    uint16_t stamp;
    uint8_t heat;
    bool pending;
} O2nZeroHeat;

static inline void o2n_zero_return(O2nZeroHeat *h, uint32_t chunk, uint16_t now)
{
    if (h->chunk != chunk) {
        h->heat = 0;
    }
    h->chunk = chunk;
    h->stamp = now;
    h->pending = true;
}

static inline bool o2n_zero_cooling(O2nZeroHeat *h, uint32_t chunk, uint16_t now)
{
    if (h->chunk != chunk) {
        return false;
    }
    if (h->pending) {
        h->pending = false;
        if ((uint16_t)(now - h->stamp) > 30) {
            h->heat = 0;
            return false;
        }
        if (h->heat < 5) {
            h->heat++;
        }
        h->stamp = now;
    }
    return h->heat && (uint16_t)(now - h->stamp) < (15u << h->heat);
}

/* Physical owner protects the FIFOs, slots and staging cache. Page numbers
   in the FIFOs are one-based. Non-RAM slab numbers encode the
   card slot, keeping the alias page table at eight bytes per chunk. */
#define O2N_CARD_SLOTS ((1024u << 20) / O2N_ZRAM_LIMIT)
#define O2N_CARD_LOG_SLOTS ((1024u << 20) / O2N_CARDLOG_SLOT)
#define O2N_CARD_DEMANDS 8u
#define O2N_CARD_STAGES (O2N_CARD_DEMANDS + 1u)
#define O2N_CARD_BATCH 16u

typedef enum {
    O2N_CARD_LAYOUT_SCATTER = 0,
    O2N_CARD_LAYOUT_LOG = 1
} O2nCardLayout;

typedef struct {
    uint32_t prev : 21, warm : 1, restored : 1, refault : 1;
    uint32_t next;
    uint32_t stamp; /* Monotonic seconds of the last save or restore. */
} O2nCardLink;

typedef struct {
    uint32_t first, last;
} O2nCardQueue;

typedef struct {
    uint32_t id, slot, bytes, crc;
} O2nCardWrite;

typedef struct {
    uint32_t id;
    uint64_t queued_at;
} O2nCardDemand;

/* Heap records use the same slot allocator and I/O workers as physical
   pages. Only the supervisor and workers take the physical owner. Faults
   and drops publish requests and retire slots atomically. */
#define O2N_HEAP_CARD_BASE 0x40000000u
#define O2N_HEAP_STAGES 4u
#define O2N_HEAP_BATCH 4u
#define O2N_HEAP_WRITE_LIMIT (3ull << 30)
#define O2N_HEAP_READY 0x80000000u
#define O2N_HEAP_HELD 0x40000000u

typedef struct {
    uint32_t state; /* one-based slot, HELD while submitting or consuming */
    uint64_t queued_at, ready_at;
    uint8_t data[O2N_ZRAM_LIMIT];
} O2nHeapRead;
static inline bool o2n_heap_card_record(uint32_t rec)
{
    return rec - O2N_HEAP_CARD_BASE < O2N_CARD_LOG_SLOTS;
}

typedef struct {
    uint32_t *records;
    uint64_t *was, *pool_tags;
    uint8_t *age;
    uint32_t count, pages, cursor, next_scan;
    uint64_t store;
    uint64_t (*release)(uint32_t);
    bool write_active, write_emergency;
    uint8_t empty_map_passes;
    bool restore_rescue;
    uint32_t emergency_request;
    uint64_t emergency_scans, emergency_queued, emergency_spilled, emergency_blocked;
    uint64_t emergency_full, emergency_budget, emergency_empty;
    uint64_t emergency_requests, emergency_deferred, emergency_recovered;
    uint32_t writing[O2N_HEAP_BATCH], write_idx[O2N_HEAP_BATCH]; /* invalidated on drop or restore */
    O2nHeapRead reads[O2N_HEAP_STAGES];
    uint32_t next_read; /* reader rotates through pending requests */
    uint64_t retired[O2N_CARDLOG_WORDS(O2N_CARD_LOG_SLOTS)];
    uint16_t bytes[O2N_CARD_LOG_SLOTS];
    uint64_t spilled, restored, saved, written;
    uint64_t read_hits, read_evictions;
} O2nHeapCard;

typedef struct {
    uint32_t demand_count, work_seq, result_seq;
    O2nCardDemand demands[O2N_CARD_DEMANDS];
    O2nCardQueue spill[2]; /* cold, then warm */
    uint32_t free_slot, capacity, slot_bytes;
    uint32_t read_id, speculative;
    void (*signal)(uint32_t *);
    uint64_t (*read_clock)(void);
    uint64_t merged, full, prefetched, hits, rejected;
    /* Keep the original until durable publication, even at zero free RAM. */
    bool raw_emergency, packed_log;
    uint32_t raw_id[O2N_CARD_BATCH], raw_pending, raw_flush_at;
    uint64_t raw_stamp[O2N_CARD_BATCH + O2N_CARD_RAW_EXTRA];
    O2nCardMetric residence, batch_records;
    uint64_t raw_spilled, fallback_chunks, emergency_chunks, fallback_denied;
    uint8_t raw[O2N_CARD_BATCH][O2N_CARDLOG_SLOT];
    uint8_t input[O2N_CARDLOG_SLOT];
    O2nCardLink *links;
    uint32_t crc_or_next[O2N_CARD_SLOTS];
    uint32_t staged[O2N_CARD_STAGES], victim;
    uint8_t cache[O2N_CARD_STAGES][O2N_CARDLOG_SLOT];
    uint64_t spilled_chunks, staged_back, card_bytes, card_io_errors;
    bool heap_enabled;
    bool disabled, warm_off; /* set warm_off at startup before any saves */
    O2nHeapCard heap;
    O2nCardLog log; /* physical owner required to inspect or change */
    uint64_t log_bits[O2N_CARDLOG_WORDS(O2N_CARD_LOG_SLOTS)];
    uint8_t log_used[O2N_CARDLOG_SEGS(O2N_CARD_LOG_SLOTS)];

    /* A batch reserves slots until finish. Only the physical owner touches
       each id. During I/O the writer owns the CRCs and gather buffer. */
    uint32_t write_count;
    bool write_reclaim;
    O2nCardWrite writes[O2N_CARD_BATCH];
    uint8_t buffer[O2N_CARD_BATCH * O2N_CARDLOG_SLOT];
} O2nZramCard;

/* Log-layout cards can map extra staging alongside their link index.
   The smaller card layout still works with separately allocated links. */
typedef struct {
    O2nZramCard card;
    uint32_t raw_id[O2N_CARD_RAW_EXTRA];
    uint8_t raw[O2N_CARD_RAW_EXTRA][O2N_CARDLOG_SLOT];
    O2nCardLink links[];
} O2nZramCardStorage;

static inline unsigned o2n_zram_raw_slots(const O2nZramCard *card)
{
    /* The extended initializer places the link index after the extra
       staging storage. Ordinary cards have a separate link index. */
    uintptr_t links = (uintptr_t)card + offsetof(O2nZramCardStorage, links);
    return (uintptr_t)card->links == links ? O2N_CARD_BATCH + O2N_CARD_RAW_EXTRA : O2N_CARD_BATCH;
}

static inline unsigned o2n_card_cold_slots(const O2nZramCard *c)
{
    unsigned slots = o2n_zram_raw_slots(c);
    return slots - (slots > O2N_CARD_BATCH ? O2N_CARD_RAW_RESERVE : 1);
}

/* Keep the 64 KiB gather stride. On disk small records use half a page.
   Larger records own an aligned pair, never spanning a segment. */
static inline unsigned o2n_card_stride(const O2nZramCard *c)
{
    return c->slot_bytes >> c->packed_log;
}

static inline bool o2n_card_take_record(O2nZramCard *c, unsigned bytes, uint32_t *slot)
{
    O2nCardLog *l = &c->log;
    bool single = bytes <= o2n_card_stride(c);
    if (single && (!c->packed_log || l->nslots - l->taken == 2 * l->free_pairs)) {
        return o2n_cardlog_take(l, 1, slot) != 0;
    }
    if (!slot || !c->packed_log || bytes > c->slot_bytes ||
        (!single && (!l->free_pairs || l->taken + 2 > l->nslots))) {
        return false;
    }
    /* Fill a half-used pair before splitting another one. Each packed
       segment has an even number of slots, so mates share a bitmap word. */
    unsigned words = O2N_CARDLOG_WORDS(l->nslots);
    for (unsigned i = 0; i < words; i++) {
        unsigned w = (l->head / 64 + i) % words;
        uint64_t avail = ~l->bits[w];
        unsigned tail = l->nslots - 64 * w;
        if (tail < 64) {
            avail &= (1ull << tail) - 1;
        }
        const uint64_t even = 0x5555555555555555ull;
        uint64_t pairs = avail & (avail >> 1) & even;
        uint64_t choices = single ? avail & ~(pairs | (pairs << 1)) : pairs;
        if (choices) {
            unsigned at = 64 * w + __builtin_ctzll(choices);
            unsigned n = single ? 1 : 2;
            l->bits[w] |= (single ? 1ull : 3ull) << (at % 64);
            l->free_pairs -= !single;
            l->in_holes = l->seg_used[at / O2N_CARDLOG_SEG] != 0;
            l->seg_used[at / O2N_CARDLOG_SEG] += n;
            l->taken += n;
            l->runs++;
            l->seq += at == l->head;
            l->wraps += at < l->head;
            l->holes += l->in_holes ? n : 0;
            l->fresh += l->in_holes ? 0 : n;
            l->head = at + n;
            *slot = at;
            return true;
        }
    }
    return false;
}

static inline void o2n_card_free_record(O2nZramCard *c, uint32_t slot, unsigned bytes)
{
    o2n_cardlog_free(&c->log, slot, 1 + (bytes > o2n_card_stride(c)));
}

static inline bool o2n_card_payload_valid(uint32_t bytes, uint32_t slot_bytes)
{
    return bytes && bytes <= slot_bytes && (bytes <= O2N_ZRAM_LIMIT || bytes == O2N_CARDLOG_SLOT);
}

typedef struct {
    uint64_t window_ms;
    unsigned pass_left, window_left, quota;
    unsigned pass_used, window_used;
    unsigned window_quota, emergency_quota, pending_limit;
    bool manual;
    const uint32_t *sync_readers;
    uint64_t admitted;
} O2nRawSpill;

static inline bool o2n_card_raw_pressure(uint64_t left, uint64_t below, bool urgent)
{
    return left < below || urgent || left < (128ull << 20);
}

static inline bool o2n_card_raw_pair(const O2nZramCard *c)
{
    return !c->packed_log || c->log.free_pairs > c->raw_pending;
}

static inline unsigned o2n_card_raw_reserved(const O2nZramCard *c)
{
    return c->log.taken + c->raw_pending * (c->packed_log ? 2u : 1u);
}

static inline void o2n_card_raw_capacity(const O2nZramCard *c, O2nRawPressure *p)
{
    p->has_aligned_pair = o2n_card_raw_pair(c);
    p->slots_under_75 = o2n_card_raw_reserved(c) < c->log.nslots * 3 / 4;
    p->queue_full = c->raw_pending >= o2n_card_cold_slots(c);
}

static inline bool o2n_card_raw_room_mode(const O2nZramCard *c, bool manual)
{
    return c && !c->disabled && c->slot_bytes == O2N_CARDLOG_SLOT &&
           o2n_card_raw_pair(c) &&
           o2n_card_raw_reserved(c) + (c->packed_log ? 2u : 1u) <=
               (c->raw_emergency && !manual ? c->log.nslots : c->log.nslots * 3 / 4);
}

static inline bool o2n_card_raw_room(const O2nZramCard *c)
{
    return o2n_card_raw_room_mode(c, false);
}

static inline O2nRawPlan o2n_card_raw_plan(const O2nZramCard *c, O2nRawPressure p)
{
    O2nRawPlan plan = o2n_raw_spill_plan(p);
    unsigned slots = o2n_card_cold_slots(c);
    if (plan.pending_limit > slots) {
        plan.pending_limit = slots;
    }
    return plan;
}

static inline bool o2n_raw_spill_aged(bool sampled, uint16_t age)
{
    return sampled && age >= O2N_RAW_COLD_SECONDS;
}

/* Changing tier never refills a spent pass or window, even after a
   temporary safety downshift. A zero quota selects the legacy limit. */
static inline unsigned o2n_raw_quota(const O2nRawSpill *raw)
{
    return raw->quota ? raw->quota : O2N_RAW_PASS_CHUNKS;
}

static inline void o2n_raw_spill_limit(O2nRawSpill *raw, unsigned quota)
{
    raw->quota = quota;
    raw->pass_left = quota > raw->pass_used ? quota - raw->pass_used : 0;
    raw->window_left = quota > raw->window_used ? quota - raw->window_used : 0;
}

static inline void o2n_raw_spill_spend(O2nRawSpill *raw)
{
    raw->pass_left--;
    raw->window_left--;
    raw->pass_used++;
    raw->window_used++;
    raw->admitted++;
}

static inline bool o2n_raw_spill_budget(O2nRawSpill *raw, uint64_t now_ms)
{
    if (now_ms - raw->window_ms >= O2N_RAW_WINDOW_MS) {
        raw->window_ms = now_ms;
        raw->window_used = 0;
        raw->window_quota = raw->emergency_quota = 0;
        raw->window_left = o2n_raw_quota(raw);
    }
    return raw->pass_left && raw->window_left;
}

/* One observation per active budget window, classified by the highest
   tier reached. Count a new emergency level at most once per window. */
static inline void o2n_raw_window_plan(O2nRawSpill *raw, O2nRawWindows *counts,
                                       O2nRawPlan plan, uint64_t ms)
{
    raw->pending_limit = plan.pending_limit;
    raw->manual = plan.manual;
    o2n_raw_spill_limit(raw, plan.quota);
    if (ms - raw->window_ms >= O2N_RAW_WINDOW_MS && raw->window_quota) {
        __atomic_add_fetch(&counts->tier_windows[o2n_raw_tier_index(raw->window_quota)], 1, __ATOMIC_RELAXED);
    }
    o2n_raw_spill_budget(raw, ms);
    if (plan.quota > raw->window_quota) {
        raw->window_quota = plan.quota;
    }
    if (plan.emergency && plan.quota > raw->emergency_quota) {
        __atomic_add_fetch(&counts->emergency_promotions, 1, __ATOMIC_RELAXED);
        raw->emergency_quota = plan.quota;
    }
}

/* Only cold samples may bypass the normal reservation under pressure. */
static inline void o2n_card_raw_mode(O2nZramCard *c, uint64_t left, bool failed)
{
    if (c) {
        c->raw_emergency = failed || left < (128ull << 20);
    }
}

/* The link index covers the entire alias, including uncommitted chunks.
   Keep it with zram metadata, outside the launcher heap. */
static inline uint64_t o2n_zram_card_bytes(uint64_t count)
{
    return count && count <= O2N_ZRAM_MAX
               ? (sizeof(O2nZramCard) + count * sizeof(O2nCardLink) + 4095) & ~4095ull
               : 0;
}

#include "o2n/zram_heat.h"

/* Optional physical-chunk diagnostics. Owned by the physical owner, including
   snapshots. No game pointers are followed when reading a completed check. */
#define O2N_ZRAM_SAVED 16384u
#define O2N_ZRAM_CHECKS 512u

typedef enum {
    O2N_CHECK_OK, O2N_CHECK_SOURCE, O2N_CHECK_DECODE, O2N_CHECK_TAG,
    O2N_CHECK_COPY, O2N_CHECK_RESUME, O2N_CHECK_MAP
} O2nCheckStage;

typedef struct {
    uint64_t addr, before, decoded, copied, resume;
    uint32_t save_id, restore_id, rc;
    O2nCheckStage stage;
    bool full, fault, card;
} O2nZramCheck;

typedef struct {
    uint64_t hash;
    uint32_t page_id, event;
} O2nSavedHash;

/* Only the first two pointer fields of a registered record. Four entries
   per bucket cover multiple inline arrays sharing a physical chunk. */
#define O2N_WATCH_BUCKETS 256u
#define O2N_WATCH_WAYS 4u
typedef enum {
    O2N_WATCH_PUT, O2N_WATCH_SAVE, O2N_WATCH_DECODE, O2N_WATCH_COPY, O2N_WATCH_RESUME,
    O2N_WATCH_STAGES
} O2nWatchStage;

typedef struct {
    uint64_t addr, source, serial;
    uint64_t pair[O2N_WATCH_STAGES][2];
    uint32_t valid, save_id, restore_id;
} O2nRecordWatch;

typedef struct {
    O2nRecordWatch watch[O2N_WATCH_BUCKETS][O2N_WATCH_WAYS];
    uint64_t serial;
    O2nSavedHash saved[O2N_ZRAM_SAVED];
    O2nZramCheck recent[O2N_ZRAM_CHECKS], first_bad, pending;
    uint64_t count, mismatches, incomplete, maps_failed, held;
    bool hold;
} O2nZramAudit;

typedef struct {
    O2nZramAudit *audit;
    uint64_t base, arena;
    O2nZramCard *card;
    uint32_t count;
    bool disabled, hot_backoff, priming;
    uint32_t publishing_pools; /* pin established but host span not yet visible */
    O2nZramPage *pages;
    uint64_t bitmap[O2N_ZRAM_SLABS][O2N_ZRAM_UNITS / 64];
    uint16_t used[O2N_ZRAM_SLABS];
    uint8_t mapped[O2N_ZRAM_SLABS];
    unsigned spares, freed_chunks;
    uint64_t slab_denied, slab_errors, store_failures;
    uint64_t chunks, payload, slabs, faults, skips, races, failures;
    uint64_t incomp_chunks, raw_rejected[O2N_RAW_REJECTIONS]; /* physical owner */
    uint32_t raw_peak;
    uint64_t repeats, cooldown_hits, compacted_slabs, moved_chunks, compacted_bytes;
    uint32_t (*seconds)(void); /* Monotonic clock for saved and restored ages. */
    O2nPackFeedback pack_feedback;
    O2nHeat heat_stats; /* protected by physical owner */
    uint64_t age_skips, fast_refaults_5s, fast_refaults_30s;
    uint64_t hot_rejects_5s, hot_rejects_30s; /* disjoint: <=5 s and (5,30] s */
    O2nPoolCause last_failure; /* materialization only, protected by phys_owner */
    uint64_t wait_memory, wait_card, wait_busy, wait_exhausted;
    uint64_t wait_pause_lock, wait_peer_pause, wait_phys_owner;
    uint64_t last_peer; /* atomic pair: handle in high half, Result in low half */
    /* Recent compression times are advisory. Collisions drop samples. */
    struct {
        uint32_t index;
        uint32_t stamp;
    } recent[O2N_ZRAM_RECENT];
    /* Logical map changes can leave identical QueryMemory boundaries. */
    uint32_t generation[O2N_ZERO_REGIONS];
    /* One bit per 64 MiB of alias per slab, plus inclusive page bounds. */
    uint64_t groups[O2N_ZRAM_SLABS][O2N_ZRAM_MAX / O2N_ZRAM_GROUP / 64];
    uint32_t first[O2N_ZRAM_SLABS], last[O2N_ZRAM_SLABS];
    uint32_t cursor, owners[O2N_ZRAM_UNITS];
    uint32_t covered;
    uint16_t source, next_source, found;
    bool scanning;
    O2nCommitMapFn map, unmap;
} O2nZram;

/* Only published unmaps can fund growth below the normal fault reserve.
   Leave at least one whole chunk free. When RAM holds zero slabs and the
   SD card swap is active with room, allow one bootstrap slab above a 2 MiB
   floor so a prior trim cannot deadlock compressible stores below 16 MiB.
   The spare itself is immediately releasable if a fault needs more. */
static inline bool o2n_zram_bootstrap(const O2nZram *z, uint64_t available)
{
    return !z->priming && !z->slabs && z->card && !z->card->disabled &&
           (z->card->log.nslots ? z->card->log.taken < z->card->capacity :
                                  z->card->free_slot < z->card->capacity) &&
           available >= (2ull << 20) + O2N_ZRAM_SLAB;
}

static inline bool o2n_zram_slab_fits(const O2nZram *z, uint64_t available)
{
    /* Speculative growth must also pass the map callback's fresh check.
       Only demand and earned refills may use the exceptions below. */
    if (z->priming) {
        return o2n_gb_phys_fits(available, O2N_ZRAM_SLAB);
    }
    if (o2n_gb_phys_fits(available, O2N_ZRAM_SLAB) ||
        (z->freed_chunks > O2N_ZRAM_SLAB / O2N_GB_CHUNK &&
         available >= O2N_GB_CHUNK + O2N_ZRAM_SLAB)) {
        return true;
    }
    return o2n_zram_bootstrap(z, available);
}

static inline bool o2n_zram_slab_allow(const O2nZram *z, uint64_t available, uint64_t size,
                                       bool phys_first)
{
    return available != UINT64_MAX && o2n_zram_slab_fits(z, available) &&
           (!phys_first || o2n_gb_phys_fits(available, size) ||
            (size == O2N_ZRAM_SLAB && o2n_zram_bootstrap(z, available)));
}

/* Physical owner required. Faults may consume the card floor. Release
   one spare while RAM holds data, otherwise return all remaining slabs.
   This resets refill credit, unlike routine card spill cleanup. */
void o2n_zram_trim(O2nZram *z);

/* Physical owner required. Prime one empty slab per background tick. */
#define O2N_ZRAM_PRIME_SLABS 8u
bool o2n_zram_prime(O2nZram *z, uint64_t available);
uint64_t o2n_zram_trim_for_map(O2nZram *z, uint64_t available, uint64_t need);

/* Ordinary remap under the physical owner: never spend refill credit or
   fault spares. True only if one slab was actually returned. */
bool o2n_zram_trim_normal(O2nZram *z, uint64_t left);
uint64_t o2n_zram_trim_pool(O2nZram *z, uint64_t available, uint64_t need);

/* Physical owner required, compaction is never called by the fault path. */
O2nZramStats o2n_zram_stats(const O2nZram *z);
static inline bool o2n_zram_should_compact(const O2nZram *z, uint64_t available)
{
    if (available >= (160ull << 20) || z->slabs < (z->spares + 2) * O2N_ZRAM_SLAB) {
        return false;
    }
    O2nZramStats stats = o2n_zram_stats(z);
    /* Spare slabs are deliberately empty, not fragmented. */
    return (available < (80ull << 20) && stats.sparse50) || stats.sparse50 >= 2 ||
           stats.holes >= (1ull << 20) + z->spares * O2N_ZRAM_SLAB;
}

uint64_t o2n_zram_compact(O2nZram *z, unsigned limit, O2nZramExpired expired, uint64_t deadline);
bool o2n_zram_pinned(O2nZram *z, uint64_t addr);

extern O2nZram g_o2n_zram;
extern uint64_t g_o2n_phys_owner;

/* Serialized by the physical owner. Pinning is sticky through partial unmaps. */
void o2n_zram_track(O2nZram *z, uint64_t addr, uint64_t size);
void o2n_zram_pin(O2nZram *z, uint64_t addr, uint64_t size);
void o2n_zram_pin_pool(O2nZram *z, uint64_t addr, uint64_t size);
bool o2n_zram_retire_pool_pin(O2nZram *z, uint64_t addr);
bool o2n_zram_device_pinned(O2nZram *z, uint64_t addr, uint64_t size);
/* Clear the permanent PIN flag on [addr, addr + size) once the caller has
   verified no hardware/kernel user remains (e.g. drained fenced gpu_cold). */
void o2n_zram_unpin(O2nZram *z, uint64_t addr, uint64_t size);
void o2n_zram_remove(O2nZram *z, uint64_t addr, uint64_t size);
bool o2n_zram_out(O2nZram *z, uint64_t addr);
bool o2n_zram_mature_mode(O2nZram *z, uint64_t addr, uint16_t now, bool urgent, bool pressure);
static inline bool o2n_zram_mature(O2nZram *z, uint64_t addr, uint16_t now, bool urgent)
{
    return o2n_zram_mature_mode(z, addr, now, urgent, false);
}
bool o2n_zram_eligible(O2nZram *z, uint64_t addr, uint16_t now);
/* Pressure may resample a compression rejection while its retry timer runs. */
bool o2n_zram_sample_eligible(O2nZram *z, uint64_t addr, uint16_t now, bool retry_reject);
/* A known fast return can release its restore cooldown after the emergency guard. */
bool o2n_zram_hot_ready(O2nZram *z, uint64_t addr, uint16_t now, bool emergency);
bool o2n_zram_rejected(O2nZram *z, uint64_t addr, uint16_t now);
static inline bool o2n_zram_age_bypass(uint64_t left, bool pressure)
{
    return pressure || left < (128ull << 20);
}

static inline uint32_t o2n_zram_age_floor(uint32_t seconds, uint64_t left, bool pressure)
{
    return o2n_zram_age_bypass(left, pressure) ? 0 : seconds;
}

bool o2n_zram_recent_restore(const O2nZram *z, uint32_t index, uint16_t now, uint64_t left);
bool o2n_zram_raw_cold(O2nZram *z, uint64_t addr, uint16_t now);
uint32_t o2n_zram_restore(O2nZram *z, uint64_t addr, uint16_t now, bool fault);
/* Only after successful physical restore, before releasing the stopped peers. */
void o2n_zram_before_resume(O2nZram *z, uint64_t addr);
bool o2n_zram_watch(O2nZram *z, uint64_t addr, uint64_t source, const uint64_t pair[2]);
bool o2n_zram_watch_get(const O2nZram *z, uint64_t addr, O2nRecordWatch *out);
bool o2n_zram_last_check(const O2nZram *z, uint64_t addr, O2nZramCheck *out);
const char *o2n_zram_stage(O2nCheckStage stage);
O2nReclaimResult o2n_zram_save(O2nZram *z, O2nGiveback *g, uint64_t addr,
                               uint16_t now, const O2nReclaimOps *ops);
/* Paused, with the physical owner and keep lock. The caller excludes live
   pools and in-flight SVCs. Never discard nonzero data from a finalized pool. */
O2nReclaimResult o2n_zram_save_kept(O2nZram *z, O2nGiveback *g, const O2nGbKeep *k,
                                    uint64_t addr, uint16_t now, const O2nReclaimOps *ops);
/* Keep the source stable from hashing through this call. Pass a raw budget
   only for an aged matching sample under current low-headroom pressure. */
O2nReclaimResult o2n_zram_save_hashed(O2nZram *z, O2nGiveback *g, uint64_t addr,
                                     uint16_t now, const O2nReclaimOps *ops, uint64_t hash,
                                     O2nRawSpill *raw);

static inline bool o2n_zram_materialize_fits(uint64_t available, bool ipc_small)
{
    return ipc_small ? o2n_gb_ipc_fits(available, O2N_GB_CHUNK)
                     : o2n_gb_phys_fits(available, O2N_GB_CHUNK);
}

/* The exception is for the compressed remainder of a pool, never its
   declared span or just the next chunk. Recheck before each map. */
static inline bool o2n_zram_pool_fits(const O2nPoolStats *pool)
{
    return o2n_gb_phys_fits(pool->free_bytes, O2N_GB_CHUNK) ||
           (pool->emergency && pool->need_bytes && pool->need_bytes <= O2N_GB_IPC_SMALL_MAX &&
            o2n_gb_ipc_fits(pool->free_bytes, pool->need_bytes));
}

uint32_t o2n_zram_back_pool(O2nZram *z, O2nGiveback *g, uint64_t addr, uint64_t size,
                            uint32_t (*back)(uint64_t, O2nPoolStats *), O2nPoolStats *pool);
uint32_t o2n_zram_back_ex(O2nZram *z, O2nGiveback *g, uint64_t addr, uint64_t size,
                          uint32_t (*back)(uint64_t, bool ipc_small), bool ipc_small);
uint32_t o2n_zram_back(O2nZram *z, O2nGiveback *g, uint64_t addr, uint64_t size,
                       uint32_t (*back)(uint64_t, bool));

/* Init before game entry with zeroed card and count links. The default uses
   sequential 64 KiB slots. Use init_layout for the legacy 48 KiB free list. */
void o2n_zram_card_init(O2nZram *z, O2nZramCard *card, O2nCardLink *links, uint32_t mib);
void o2n_zram_card_init_layout(O2nZram *z, O2nZramCard *card, O2nCardLink *links,
                               uint32_t mib, O2nCardLayout layout);
/* Submission and cancellation require the physical owner. Workers may
   inspect the count without it. The active demand stays queued until done. */
static inline uint32_t o2n_heap_card_pending(const O2nZramCard *c)
{
    unsigned start = __atomic_load_n(&c->heap.next_read, __ATOMIC_RELAXED);
    for (unsigned n = 0; n < O2N_HEAP_STAGES; ++n) {
        const O2nHeapRead *r = &c->heap.reads[(start + n) % O2N_HEAP_STAGES];
        uint32_t state = __atomic_load_n(&r->state, __ATOMIC_ACQUIRE);
        if (state && !(state & (O2N_HEAP_READY | O2N_HEAP_HELD))) {
            return state;
        }
    }
    return 0;
}

static inline bool o2n_card_pending(const O2nZramCard *c)
{
    return c && (__atomic_load_n(&c->demand_count, __ATOMIC_ACQUIRE) ||
                 o2n_heap_card_pending(c));
}

/* Reserve fallback capacity independently of both quota and write batch. */
static inline unsigned o2n_raw_stage_limit(const O2nRawSpill *raw)
{
    return raw->pending_limit ? raw->pending_limit : o2n_raw_pending_limit(O2N_RAW_PASS_CHUNKS);
}

static inline O2nRawReject o2n_card_raw_stage_reason(const O2nZramCard *c, unsigned pending_limit)
{
    if (o2n_card_pending(c)) {
        return O2N_RAW_READ_PRIO;
    }
    if (!o2n_card_raw_room(c)) {
        return c && !o2n_card_raw_pair(c) ? O2N_RAW_BLOCK_PAIRS : O2N_RAW_CARD;
    }
    if (c->raw_pending >= o2n_card_cold_slots(c)) {
        return O2N_RAW_STAGE_FULL;
    }
    return c->raw_pending >= pending_limit ? O2N_RAW_PENDING_LIMIT : O2N_RAW_REJECTIONS;
}

/* Recheck at both sample and staging time. Emergency slab fallback keeps
   its own policy, even when manual cold spill has reached its cap. */
static inline O2nRawReject o2n_card_raw_admission(const O2nZramCard *c, const O2nRawSpill *raw)
{
    O2nRawReject reason = o2n_card_raw_stage_reason(c, o2n_raw_stage_limit(raw));
    if (reason == O2N_RAW_REJECTIONS && raw->manual) {
        if (raw->sync_readers && __atomic_load_n(raw->sync_readers, __ATOMIC_ACQUIRE)) {
            return O2N_RAW_BLOCK_ROMFS;
        }
        if (c->raw_emergency && !o2n_card_raw_room_mode(c, true)) {
            return O2N_RAW_CARD;
        }
    }
    return reason;
}

static inline bool o2n_card_raw_stage_limit(const O2nZramCard *c, unsigned pending_limit)
{
    return o2n_card_raw_stage_reason(c, pending_limit) == O2N_RAW_REJECTIONS;
}

static inline bool o2n_card_raw_stage_ready(const O2nZramCard *c)
{
    return o2n_card_raw_stage_limit(c, o2n_raw_pending_limit(O2N_RAW_PASS_CHUNKS));
}

static inline void o2n_card_signal(const O2nZramCard *c, uint32_t *seq)
{
    if (!c || !seq) {
        return;
    }
    __atomic_add_fetch(seq, 1, __ATOMIC_RELEASE);
    if (c->signal) {
        c->signal(seq);
    }
}

static inline void o2n_card_result(O2nZramCard *c)
{
    if (!c) {
        return;
    }
    o2n_card_signal(c, &c->result_seq);
    o2n_card_signal(c, &c->work_seq);
}

bool o2n_zram_card_request(O2nZram *z, uint64_t addr);
typedef struct {
    uint32_t id, slot, bytes, crc;
    uint64_t queued_at;
    bool demand;
} O2nCardRead;
bool o2n_card_read_begin(O2nZram *z, O2nCardRead *r, uint32_t ahead);
/* True means a demand completed. Signal the result after releasing ownership. */
bool o2n_card_read_finish(O2nZram *z, const O2nCardRead *r, bool ok);

/* Multi-stream sequential SD read-ahead tracker. Detects sequential chunk IDs
   across up to 4 concurrent faulting threads and yields when another demand
   read is already pending or free RAM is below the fault reserve. */
typedef struct {
    uint32_t recent[4];
    uint8_t next;
} O2nCardAhead;

static inline uint32_t o2n_card_ahead_next(O2nCardAhead *s, uint32_t id, uint32_t count,
                                           bool demand_pending, uint64_t free_bytes)
{
    if (!s || !id) {
        return 0;
    }
    for (unsigned i = 0; i < 4; i++) {
        if (s->recent[i] && s->recent[i] + 1 == id) {
            s->recent[i] = id;
            if (id < count && !demand_pending && free_bytes >= (16ull << 20)) {
                return id + 1;
            }
            return 0;
        }
    }
    s->recent[s->next & 3u] = id;
    s->next++;
    return 0;
}
/* Reserve and gather a contiguous run under the physical owner. The writer
   computes writes[i].crc, performs I/O without the owner, then reacquires
   it to finish. Success requires a successful flush. Any failed command
   leaves the entire batch in RAM. */
bool o2n_zram_card_begin_mode(O2nZram *z, uint16_t now, bool urgent, unsigned limit,
                             bool reclaim);
static inline bool o2n_zram_card_begin(O2nZram *z, uint16_t now, bool urgent, unsigned limit)
{
    return o2n_zram_card_begin_mode(z, now, urgent, limit, false);
}
uint32_t o2n_zram_card_crc(const uint8_t *data, uint32_t bytes);
bool o2n_heap_card_begin_mode(O2nZramCard *c, uint32_t now, bool emergency);
static inline bool o2n_heap_card_begin(O2nZramCard *c, uint32_t now)
{
    return o2n_heap_card_begin_mode(c, now, false);
}
uint64_t o2n_heap_card_finish(O2nZramCard *c, bool durable);
void o2n_heap_card_retire(O2nZramCard *c, uint32_t rec);
const uint8_t *o2n_heap_card_fetch(O2nZramCard *c, uint32_t rec);
void o2n_heap_card_put(O2nZramCard *c, uint32_t rec);
bool o2n_card_read_next(O2nZram *z, O2nCardRead *r, uint32_t ahead, bool *heap_turn);
void o2n_heap_card_read_done(O2nZramCard *c, uint32_t id, bool ok);
void o2n_heap_card_clear(O2nZramCard *c, uint32_t rec);
bool o2n_lzram_card_wait(uint64_t idx);
uint64_t o2n_zram_card_finish(O2nZram *z, bool durable);

/* Switch adapters. */
bool o2n_zram_boot(void);
uint32_t o2n_zram_before_stats(uint64_t addr, uint64_t size, O2nPoolStats *stats, bool pool);
static inline uint32_t o2n_zram_before(uint64_t addr, uint64_t size)
{
    return o2n_zram_before_stats(addr, size, NULL, false);
}

static inline void o2n_zram_pool_request(uint32_t rc, uint32_t *want)
{
    if (o2n_commit_rc_waits(rc)) {
        __atomic_store_n(want, 1, __ATOMIC_RELEASE);
    }
}

/* A pool may cover several compressed chunks. Retry the whole pin after
   releasing the physical owner. Already restored chunks are no longer out.
   Never wait inside the fault handler or publish a partially restored pool. */
static inline uint32_t o2n_zram_prepare_pool(uint64_t addr, uint64_t size,
                                            uint32_t limit, void (*wait_retry)(uint32_t, uint64_t),
                                            uint32_t *retries, O2nPoolStats *stats)
{
    O2nPoolStats local = {0};
    if (!stats) {
        stats = &local;
    }
    stats->emergency = false;
    *retries = 0;
    uint32_t empty = 0, stalled = 0;
    uint64_t least = UINT64_MAX, most = 0;
    for (;;) {
        stats->cause = O2N_POOL_OWNER;
        uint32_t rc = o2n_zram_before_stats(addr, size, stats, true);
        if (!o2n_commit_rc_retry(rc) || *retries >= limit) {
            return rc;
        }
        uint64_t shortfall = 0;
        if (stats->cause == O2N_POOL_RESERVE) {
            /* Only completed empty supervisor passes count. A refused pass
               or a busy card reader is not evidence of exhaustion. */
            uint32_t now = __atomic_load_n(&g_o2n_commit.oom_empty, __ATOMIC_ACQUIRE);
            if (stats->need_bytes < least || stats->free_bytes > most) {
                least = stats->need_bytes;
                most = stats->free_bytes;
                empty = now;
                stalled = 0;
            }
            /* Allow at least one emergency attempt. Without an empty
               answer, use the legacy wait budget as the stall bound. */
            if (stats->emergency && (now - empty >= 10 || stalled >= O2N_COMMIT_OOM_TRIES)) {
                return rc;
            }
            ++stalled;
            shortfall = O2N_GB_FAULT_RESERVE + stats->need_bytes - stats->free_bytes;
        } else {
            least = UINT64_MAX;
            stalled = 0;
        }
        ++*retries;
        wait_retry(rc, shortfall);
        stats->emergency = stalled && (*retries >= limit - limit / 2 ||
            __atomic_load_n(&g_o2n_commit.oom_empty, __ATOMIC_ACQUIRE) != empty);
    }
}

uint32_t o2n_zram_materialize_pool(uint64_t addr, uint64_t size, O2nPoolStats *pool);
uint32_t o2n_zram_materialize_ex(uint64_t addr, uint64_t size, bool ipc_small);
uint32_t o2n_zram_materialize(uint64_t addr, uint64_t size);
uint16_t o2n_zram_seconds(void);
bool o2n_pause_try(void);
bool o2n_gate_threads_complete(void);

/* Lazy heap uses chunk indices. Physical zram uses guest addresses. */
#define O2N_LZRAM_MIN_HEAP_BYTES (64ULL << 20)

static inline bool o2n_lzram_heap_ready(uint64_t limit)
{
    return limit >= O2N_LZRAM_MIN_HEAP_BYTES;
}

uint64_t o2n_lzram_store_size(void);
void o2n_lzram_back_totals(uint64_t *n, uint64_t *ns);
void o2n_lzram_set_hot_backoff(bool on);
/* CPU pool chunks use ordinary heap compression only with an active
   alias view and zram_pools. Tagged texture copies require gpu_cold.
   Call after the GPU-held check, and revalidate any nonzero target. */
static inline bool o2n_lzram_chunk_eligible(bool heap, bool cpu_pools, bool gpu_cold,
                                             bool pool, uint64_t target)
{
    return target ? gpu_cold && pool : heap && (!pool || cpu_pools);
}

void o2n_lzram_configure(bool heap, bool gpu, bool pools, bool backoff, uint32_t store_mib);
bool o2n_lzram_requested(void);
bool o2n_lzram_sweep_pending(void);
/* Called only before losing peer coverage, without the physical owner. */
uint32_t o2n_lzram_drain(void);
void o2n_lzram_freeze(void);
void o2n_lzram_reserve(uint64_t base);
uint64_t o2n_lzram_publish(uint64_t addr, uint32_t rec, uint64_t target);
uint64_t o2n_reclaim_lazy_publish(uint64_t addr, uint32_t rec, uint64_t target);
uint64_t o2n_lzram_tick(uint64_t left, bool urgent, bool early, bool runway, bool topup,
                        unsigned attempts);
void o2n_lzram_log_status(bool final);
void o2n_lzram_forget(uint32_t rec);
uint32_t o2n_lzram_fault(uint64_t idx);
uint32_t o2n_lzram_resume(uint64_t idx);
#endif
