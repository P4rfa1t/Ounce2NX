/* RAM compression of the lazy heap. See o2n/zram.h. */

#include <switch.h>

#include <lz4.h>
#include <malloc.h>
#include <string.h>

#include "ledger_sources.h"
#include "o2n/boot.h"
#include "o2n/codec.h"
#include "o2n/commit_boot.h"
#include "o2n/gate.h"
#include "o2n/gfx.h"
#include "o2n/log.h"
#include "o2n/mem_wait.h"
#include "o2n/misalign.h"
#include "o2n/reclaim.h"
#include "o2n/reclaim_sched.h"
#include "o2n/zram.h"
#include "o2n/zram_pool.h"
#include "lzram_store.h"
#include "o2n/zheat.h"
#include "o2n/heapalias.h"
#include "o2n/lend.h"

#define PAGE 0x1000u
_Static_assert((O2N_LEND_ZRAM_MAX_MIB << 20) == O2N_ZRAM_CAP, "physical ZRAM arena size");

/* The physical arena is independent of the game's heap view. Share the
   helper and its budget with any heap transfers after the boot probes. */
uint64_t o2n_zram_lend(const O2nLendPlace *places, uint32_t count, uint32_t applet_mib)
{
    O2nZram *z = &g_o2n_zram;
    uint64_t base, bytes;
    uint64_t lent = o2n_lend_start(places, count, z->map && z->arena ? applet_mib : 0,
                                   &base, &bytes);
    o2n_zram_applet_setup(z, base, bytes);
    return lent;
}

static bool g_heap_requested, g_gpu_requested, g_pools_requested, g_attempted;
static uint64_t g_store_base, *g_pool_tags;

/* Fixed before reserving the hidden range. Only compressed pages are mapped. */
static uint64_t g_store_bytes = 32ull << 20;

uint64_t o2n_lzram_store_size(void)
{
    return g_store_bytes;
}

void o2n_lzram_configure(bool heap, bool gpu, bool pools, bool backoff, uint32_t store_mib)
{
    g_store_bytes = (store_mib == 64 ? 64ull : 32ull) << 20;
    g_heap_requested = heap;
    g_gpu_requested = gpu;
    g_pools_requested = pools;
    o2n_lzram_set_hot_backoff(backoff);
    g_o2n_zram.hot_backoff = backoff;
    if (heap || gpu) {
        O2N_INFO("ram_compression: heap=%u gpu_cold=%u, awaiting SetHeapSize", heap, gpu);
    }
}

/* Once a live peer can no longer be paused, no new record may be
   published. Existing records remain fully readable, including SD copies. */
static bool g_frozen;

void o2n_lzram_freeze(void)
{
    __atomic_store_n(&g_frozen, true, __ATOMIC_RELEASE);
}

bool o2n_lzram_requested(void)
{
    return (g_heap_requested || g_gpu_requested) && !__atomic_load_n(&g_frozen, __ATOMIC_ACQUIRE);
}

void o2n_lzram_reserve(uint64_t base)
{
    g_store_base = base;
}

/* A copy must save at least a quarter of its chunk (pages, with its 2-byte
   size). */
#define CAP(chunk) ((chunk) / 4 * 3 - 2)

static O2nLzStore g_store;
static struct {
    bool on;
    uint8_t *input;    /* private to the serialized fault decoder */
    uint64_t *skip;    /* one bit per chunk: not to be compressed this lap */
    uint64_t *was;     /* one bit per chunk: brought back before */
    uint64_t *refault_skip; /* skip originates from a restore, not a rejection */
    uint64_t *hot;     /* one bit per chunk: brought back twice, does not compress or could
                          not be taken; kept out for ZRAM_HOT_LAPS */
    /* zram_hot_backoff (o2n/zheat.h): per chunk its level and the lap it
       may go again (NULL when off); hot bits then end chunk by chunk. */
    bool backoff;
    uint8_t *heat;
    uint16_t *until;
    uint8_t *buf;      /* a decoded chunk (supervisor: the check before a give-back) */
    uint8_t *ibuf;     /* a decoded chunk (the exception entry: one thread at a time) */
    uint8_t *out;      /* a copy being made (supervisor) */
    uint16_t *tab;
    uint32_t *sample; /* previous lap's nonzero fingerprint for ordinary heap chunks */
    /* Counters. */
    uint32_t buffer_busy, buffer_held, buffer_fills, buffer_released, buffer_hits;
    uint64_t reviewed, review_saved, failed_restore, failed_store, failed_unmap;
    uint64_t now, made, back, small, unread, changed, full, failed, bad;
    uint64_t saved, back_ns_max, back_ns_total, again, laps, touched, seen_far;
    /* Candidate exclusions and accepted GPU pool chunks. */
    uint64_t named, held, pool_ok;
    /* Refusals for SVCs in flight since the last status line: with the list
       unreadable (and why), and named, with the widest naming among them. */
    uint64_t named_now, unread_now, wide_at, wide_size;
    uint32_t unread_why;
    O2nGateNamer wide;
    /* Restores per second (exception entry), and the hold they cause. */
    u64 win_t, hold_until, hold_ns;
    uint32_t win_n, rate_max, holds;
} g_z;

/* Kept out of compression for this many laps once brought back twice. */
#define ZRAM_HOT_LAPS 8
/* More restores than this in one second hold compression back, first for
   ZRAM_HOLD_MIN_NS, twice as long each time it happens again within a
   hold, up to ZRAM_HOLD_MAX_NS. */
#define ZRAM_RATE_MAX 100u
#define ZRAM_HOLD_MIN_NS (2000ull * 1000000ull)
#define ZRAM_HOLD_MAX_NS (60000ull * 1000000ull)

/* The last chunks brought back, for the crash report: a thread that read a
   page of one between its map and its fill read zeros (o2n/zram.h). Written
   and read in the exception entry only, one thread at a time. */
#define RECENT 16
typedef struct {
    uint64_t chunk, t0, t1, tid;
} ZRecent;
static ZRecent g_recent[RECENT];
static uint32_t g_nrecent;

/* Counts another thread's fault on a chunk that came back a moment before:
   it touched the chunk while the memory was away or coming back, waited for
   the entry and found the chunk mapped (a repeat, o2n/commit.h). A touch a
   little later would have met a page mapped and not yet filled. Read from
   the last repeated fault's address, in the exception entry only: some are
   missed, and a later fault on a hole in one of the last four chunks counts
   too, so the figure is rough. */
static void touched_check(void)
{
    const O2nCommit *c = &g_o2n_commit;
    uint64_t far = c->repeat_far;
    if (far == g_z.seen_far) {
        return;
    }
    g_z.seen_far = far;
    for (uint32_t k = 0; k < 4 && k < g_nrecent; k++) {
        if (g_recent[(g_nrecent - 1 - k) % RECENT].chunk == (far & ~((1ull << c->shift) - 1))) {
            g_z.touched++;
            return;
        }
    }
}

uint64_t g_o2n_zstack_top; /* the exception entry's stack for o2n_lzram_fault */

static uint8_t *store_at(uint32_t rec)
{
    return (uint8_t *)(uintptr_t)(g_store.store + (uint64_t)(rec - 1) * PAGE);
}

static uint32_t rec_pages(uint32_t rec)
{
    const uint8_t *b = store_at(rec);
    return ((uint32_t)b[0] + ((uint32_t)b[1] << 8) + 2 + PAGE - 1) / PAGE;
}

static void store_free(uint32_t rec, bool rollback)
{
    O2nZramCard *card = g_o2n_zram.card;
    if (card && __atomic_load_n(&card->heap.age, __ATOMIC_ACQUIRE)) {
        o2n_heap_card_retire(card, rec);
    }
    if (!o2n_heap_card_record(rec)) {
        o2n_lzstore_free(&g_store, rec, rollback);
    }
}

static uint64_t heap_card_release(uint32_t rec)
{
    uint64_t bytes = o2n_lzstore_free(&g_store, rec, false);
    if (bytes) {
        o2n_commit_oom_freed(&g_o2n_commit);
    }
    return bytes;
}

static void heap_record_free(uint64_t idx, uint32_t rec)
{
    O2nZramCard *card = g_o2n_zram.card;
    if (card && __atomic_load_n(&card->heap.age, __ATOMIC_ACQUIRE)) {
        card->heap.age[idx] = 0;
    }
    store_free(rec, false);
}

static void skip_set(uint64_t idx)
{
    __atomic_fetch_and(&g_z.refault_skip[idx / 64], ~(1ull << (idx % 64)), __ATOMIC_RELAXED);
    __atomic_fetch_or(&g_z.skip[idx / 64], 1ull << (idx % 64), __ATOMIC_RELAXED);
}

static void skip_refault(uint64_t idx)
{
    uint64_t bit = 1ull << (idx % 64);
    __atomic_fetch_or(&g_z.refault_skip[idx / 64], bit, __ATOMIC_RELAXED);
    __atomic_fetch_or(&g_z.skip[idx / 64], bit, __ATOMIC_RELAXED);
}

/* A wall-clock guard can expire or admit an emergency victim before the
   next discovery lap. Preserve skips from failed compression, named SVCs
   and other exclusions. Only the supervisor calls this on a resident chunk. */
void o2n_lzram_clear_refault_skip(uint64_t idx)
{
    uint64_t bit = 1ull << (idx % 64);
    if (g_z.refault_skip &&
        (__atomic_fetch_and(&g_z.refault_skip[idx / 64], ~bit, __ATOMIC_ACQ_REL) & bit)) {
        __atomic_fetch_and(&g_z.hot[idx / 64], ~bit, __ATOMIC_RELAXED);
        __atomic_fetch_and(&g_z.skip[idx / 64], ~bit, __ATOMIC_RELAXED);
    }
}

/* Does not compress, not plain memory, or could not be taken: out for
   ZRAM_HOT_LAPS laps, not one. Laps come every few seconds when memory is
   short (o2n/zlap.h), and each would try these again for nothing. */
static void keep_out(uint64_t idx)
{
    if (g_z.heat) {
        uint16_t now = (uint16_t)__atomic_load_n(&g_z.laps, __ATOMIC_RELAXED);
        uint16_t end = (uint16_t)(now + ZRAM_HOT_LAPS);
        uint16_t u = __atomic_load_n(&g_z.until[idx], __ATOMIC_RELAXED);
        /* An end lap further ahead than the longest time out is one written
           more than 32768 laps ago, read across the wrap: ended. */
        if (!o2n_zheat_out(u, now) || (uint16_t)(u - now) > o2n_zheat_laps(O2N_ZHEAT_MAX) ||
            o2n_zheat_out(end, u)) {
            __atomic_store_n(&g_z.until[idx], end, __ATOMIC_RELAXED);
        }
    }
    __atomic_fetch_or(&g_z.hot[idx / 64], 1ull << (idx % 64), __ATOMIC_RELEASE);
    skip_set(idx);
}

/* Brought back again: hot, for ZRAM_HOT_LAPS
   laps, or with the backoff for its level's laps (o2n/zheat.h). Exception
   entry (one thread at a time) or the supervisor. */
static void hot_again(uint64_t idx)
{
    if (g_z.heat) {
        uint16_t now = (uint16_t)__atomic_load_n(&g_z.laps, __ATOMIC_RELAXED);
        uint8_t l = g_z.heat[idx];
        uint16_t u = __atomic_load_n(&g_z.until[idx], __ATOMIC_RELAXED);
        o2n_zheat_back(&l, &u, now);
        g_z.heat[idx] = l;
        __atomic_store_n(&g_z.until[idx], u, __ATOMIC_RELAXED);
    }
    __atomic_fetch_or(&g_z.hot[idx / 64], 1ull << (idx % 64), __ATOMIC_RELEASE);
}

/* A restore at tick now: counted in its second; past ZRAM_RATE_MAX in one
   second, compression holds (o2n_lzram_may_give). Exception entry only. */
static void rate_note(u64 now)
{
    if (armTicksToNs(now - g_z.win_t) >= 1000000000ull) {
        g_z.win_t = now;
        g_z.win_n = 0;
    }
    if (++g_z.win_n > g_z.rate_max) {
        g_z.rate_max = g_z.win_n;
    }
    if (g_z.win_n == ZRAM_RATE_MAX + 1) {
        u64 hold = __atomic_load_n(&g_z.hold_until, __ATOMIC_RELAXED) > now
                       ? g_z.hold_ns * 2
                       : ZRAM_HOLD_MIN_NS;
        g_z.hold_ns = hold < ZRAM_HOLD_MAX_NS ? hold : ZRAM_HOLD_MAX_NS;
        __atomic_store_n(&g_z.hold_until, now + armNsToTicks(g_z.hold_ns), __ATOMIC_RELEASE);
        g_z.holds++;
    }
}

bool o2n_lzram_may_give(bool urgent)
{
    return urgent || armGetSystemTick() >= __atomic_load_n(&g_z.hold_until, __ATOMIC_ACQUIRE);
}

/* A chunk is back (shown, or mapped and filled): its copy is freed and the
   restore counted. */
static void back_done(uint64_t idx, uint32_t r, uint64_t chunk, u64 t0, u64 t1)
{
    O2nCommit *c = &g_o2n_commit;
    if (o2n_heap_card_record(r)) {
        __atomic_add_fetch(&g_o2n_zram.card->heap.restored, 1, __ATOMIC_RELAXED);
    } else if (g_pool_tags && !o2n_ztail_record(r) && g_pool_tags[r - 1]) {
        o2n_nvn_gpu_cold_back(g_pool_tags[r - 1], 1ull << c->shift,
                              rec_pages(r) * PAGE, armTicksToNs(armGetSystemTick() - t0));
        g_pool_tags[r - 1] = 0;
    }
    heap_record_free(idx, r);
    skip_refault(idx);
    __atomic_sub_fetch(&g_z.now, 1, __ATOMIC_RELAXED);
    g_z.back++;
    if (__atomic_load_n(&g_z.was[idx / 64], __ATOMIC_RELAXED) & (1ull << (idx % 64))) {
        g_z.again++;
        hot_again(idx);
    } else if (g_z.heat && g_z.sample) {
        /* A first restore just before the lap boundary used to lose its
           skip bit immediately. Keep it out through the next full lap. */
        uint16_t lap = (uint16_t)__atomic_load_n(&g_z.laps, __ATOMIC_RELAXED);
        __atomic_store_n(&g_z.until[idx], (uint16_t)(lap + 2), __ATOMIC_RELAXED);
        __atomic_fetch_or(&g_z.hot[idx / 64], 1ull << (idx % 64), __ATOMIC_RELEASE);
    }
    __atomic_fetch_or(&g_z.was[idx / 64], 1ull << (idx % 64), __ATOMIC_RELAXED);
    o2n_commit_restored(c, idx);
    u64 t2 = armGetSystemTick(), tid = 0;
    rate_note(t2);
    svcGetThreadId(&tid, CUR_THREAD_HANDLE);
    g_recent[g_nrecent++ % RECENT] = (ZRecent){chunk, t1, t2, tid};
    uint64_t ns = armTicksToNs(t2 - t0);
    g_z.back_ns_total += ns;
    if (ns > g_z.back_ns_max) {
        g_z.back_ns_max = ns;
    }
}

/* The heap as code-memory aliases (o2n/heapalias.h): the chunk's memory B
   is mapped, the copy decoded straight into it, and only then is it shown
   at the game's address, whole. A thread that touches the chunk meanwhile
   faults and waits for this one to leave the exception entry: it never
   sees the chunk half filled. Return failures to the unpinned retry
   loop so peers resume before waiting for memory. */
static uint32_t fault_alias(uint64_t idx, uint32_t r, uint64_t chunk, uint64_t size,
                            const uint8_t *b, u64 t0)
{
    O2nCommit *c = &g_o2n_commit;
    uint64_t at = o2n_heap_b(chunk);
    uint32_t rc = o2n_commit_svc_map(at, size);
    if (rc) {
        if (o2n_heap_card_record(r)) {
            o2n_heap_card_put(g_o2n_zram.card, r);
        }
        __atomic_store_n(&c->zrec[idx], r, __ATOMIC_RELEASE);
        g_z.failed_restore++;
        g_z.failed++;
        return rc; /* the crash path; the copy stays */
    }
    u64 t1 = armGetSystemTick();
    if (o2n_lz4_decompress(b + 2, (size_t)b[0] | (size_t)b[1] << 8, (uint8_t *)(uintptr_t)at,
                           size) != (long)size) {
        o2n_commit_svc_unmap(at, size);
        if (o2n_heap_card_record(r)) {
            o2n_heap_card_put(g_o2n_zram.card, r);
        }
        __atomic_store_n(&c->zrec[idx], r, __ATOMIC_RELEASE);
        g_z.bad++;
        return 0xdead;
    }
    rc = o2n_heap_show(chunk, size);
    if (rc) {
        o2n_commit_svc_unmap(at, size);
        if (o2n_heap_card_record(r)) {
            o2n_heap_card_put(g_o2n_zram.card, r);
        }
        __atomic_store_n(&c->zrec[idx], r, __ATOMIC_RELEASE);
        g_z.failed_restore++;
        g_z.failed++;
        return rc;
    }
    back_done(idx, r, chunk, t0, t1);
    return 0;
}

_Static_assert(O2N_RESTORE_SLOTS * 65536u <= ZRAM_RESERVE_PAGES * PAGE,
               "direct restore buffer must fit in the unused tail");

/* No waiting in a fault. Restore slots are outside the compressed store.
   A lost race falls through
   to the existing aside retry with the compressed record still intact. */
static bool restore_buffer(bool fill, uint64_t size)
{
    if (!g_z.heat || !g_z.sample || o2n_heap_alias_on() ||
        __atomic_exchange_n(&g_z.buffer_busy, 1, __ATOMIC_ACQUIRE)) {
        return false;
    }
    unsigned held = __atomic_load_n(&g_z.buffer_held, __ATOMIC_RELAXED);
    bool ok = false;
    uint64_t top = g_store.store + g_store_bytes;
    if (fill && held < O2N_RESTORE_SLOTS &&
        !o2n_commit_svc_map(top - (held + 1) * size, size)) {
        held++;
        g_z.buffer_fills++;
        ok = true;
    } else if (!fill && held && !o2n_commit_svc_unmap(top - held * size, size)) {
        held--;
        __atomic_add_fetch(&g_z.buffer_released, 1, __ATOMIC_RELAXED);
        ok = true;
    }
    __atomic_store_n(&g_z.buffer_held, held, __ATOMIC_RELEASE);
    __atomic_store_n(&g_z.buffer_busy, 0, __ATOMIC_RELEASE);
    return ok;
}

/* Reserve the record briefly so a concurrent drop cannot recycle its slot
   between observing the record and submitting the read. */
bool o2n_lzram_card_wait(uint64_t idx)
{
    O2nCommit *c = &g_o2n_commit;
    uint32_t rec = o2n_commit_zrec(c, idx);
    if (!o2n_heap_card_record(rec) ||
        !__atomic_compare_exchange_n(&c->zrec[idx], &rec, O2N_ZREC_BUSY, false,
                                     __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        return false;
    }
    bool wait = !o2n_heap_card_fetch(g_o2n_zram.card, rec);
    if (!wait) {
        o2n_heap_card_put(g_o2n_zram.card, rec);
    }
    __atomic_store_n(&c->zrec[idx], rec, __ATOMIC_RELEASE);
    return wait;
}

uint32_t o2n_lzram_fault(uint64_t idx)
{
    O2nCommit *c = &g_o2n_commit;
    touched_check();
    uint32_t r = __atomic_load_n(&c->zrec[idx], __ATOMIC_ACQUIRE);
    if (!r || r == O2N_ZREC_BUSY) {
        return r ? 1 : 0;
    }
    if (!__atomic_compare_exchange_n(&c->zrec[idx], &r, O2N_ZREC_BUSY, false, __ATOMIC_ACQ_REL,
                                     __ATOMIC_ACQUIRE)) {
        return r ? 1 : 0;
    }
    u64 t0 = armGetSystemTick();
    uint64_t size = 1ull << c->shift, chunk = c->base + (idx << c->shift);
    if (r == O2N_ZREC_PROBE) {
        /* Reserved record value. Never decode it as a store page. */
        uint32_t rc = o2n_heap_reshow(chunk, size);
        if (rc) {
            __atomic_store_n(&c->zrec[idx], r, __ATOMIC_RELEASE);
            return rc;
        }
        skip_refault(idx);
        if (__atomic_load_n(&g_z.was[idx / 64], __ATOMIC_RELAXED) & (1ull << (idx % 64))) {
            /* warm again: left alone for ZRAM_HOT_LAPS (or its backoff) */
            hot_again(idx);
        }
        __atomic_fetch_or(&g_z.was[idx / 64], 1ull << (idx % 64), __ATOMIC_RELAXED);
        o2n_commit_restored(c, idx);
        return 0;
    }
    const uint8_t *b;
    if (o2n_heap_card_record(r)) {
        O2nZramCard *card = g_o2n_zram.card;
        b = o2n_heap_card_fetch(card, r);
        if (!b) {
            __atomic_store_n(&c->zrec[idx], r, __ATOMIC_RELEASE);
            /* The pinned helper retries 1. The unpinned caller translates
               it to the bounded wait result, just as for a BUSY record. */
            return 1;
        }
        uint32_t bytes = 2u + b[0] + ((uint32_t)b[1] << 8);
        if (bytes != card->heap.bytes[r - O2N_HEAP_CARD_BASE]) {
            o2n_heap_card_clear(card, r);
            __atomic_store_n(&c->zrec[idx], r, __ATOMIC_RELEASE);
            g_z.bad++;
            return 0xdead;
        }
    } else {
        b = o2n_lzstore_read(&g_store, r, g_z.input, CAP(size) + 2, NULL);
        if (!b) {
            __atomic_store_n(&c->zrec[idx], r, __ATOMIC_RELEASE);
            g_z.bad++;
            return 0xdead;
        }
    }
    if (o2n_heap_inside(chunk, size)) {
        return fault_alias(idx, r, chunk, size, b, t0);
    }
    if (o2n_lz4_decompress(b + 2, (size_t)b[0] | (size_t)b[1] << 8, g_z.ibuf, size) != (long)size) {
        if (o2n_heap_card_record(r)) {
            o2n_heap_card_clear(g_o2n_zram.card, r);
        }
        __atomic_store_n(&c->zrec[idx], r, __ATOMIC_RELEASE);
        g_z.bad++;
        return 0xdead;
    }
    /* Peers are stopped by the unpin path. Map the whole chunk or
       leave the record intact and retry after releasing the pause. */
    u64 t1 = armGetSystemTick();
    uint32_t rc = o2n_heap_map(chunk, size);
    if (rc && o2n_restore_take(__atomic_load_n(&g_z.buffer_held, __ATOMIC_ACQUIRE), rc) &&
        restore_buffer(false, size)) {
        rc = o2n_heap_map(chunk, size);
        if (!rc) {
            __atomic_add_fetch(&g_z.buffer_hits, 1, __ATOMIC_RELAXED);
        }
    }
    if (rc) {
        if (o2n_heap_card_record(r)) {
            o2n_heap_card_put(g_o2n_zram.card, r);
        }
        __atomic_store_n(&c->zrec[idx], r, __ATOMIC_RELEASE);
        g_z.failed_restore++;
        g_z.failed++;
        return rc;
    }
    volatile uint64_t *dst = (volatile uint64_t *)(uintptr_t)chunk;
    const uint64_t *src = (const uint64_t *)g_z.ibuf;
    for (size_t i = 0; i < size / sizeof(*dst); i++) {
        dst[i] = src[i];
    }
    back_done(idx, r, chunk, t0, t1);
    return 0;
}

/* Before o2n_commit_range hands the chunk on: touched, so that the exception
   entry brings it back; waits while it is busy (up to about 2 s). */
static uint32_t zin(uint64_t addr)
{
    O2nCommit *c = &g_o2n_commit;
    uint64_t idx = (addr - c->base) >> c->shift;
    for (uint32_t t = 0; t < 20000; t++) {
        uint32_t r = __atomic_load_n(&c->zrec[idx], __ATOMIC_ACQUIRE);
        if (!r) {
            return 0;
        }
        if (r == O2N_ZREC_BUSY) {
            svcSleepThread(100000);
        } else {
            (void)*(volatile uint8_t *)(uintptr_t)addr;
        }
    }
    return O2N_COMMIT_RC_LIMIT;
}

/* o2n_commit_drop and release: the chunk's content is not needed. */
static void zdrop(uint64_t idx)
{
    O2nCommit *c = &g_o2n_commit;
    for (;;) {
        uint32_t r = __atomic_load_n(&c->zrec[idx], __ATOMIC_ACQUIRE);
        if (!r) {
            return;
        }
        if (r == O2N_ZREC_PROBE &&
            __atomic_compare_exchange_n(&c->zrec[idx], &r, 0, false, __ATOMIC_ACQ_REL,
                                        __ATOMIC_ACQUIRE)) {
            return; /* nothing stored; the caller unmaps its memory */
        }
        if (r != O2N_ZREC_BUSY && r != O2N_ZREC_PROBE &&
            __atomic_compare_exchange_n(&c->zrec[idx], &r, O2N_ZREC_BUSY, false, __ATOMIC_ACQ_REL,
                                        __ATOMIC_ACQUIRE)) {
            if (!o2n_heap_card_record(r) && g_pool_tags && !o2n_ztail_record(r) && g_pool_tags[r - 1]) {
                o2n_nvn_gpu_cold_back(g_pool_tags[r - 1], 1ull << c->shift, rec_pages(r) * PAGE,
                                      UINT64_MAX);
                g_pool_tags[r - 1] = 0;
            }
            heap_record_free(idx, r);
            __atomic_sub_fetch(&g_z.now, 1, __ATOMIC_RELAXED);
            __atomic_store_n(&c->zrec[idx], 0, __ATOMIC_RELEASE);
            return;
        }
        svcSleepThread(100000);
    }
}

void o2n_lzram_back_totals(uint64_t *n, uint64_t *ns)
{
    *n = __atomic_load_n(&g_z.back, __ATOMIC_RELAXED);
    *ns = __atomic_load_n(&g_z.back_ns_total, __ATOMIC_RELAXED);
}

bool o2n_lzram_sweep_pending(void)
{
    return g_store.sweep || __atomic_load_n(&g_store.pending, __ATOMIC_ACQUIRE);
}

bool o2n_lzram_on(void)
{
    return g_z.on;
}

void o2n_lzram_set_hot_backoff(bool on)
{
    g_z.backoff = on;
}

bool o2n_lzram_hot_backoff(void)
{
    return g_z.heat != NULL;
}

bool o2n_lzram_candidate(uint64_t idx)
{
    return !o2n_lend_pinned(g_o2n_commit.base + (idx << g_o2n_commit.shift), 1) &&
           !__atomic_load_n(&g_o2n_commit.zrec[idx], __ATOMIC_ACQUIRE) &&
           !((__atomic_load_n(&g_z.skip[idx / 64], __ATOMIC_RELAXED) >> (idx % 64)) & 1);
}

static uint32_t pack(uint64_t idx, bool share);

static bool read_plain_chunk(uint64_t addr, uint64_t size)
{
    bool boosted = o2n_reclaim_read_begin();
    bool ok = o2n_reclaim_ops()->plain(addr, size) &&
              !o2n_safe_copy(g_z.buf, (const void *)(uintptr_t)addr, size);
    o2n_reclaim_read_end(boosted);
    return ok;
}

uint32_t o2n_lzram_prepare(uint64_t addr)
{
    O2nCommit *c = &g_o2n_commit;
    uint64_t size = 1ull << c->shift;
    /* Only plain memory, read through the safe copy: a chunk can be the
       source of the game's MapMemory (thread stacks) or an IPC buffer, both
       NotMapped. A plain read of one faults again and again in the
       exception entry, which holds the user exception slot, and the game
       freezes. */
    if (!read_plain_chunk(addr, size)) {
        keep_out((addr - c->base) >> c->shift);
        g_z.unread++;
        return 0;
    }
    return pack((addr - c->base) >> c->shift, true);
}

/* g_z.buf (chunk idx) compressed into the store: its word, or 0. */
static uint32_t pack(uint64_t idx, bool share)
{
    uint64_t size = 1ull << g_o2n_commit.shift;
    /* Supervisor-only state. The game-thread decoder accepts raw LZ4. */
    size_t n = LZ4_compress_fast_extState(g_z.tab, (const char *)g_z.buf,
                                          (char *)g_z.out + 2, size, CAP(size), 2);
    if (!n) {
        keep_out(idx);
        g_z.small++;
        return 0;
    }
    g_z.out[0] = (uint8_t)n;
    g_z.out[1] = (uint8_t)(n >> 8);
    bool failed;
    uint32_t rec = o2n_lzstore_put(&g_store, g_z.out, (uint32_t)n + 2, share, &failed);
    if (failed) {
        g_z.failed_store++;
        g_z.failed++;
    } else if (!rec) {
        g_z.full++;
    }
    return rec;
}

typedef struct {
    uint64_t lo, hi;
    bool hit;
    bool gate;          /* reporting SVCs in flight (not the pools) */
    uint64_t at, size;  /* the widest range that named it */
    O2nGateNamer who;
} Named;

static void named_fn(void *ctx, uint64_t addr, uint64_t size)
{
    Named *n = ctx;
    if (size && addr < n->hi && n->lo < addr + size) {
        n->hit = true;
        if (n->gate && size >= n->size) {
            n->at = addr;
            n->size = size;
            o2n_gate_inflight_namer(&n->who);
        }
    }
}

static bool chunk_available(const O2nCommit *c, uint64_t addr, uint64_t size, uint64_t idx)
{
    return !__atomic_load_n(&g_frozen, __ATOMIC_ACQUIRE) &&
           o2n_commit_mapped(c, addr) && o2n_commit_inside(c, addr + size - 1) &&
           !o2n_commit_cutting(c, idx) && !o2n_commit_has_holes(c, addr) &&
           !o2n_commit_block_held(c, idx) && !o2n_lend_pinned(addr, size) &&
           !o2n_misalign_in(addr, size);
}

static bool pool_eligible(uint64_t addr, uint64_t size, bool pool, uint64_t target)
{
    /* The boot self-test also uses a non-pool chunk with only GPU cold
       compression requested. */
    return ((!pool && !target) ||
            o2n_lzram_chunk_eligible(g_heap_requested, g_pools_requested && o2n_heap_alias_on(),
                                     g_gpu_requested, pool, target)) &&
           (!target || target == o2n_nvn_gpu_cold_target(addr, size));
}

/* Recheck under BUSY. A drop checks the record after clearing the mapped
   bit. The gate publishes SVC ranges before committing their arguments,
   and new arguments that name this chunk wait on its record. */
static bool may_take(uint64_t addr, uint64_t size, uint64_t idx, const O2nReclaimOps *ops,
                     uint64_t target)
{
    if (!chunk_available(&g_o2n_commit, addr, size, idx)) {
        return false;
    }
    Named n = {addr, addr + size, false, true, 0, 0, {0, 0, 0}};
    /* The list could not be read: about every thread, often for a moment
       (no slot, an IPC message), so the chunk stays a candidate. */
    if (!o2n_gate_inflight(named_fn, &n)) {
        g_z.named++;
        g_z.unread_now++;
        g_z.unread_why |= o2n_gate_inflight_why();
        return false;
    }
    /* Named by one: out until the next lap, like a chunk that came back
       (o2n/zlap.h). */
    if (n.hit) {
        skip_set(idx);
        g_z.named++;
        g_z.named_now++;
        if (n.size >= g_z.wide_size) {
            g_z.wide_at = n.at;
            g_z.wide_size = n.size;
            g_z.wide = n.who;
        }
        return false;
    }
    bool pool;
    if (o2n_nvn_gpu_held(addr, size, &pool) || !ops->plain(addr, size)) {
        keep_out(idx);
        g_z.held++;
        return false;
    }
    g_z.pool_ok += pool;
    return pool_eligible(addr, size, pool, target);
}

bool o2n_lzram_in_store(uint64_t addr, uint64_t size)
{
    return g_store.store && addr < g_store.store + g_store_bytes && addr + size > g_store.store;
}

void o2n_lzram_forget(uint32_t rec)
{
    if (rec) {
        store_free(rec, true);
    }
}

static bool claim_chunk(O2nCommit *c, uint64_t addr, uint64_t size, uint64_t idx,
                        uint32_t rec, uint64_t target)
{
    if (!rec) {
        return false;
    }
    uint32_t *records = __atomic_load_n(&c->zrec, __ATOMIC_ACQUIRE);
    uint32_t zero = 0;
    if (!records || addr < c->base || ((addr - c->base) & (size - 1)) ||
        idx >= (c->cap >> c->shift) || size > UINT64_MAX - addr ||
        (target && o2n_ztail_record(rec)) || !chunk_available(c, addr, size, idx) ||
        !__atomic_compare_exchange_n(&records[idx], &zero, O2N_ZREC_BUSY, false,
                                     __ATOMIC_SEQ_CST, __ATOMIC_ACQUIRE)) {
        store_free(rec, true);
        return false;
    }
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    return true;
}

static bool copy_right(uint32_t rec, uint64_t at, uint64_t size, uint32_t *charged)
{
    const uint8_t *b = o2n_lzstore_read(&g_store, rec, g_z.out, CAP(size) + 2, charged);
    return b && o2n_lz4_decompress(b + 2, (size_t)b[0] | (size_t)b[1] << 8,
                                   g_z.buf, size) == (long)size &&
           memcmp(g_z.buf, (const void *)(uintptr_t)at, size) == 0;
}

static uint64_t publish_chunk(O2nCommit *c, uint64_t idx, uint64_t size, uint32_t rec,
                              uint64_t target, uint32_t charged)
{
    if (target) {
        g_pool_tags[rec - 1] = target;
        o2n_nvn_gpu_cold_saved(target, size, charged);
    }
    __atomic_add_fetch(&g_z.now, 1, __ATOMIC_RELAXED);
    __atomic_store_n(&c->zrec[idx], rec, __ATOMIC_RELEASE);
    g_z.made++;
    uint64_t saved = size - charged;
    g_z.saved += saved;
    return saved;
}

static void reexpose_alias(uint64_t addr, uint64_t size, const O2nReclaimOps *ops)
{
    uint32_t rc = o2n_heap_reshow(addr, size);
    /* The piecewise map may leave missing or locked backing alone. */
    if (!rc && !ops->plain(addr, size)) {
        rc = O2N_HEAP_RC_REFUSED;
    }
    if (rc) {
        g_z.failed++;
        o2n_lzram_freeze();
        O2N_ERR("RAM compression: re-exposing alias 0x%lx+0x%lx failed: 0x%x",
                (unsigned long)addr, (unsigned long)size, rc);
        o2n_gate_stop_what(O2N_STOP_MEMORY, rc, addr, 0, "ZRAM alias rollback failed");
    }
}

static uint64_t commit_live(uint64_t addr, uint32_t rec, const O2nReclaimOps *ops,
                            uint64_t target)
{
    O2nCommit *c = &g_o2n_commit;
    uint64_t size = 1ull << c->shift, idx = (addr - c->base) >> c->shift;
    if (!claim_chunk(c, addr, size, idx, rec, target)) {
        return 0;
    }
    if (!may_take(addr, size, idx, ops, target)) {
        goto discard;
    }

    uint32_t rc;
    uint64_t backing = o2n_heap_take(addr, size, &rc);
    if (!backing) {
        /* The take can fail after unmapping all or part of G. */
        if (!ops->plain(addr, size)) {
            reexpose_alias(addr, size, ops);
        }
        if (!g_z.failed_unmap) {
            O2N_INFO("RAM compression: taking alias 0x%lx failed: 0x%x",
                     (unsigned long)addr, rc);
        }
        g_z.failed_unmap++;
        g_z.failed++;
        keep_out(idx);
        goto discard;
    }

    /* G is unmapped and faults wait on BUSY. B still holds the live bytes. */
    uint32_t charged;
    bool pool;
    if (!copy_right(rec, backing, size, &charged)) {
        skip_set(idx);
        g_z.changed++;
    } else if (chunk_available(c, addr, size, idx) && !o2n_nvn_gpu_held(addr, size, &pool) &&
               pool_eligible(addr, size, pool, target)) {
        rc = o2n_commit_svc_unmap(backing, size);
        if (!rc) {
            return publish_chunk(c, idx, size, rec, target, charged);
        }
        if (!g_z.failed_unmap) {
            O2N_INFO("RAM compression: unmapping alias backing 0x%lx failed: 0x%x",
                     (unsigned long)backing, rc);
        }
        g_z.failed_unmap++;
        g_z.failed++;
    }
    reexpose_alias(addr, size, ops);

discard:
    __atomic_store_n(&c->zrec[idx], 0, __ATOMIC_RELEASE);
    store_free(rec, true);
    return 0;
}

static uint64_t commit_paused(uint64_t addr, uint32_t rec, const O2nReclaimOps *ops,
                              uint64_t target)
{
    O2nCommit *c = &g_o2n_commit;
    uint64_t size = 1ull << c->shift, idx = (addr - c->base) >> c->shift;
    if (!claim_chunk(c, addr, size, idx, rec, target)) {
        return 0;
    }
    if (!may_take(addr, size, idx, ops, target) || ops->protect(addr, size, false)) {
        goto discard;
    }
    uint32_t charged;
    if (!copy_right(rec, addr, size, &charged)) {
        skip_set(idx);
        g_z.changed++;
    } else if (chunk_available(c, addr, size, idx)) {
        if (!ops->unmap(addr, size)) {
            return publish_chunk(c, idx, size, rec, target, charged);
        }
        g_z.failed_unmap++;
        g_z.failed++;
    }
    /* protect reports a failed rollback and requests a fatal stop. */
    if (ops->protect(addr, size, true)) {
        g_z.failed++;
        o2n_lzram_freeze();
    }

discard:
    __atomic_store_n(&c->zrec[idx], 0, __ATOMIC_RELEASE);
    store_free(rec, true);
    return 0;
}

void o2n_lzram_log_recent(uint64_t now)
{
    if (g_z.on) {
        touched_check();
    }
    for (uint32_t k = 0; g_z.on && k < 8 && k < g_nrecent; k++) {
        const ZRecent *e = &g_recent[(g_nrecent - 1 - k) % RECENT];
        O2N_ERR("RAM compression: chunk 0x%lx came back on thread %lu, its pages mapped and "
                "filled from %lu us to %lu us before the crash",
                (unsigned long)e->chunk, (unsigned long)e->tid,
                (unsigned long)(armTicksToNs(now - e->t0) / 1000),
                (unsigned long)(armTicksToNs(now - e->t1) / 1000));
    }
}

void o2n_lzram_lap(bool waiting)
{
    O2nCommit *c = &g_o2n_commit;
    __atomic_add_fetch(&g_z.laps, 1, __ATOMIC_RELAXED);
    size_t words = o2n_commit_bitmap_words(c->cap, c->shift);
    if (g_z.heat) {
        /* Each hot chunk goes again at its own lap; bits set meanwhile by
           the exception entry stay (only the ended ones are cleared). With a
           game thread waiting for memory, no chunk stays out more than
           ZRAM_HOT_LAPS laps from this one (as without the backoff). */
        uint16_t now = (uint16_t)g_z.laps;
        for (size_t k = 0; k < words; k++) {
            uint64_t w = __atomic_load_n(&g_z.hot[k], __ATOMIC_ACQUIRE), end = 0;
            while (w) {
                uint32_t b = (uint32_t)__builtin_ctzll(w);
                w &= w - 1;
                uint16_t u = __atomic_load_n(&g_z.until[k * 64 + b], __ATOMIC_RELAXED);
                if (!o2n_zheat_out(u, now) ||
                    (uint16_t)(u - now) > o2n_zheat_laps(O2N_ZHEAT_MAX) ||
                    (waiting && (uint16_t)(u - now) > ZRAM_HOT_LAPS)) {
                    end |= 1ull << b;
                }
            }
            if (end) {
                __atomic_fetch_and(&g_z.hot[k], ~end, __ATOMIC_ACQ_REL);
                /* The exception entry may have given one of them a new time
                   out between the read above and the clear: set it again. */
                uint64_t back = 0;
                for (uint64_t e = end; e;) {
                    uint32_t b = (uint32_t)__builtin_ctzll(e);
                    e &= e - 1;
                    uint16_t u = __atomic_load_n(&g_z.until[k * 64 + b], __ATOMIC_RELAXED);
                    if (o2n_zheat_out(u, now) &&
                        (uint16_t)(u - now) <= (waiting ? ZRAM_HOT_LAPS
                                                        : o2n_zheat_laps(O2N_ZHEAT_MAX))) {
                        back |= 1ull << b;
                    }
                }
                if (back) {
                    __atomic_fetch_or(&g_z.hot[k], back, __ATOMIC_RELEASE);
                }
            }
            __atomic_store_n(&g_z.skip[k], __atomic_load_n(&g_z.hot[k], __ATOMIC_RELAXED),
                             __ATOMIC_RELAXED);
        }
        return;
    }
    bool cool = g_z.laps % ZRAM_HOT_LAPS == 0;
    for (size_t k = 0; k < words; k++) {
        if (cool) {
            __atomic_store_n(&g_z.hot[k], 0, __ATOMIC_RELAXED);
        }
        __atomic_store_n(&g_z.skip[k], __atomic_load_n(&g_z.hot[k], __ATOMIC_RELAXED),
                         __ATOMIC_RELAXED);
    }
}

static bool lazy_heap_ready(uint64_t limit)
{
    static bool reported;
    if (o2n_lzram_heap_ready(limit)) {
        return true;
    }
    if (limit && !reported) {
        reported = true;
        O2N_INFO("ram_compression: skipping lazy heap below 64 MiB (%lu MiB), "
                 "physical memory zram stays active", (unsigned long)(limit >> 20));
    }
    return false;
}

bool o2n_lzram_start(void)
{
    if (!lazy_heap_ready(__atomic_load_n(&g_o2n_commit.limit, __ATOMIC_ACQUIRE))) {
        return false;
    }
    O2nCommit *c = &g_o2n_commit;
    uint64_t side = g_store_base + g_store_bytes;
    if (!c->enabled || !g_store_base || c->shift < 13 || c->shift > 16 ||
        !o2n_commit_safe_reads()) {
        O2N_ERR("RAM compression: needs a lazy heap, reserved store, "
                "8 to 64 KiB chunks and safe reads");
        return false;
    }
    uint64_t base = side - g_store_bytes;
    MemoryInfo mi;
    u32 pi;
    if (base <= g_o2n_gate.lazy_alias || R_FAILED(svcQueryMemory(&mi, &pi, base)) ||
        mi.type != MemType_Unmapped || mi.addr + mi.size < side) {
        O2N_ERR("RAM compression: off (no room for its store below the side range)");
        return false;
    }
    size_t words = o2n_commit_bitmap_words(c->cap, c->shift);
    uint64_t chunks = c->cap >> c->shift, size = 1ull << c->shift;
    g_store.npages = (uint32_t)(g_store_bytes / PAGE);
    uint32_t *zrec = calloc(chunks, sizeof(uint32_t));
    g_z.skip = calloc(words, sizeof(uint64_t));
    g_z.was = calloc(words, sizeof(uint64_t));
    g_z.refault_skip = calloc(words, sizeof(uint64_t));
    g_z.hot = calloc(words, sizeof(uint64_t));
    if (g_z.backoff) {
        g_z.heat = calloc(words * 64, sizeof(uint8_t));
        g_z.until = calloc(words * 64, sizeof(uint16_t));
        if (!g_z.heat || !g_z.until) {
            free(g_z.heat);
            free(g_z.until);
            g_z.heat = NULL;
            g_z.until = NULL;
            O2N_ERR("RAM compression: no memory for the backoff's %lu KiB; zram_hot_backoff off",
                    (unsigned long)(words * 64 * 3 / 1024));
        }
    }
    g_store.pages = calloc(g_store.npages / 64, sizeof(uint64_t));
    g_z.buf = malloc(size);
    /* Alias restores decode directly into hidden backing. */
    const bool direct = !o2n_heap_alias_on();
    g_z.ibuf = direct ? malloc(size) : NULL;
    g_z.out = malloc(size + 16);
    g_z.tab = malloc(LZ4_sizeofState());
    if (g_heap_requested) {
        g_z.sample = calloc(chunks, sizeof(uint32_t));
    }
    if (g_gpu_requested) {
        g_pool_tags = calloc(g_store.npages, sizeof(*g_pool_tags));
    }
    if (!zrec || !g_z.skip || !g_z.was || !g_z.refault_skip || !g_z.hot || !g_store.pages || !g_z.buf ||
        (direct && !g_z.ibuf) || !g_z.out || !g_z.tab || (g_heap_requested && !g_z.sample) ||
        (g_gpu_requested && !g_pool_tags)) {
        free(zrec);
        free(g_z.skip);
        free(g_z.was);
        free(g_z.refault_skip);
        free(g_z.hot);
        free(g_store.pages);
        free(g_z.buf);
        free(g_z.ibuf);
        free(g_z.out);
        free(g_z.tab);
        free(g_z.sample);
        free(g_z.heat);
        free(g_z.until);
        free(g_pool_tags);
        g_pool_tags = NULL;
        memset(&g_z, 0, sizeof(g_z));
        memset(&g_store, 0, sizeof(g_store));
        return false;
    }
    /* Direct heaps can also use restore slots in the tail. */
    g_store.store = base;
    /* Separate from the supervisor's compressed output and the four restore
       slots. Allocation failure leaves the original whole-page path usable. */
    uint32_t usable = g_store.npages - ZRAM_RESERVE_PAGES;
    size_t extra = 0;
    if (g_heap_requested && usable <= O2N_ZTAIL_MAX_PAGES) {
        size_t bytes = usable / 8 + usable + CAP(size) + 2;
        uint8_t *mem = malloc(bytes);
        if (mem) {
            o2n_ztail_init(&g_store.tails, mem + usable / 8, (uint64_t *)mem, usable);
            g_z.input = mem + usable / 8 + usable;
            extra = bytes;
        }
        O2N_INFO("RAM shared tails: %s, %lu bytes of scratch and tables",
                 mem ? "on" : "fallback to whole pages", (unsigned long)extra);
    }
    c->zin = zin;
    c->zdrop = zdrop;
    __atomic_store_n(&c->zrec, zrec, __ATOMIC_RELEASE);
    g_z.on = true;
    O2nZramCard *card = g_o2n_zram.card;
    if (g_heap_requested && card && card->heap_enabled && card->log.nslots && c->oom_tries) {
        O2nHeapCard *h = &card->heap;
        h->records = zrec;
        h->was = g_z.was;
        h->pool_tags = g_pool_tags;
        h->count = (uint32_t)chunks;
        h->pages = g_store.npages - ZRAM_RESERVE_PAGES;
        h->store = g_store.store;
        h->release = heap_card_release;
        uint8_t *age = calloc(chunks, 1);
        __atomic_store_n(&h->age, age, __ATOMIC_RELEASE);
        O2N_INFO("heap card: %s, %lu KiB age table", age ? "on" : "off", (unsigned long)(chunks >> 10));
    }
    O2N_INFO("RAM compression: on; store 0x%lx+0x%lx, %lu KiB of bookkeeping", (unsigned long)base,
             (unsigned long)g_store_bytes,
             (unsigned long)((chunks * (4 + (g_z.sample ? 4 : 0) + (g_z.heat ? 3 : 0)) +
                              words * 32 + g_store.npages / 8 + (direct ? 3 : 2) * size +
                              16 + LZ4_sizeofState() +
                              extra + sizeof(g_store.tails) +
                              (g_pool_tags ? g_store.npages * sizeof(*g_pool_tags) : 0)) >> 10));
    return true;
}

uint64_t o2n_lzram_publish(uint64_t addr, uint32_t rec, uint64_t target)
{
    const O2nReclaimOps *ops = o2n_reclaim_ops();
    return o2n_heap_alias_on() ? commit_live(addr, rec, ops, target)
                              : commit_paused(addr, rec, ops, target);
}

/* One bounded supervisor slice. The process system resource is page-table
   accounting, separate from the store's physical pages. Keep 4 MiB spare. */
static uint64_t g_runway_saved, g_runway_slices;
static uint64_t g_extra_slices, g_extra_saved, g_extra_attempts;

static uint64_t heap_scan(uint64_t left, bool urgent, bool early, bool runway, bool topup,
                          unsigned cap)
{
    static O2nReview queue;
    /* One bounded extra pass budget per launch. Published savings are not
       a reservation: later faults may consume them again. */
    runway = runway && !early && g_heap_requested && g_store_bytes == (64ull << 20) &&
             g_runway_saved < (16ull << 20);
    early = (early || runway) && g_heap_requested;
    static uint64_t cursor, last;
    O2nCommit *c = &g_o2n_commit;
    uint64_t limit = __atomic_load_n(&c->limit, __ATOMIC_ACQUIRE);
    /* SetHeapSize can grow later. Do not consume the one start attempt. */
    if (!o2n_lzram_requested() || !lazy_heap_ready(limit) || (g_attempted && !g_z.on)) {
        return 0;
    }
    uint64_t count = limit >> c->shift;
    u64 now = armGetSystemTick();
    static uint64_t last_extra;
    uint64_t elapsed = armTicksToNs(now - last);
    bool extra = last && elapsed < 10000000ull;
    if (extra) {
        /* Never postpone the regular scan. Extra slices only drain already
           mature CPU samples and cannot advance a lap or select a GPU page. */
        if (!topup || urgent || !early || !g_z.on || g_store_bytes != (64ull << 20) ||
            queue.read == queue.write || !o2n_lzram_may_give(false) ||
            !o2n_heap_extra_due(elapsed, armTicksToNs(now - last_extra))) {
            return 0;
        }
        last_extra = now;
    } else {
        last = now;
    }
    u64 total, used;
    if (svcGetInfo(&total, InfoType_SystemResourceSizeTotal, CUR_PROCESS_HANDLE, 0) ||
        svcGetInfo(&used, InfoType_SystemResourceSizeUsed, CUR_PROCESS_HANDLE, 0) ||
        total <= used + (4ull << 20)) {
        if (!g_attempted) {
            O2N_ERR("ram_compression: fallback, insufficient system resource");
            g_attempted = true;
        }
        return 0;
    }
    if (!g_attempted) {
        if ((c->cap >> c->shift) > (1ull << 20) || !o2n_lzram_start()) {
            /* The game can shrink the heap between the two limit reads. */
            if (!o2n_lzram_heap_ready(__atomic_load_n(&c->limit, __ATOMIC_ACQUIRE))) {
                return 0;
            }
            g_attempted = true;
            O2N_ERR("ram_compression: fallback to physical track only");
            return 0;
        }
        g_attempted = true;
        O2N_INFO("ram_compression: lazy track active, %s heap, %lu MiB store",
                 o2n_heap_alias_on() ? "aliased" : "direct", (unsigned long)(g_store_bytes >> 20));
    }
    if (early && !runway && !extra && o2n_restore_refill(__atomic_load_n(&g_z.buffer_held, __ATOMIC_ACQUIRE),
                                    left, urgent)) {
        restore_buffer(true, 1ull << c->shift);
    }
    if ((!early && left >= (512ull << 20)) || (!g_heap_requested && left >= (192ull << 20)) ||
        !o2n_lzram_may_give(urgent)) {
        return 0;
    }
    uint64_t size = 1ull << c->shift;
    if (runway) {
        g_runway_slices++;
    }
    uint64_t published = 0;
    g_extra_slices += extra;
    unsigned max_attempts = extra ? 2u : runway ? 4u : 8u;
    if (max_attempts > cap) {
        max_attempts = cap;
    }
    unsigned budget_ns = extra ? 500000u : runway ? 1000000u : 2000000u;
    for (unsigned i = 0, attempts = 0; i < 512 && attempts < max_attempts &&
         armTicksToNs(armGetSystemTick() - now) < budget_ns; i++) {
        uint64_t idx;
        uint32_t ms = (uint32_t)(now / 19200ull);
        bool review = early && (extra || !(i & 1)) && o2n_review_due(&queue, ms, &idx);
        if (extra && !review) {
            break;
        }
        if (review) {
            if (idx >= count || !g_z.sample[idx]) {
                continue;
            }
            g_z.reviewed++;
        } else if (cursor >= count) {
            cursor = 0;
            o2n_lzram_lap(urgent);
            break;
        } else {
            idx = cursor++;
        }
        uint64_t addr = c->base + idx * size;
        if (!o2n_commit_mapped(c, addr) || o2n_commit_has_holes(c, addr) ||
            o2n_reclaim_lazy_held(idx, left) || !o2n_lzram_candidate(idx)) {
            continue;
        }
        bool pool;
        if (o2n_nvn_gpu_held(addr, size, &pool)) {
            continue;
        }
        uint64_t target = 0;
        if (pool && !review && o2n_gpu_cold_pressure(g_gpu_requested, left)) {
            target = o2n_nvn_gpu_cold_target(addr, size);
        }
        if (!o2n_lzram_chunk_eligible(g_heap_requested, g_pools_requested && o2n_heap_alias_on(),
                                      g_gpu_requested, pool, target)) {
            continue;
        }
        if (!read_plain_chunk(addr, size)) {
            g_z.unread++;
            continue;
        }
        if (!target) {
            /* An unchanged sample is only a coldness hint. The final byte
               comparison is mandatory even on a hash match. */
            uint32_t hash = (uint32_t)o2n_gb_hash(g_z.buf, size) | 1u;
            if (g_z.sample[idx] != hash) {
                g_z.sample[idx] = hash;
                if (early && !review) {
                    o2n_review_add(&queue, (uint32_t)idx, ms);
                }
                continue;
            }
            g_z.sample[idx] = 0;
        }
        attempts++;
        uint32_t rec = pack(idx, !target);
        uint64_t saved = rec ? o2n_reclaim_lazy_publish(addr, rec, target) : 0;
        if (extra) {
            g_extra_attempts++;
            g_extra_saved += saved;
        }
        if (saved) {
            published += saved;
            g_z.review_saved += review;
            o2n_commit_oom_freed(c);
            if (runway) {
                g_runway_saved += saved;
                if (g_runway_saved >= (16ull << 20)) {
                    break;
                }
            }
        }
    }
    return published;
}

uint64_t o2n_lzram_tick(uint64_t left, bool urgent, bool early, bool runway, bool topup,
                        unsigned attempts)
{
    /* Sweep even while frozen, after heap shrink and on throttled scans. */
    uint64_t freed = o2n_lzstore_sweep(&g_store, urgent ? 32 : 8);
    if (freed) {
        o2n_commit_oom_freed(&g_o2n_commit);
    }
    /* A pending sweep can wake the supervisor between discovery slices. */
    uint64_t got = freed;
    if (attempts) {
        got += heap_scan(left, urgent, early, runway, topup, attempts);
    }
    uint64_t debt = got < g_store.debt ? got : g_store.debt;
    g_store.debt -= debt;
    return got - debt;
}

uint64_t o2n_ledger_lazy(uint64_t *restore)
{
    uint64_t held = __atomic_load_n(&g_z.buffer_held, __ATOMIC_ACQUIRE);
    *restore = held << g_o2n_commit.shift;
    return __atomic_load_n(&g_store.store_pages, __ATOMIC_RELAXED) * PAGE;
}

static uint64_t pattern(uint64_t i)
{
    return (i % 61) * 0x0101010101010101ull;
}

/* Diagnostics, at boot with the heap still empty, on its first chunk: filled,
   compressed and given back, then read (the exception entry brings it back);
   compressed again after a write the check must catch (the chunk stays and
   is writable); compressed again and released (its copy is freed).
   Everything is undone; a failure turns compression off. A broken entry
   stops the boot here (the summary says so). */
void o2n_lzram_self_test(void)
{
    O2nCommit *c = &g_o2n_commit;
    uint64_t size = 1ull << c->shift, base = c->base, n = size / 8;
    if (!g_z.on || c->limit) {
        O2N_INFO("RAM compression self-test: skipped (limit 0x%lx)", (unsigned long)c->limit);
        return;
    }
    o2n_summary_write("Stopped in the RAM compression self-test at boot (a read of a compressed "
                      "chunk did not resume). See last.log.");
    O2N_INFO("RAM compression self-test: on 0x%lx (if the log ends here, the exception entry "
             "does not bring a compressed chunk back)",
             (unsigned long)base);
    o2n_logfile_pump();
    __atomic_store_n(&c->limit, size, __ATOMIC_RELEASE);
    volatile uint64_t *w = (volatile uint64_t *)(uintptr_t)base;
    uint64_t saved = 0, again = 1, last = 1, bad = 0;
    MemoryInfo mi = {0};
    u32 pi;
    bool ok = o2n_commit_range(c, base, size) == 0;
    if (ok) {
        for (uint64_t i = 0; i < n; i++) {
            w[i] = pattern(i);
        }
        saved = o2n_lzram_publish(base, o2n_lzram_prepare(base), 0);
        if (__atomic_load_n(&g_frozen, __ATOMIC_ACQUIRE)) {
            goto cleanup;
        }
        svcQueryMemory(&mi, &pi, base);
        for (uint64_t i = 0; i < n; i++) {
            bad += w[i] != pattern(i); /* the first read faults */
        }
        uint32_t rec = o2n_lzram_prepare(base);
        w[7] = 1; /* after the copy: the check must see it */
        again = o2n_lzram_publish(base, rec, 0);
        if (__atomic_load_n(&g_frozen, __ATOMIC_ACQUIRE)) {
            goto cleanup;
        }
        w[8] = 2; /* still mapped and writable */
        last = o2n_lzram_publish(base, o2n_lzram_prepare(base), 0);
    }
cleanup:
    __atomic_store_n(&c->limit, 0, __ATOMIC_RELEASE);
    o2n_commit_release(c, o2n_heap_unmap);
    o2n_lzstore_sweep(&g_store, UINT32_MAX);
    ok = ok && saved && mi.type == MemType_Unmapped && !bad && g_z.back == 1 && !again &&
         g_z.changed == 1 && last && g_z.now == 0 && g_store.store_pages == 0;
    O2N_INFO("RAM compression self-test: given back %lu of %lu bytes (then state 0x%x), read back "
             "with %lu words wrong in %lu us; a write after the copy %s; released with %lu "
             "chunks and %lu store pages left -> %s",
             (unsigned long)saved, (unsigned long)size, mi.type, (unsigned long)bad,
             (unsigned long)(g_z.back_ns_max / 1000), again ? "MISSED" : "caught",
             (unsigned long)g_z.now, (unsigned long)g_store.store_pages, ok ? "ok" : "FAILED");
    g_z.on = ok;
    g_z.made = g_z.back = g_z.changed = g_z.saved = g_z.back_ns_max = g_z.back_ns_total = 0;
    g_store.cursor = 0;
    g_store.debt = 0;
    o2n_lzram_lap(false);
    g_z.again = g_z.laps = g_z.touched = g_nrecent = 0;
    g_z.seen_far = g_o2n_commit.repeat_far;
    memset(g_z.was, 0, o2n_commit_bitmap_words(g_o2n_commit.cap, g_o2n_commit.shift) * 8);
}

void o2n_lzram_log_status(bool final)
{
    o2n_nvn_cold_log_status(final);
    o2n_nvn_late_log_status();
    if (!g_z.on || (!g_z.made && !g_z.unread && !final)) {
        return;
    }
    if (g_z.input) {
        O2N_INFO("RAM shared tails: live=%u units=%u mapped=%u opened=%lu reused=%lu reclaimed=%lu",
                 __atomic_load_n(&g_store.live, __ATOMIC_RELAXED),
                 __atomic_load_n(&g_store.units, __ATOMIC_RELAXED), g_store.tails.nmapped,
                 (unsigned long)g_store.opened, (unsigned long)g_store.reused,
                 (unsigned long)g_store.reclaimed);
    }
    if (g_z.buffer_fills) {
        O2N_INFO("RAM restore buffer: held=%u filled=%u released=%u recovered=%u",
                 __atomic_load_n(&g_z.buffer_held, __ATOMIC_ACQUIRE), g_z.buffer_fills,
                 __atomic_load_n(&g_z.buffer_released, __ATOMIC_RELAXED),
                 __atomic_load_n(&g_z.buffer_hits, __ATOMIC_RELAXED));
    }
    O2N_INFO("RAM heap topup: slices=%lu attempts=%lu published_KiB=%lu",
             (unsigned long)g_extra_slices, (unsigned long)g_extra_attempts,
             (unsigned long)(g_extra_saved >> 10));
    O2N_INFO("RAM early heap: slices=%lu published_KiB=%lu", (unsigned long)g_runway_slices,
             (unsigned long)(g_runway_saved >> 10));
    O2N_INFO("RAM compression detail: reviewed=%lu saved=%lu failures restore=%lu store=%lu "
             "unmap=%lu other=0 quarantined_pages=%lu", (unsigned long)g_z.reviewed, (unsigned long)g_z.review_saved,
             (unsigned long)g_z.failed_restore, (unsigned long)g_z.failed_store,
             (unsigned long)g_z.failed_unmap,
             (unsigned long)__atomic_load_n(&g_store.quarantined, __ATOMIC_RELAXED));
    O2N_INFO_LONG("RAM compression: %lu chunks compressed now in %lu KiB of store; %lu made in all "
             "(%lu MiB saved at the time), %lu brought back (%lu of them not for the first time; "
             "longest %lu us, %lu us on average; about %lu touched by another thread "
             "meanwhile); %lu laps; "
             "left: %lu that do not compress, %lu not plain memory, %lu written meanwhile, %lu "
             "store full, %lu failed; %lu copies bad; %lu named by SVCs, %lu held; "
             "%lu taken in NVN pools outside GPU blocks; restores at most %u a second, %u holds%s",
             (unsigned long)g_z.now,
             (unsigned long)(__atomic_load_n(&g_store.store_pages, __ATOMIC_RELAXED) * PAGE >> 10),
             (unsigned long)g_z.made, (unsigned long)(g_z.saved >> 20), (unsigned long)g_z.back,
             (unsigned long)g_z.again, (unsigned long)(g_z.back_ns_max / 1000),
             (unsigned long)(g_z.back ? g_z.back_ns_total / g_z.back / 1000 : 0),
             (unsigned long)g_z.touched, (unsigned long)g_z.laps, (unsigned long)g_z.small,
             (unsigned long)g_z.unread,
             (unsigned long)g_z.changed,
             (unsigned long)g_z.full, (unsigned long)g_z.failed, (unsigned long)g_z.bad,
             (unsigned long)g_z.named, (unsigned long)g_z.held, (unsigned long)g_z.pool_ok,
             g_z.rate_max, g_z.holds, final ? "; final" : "");
    if (g_z.heat) {
        /* Chunks out now by level (o2n/zheat.h); kept out without a level
           (does not compress, held, named) under 0. */
        uint32_t by[O2N_ZHEAT_MAX + 1] = {0};
        uint16_t now = (uint16_t)__atomic_load_n(&g_z.laps, __ATOMIC_RELAXED);
        size_t words = o2n_commit_bitmap_words(g_o2n_commit.cap, g_o2n_commit.shift);
        for (size_t k = 0; k < words; k++) {
            uint64_t w = __atomic_load_n(&g_z.hot[k], __ATOMIC_RELAXED);
            while (w) {
                uint64_t idx = k * 64 + (uint64_t)__builtin_ctzll(w);
                w &= w - 1;
                if (o2n_zheat_out(g_z.until[idx], now)) {
                    uint8_t l = g_z.heat[idx];
                    by[l <= O2N_ZHEAT_MAX ? l : O2N_ZHEAT_MAX]++;
                }
            }
        }
        /* Short: the log cuts long lines. */
        O2N_INFO("RAM compression: chunks out now by backoff level (0: never back again): "
                 "0 %u, 1 %u, 2 %u, 3 %u, 4 %u, 5 %u",
                 by[0], by[1], by[2], by[3], by[4], by[5]);
    }
    if (g_z.named_now || g_z.unread_now) {
        static const char *const kind[] = {"a range held for ldr:ro", "an argument",
                                           "the IPC message", "an IPC buffer",
                                           "the 256 KiB after a heap address in its message"};
        uint32_t taken = 0, without = 0;
        o2n_gate_inflight_slots(&taken, &without);
        O2N_INFO_LONG("RAM compression: since the last line %lu chunks were not taken because an "
                      "SVC in flight names them (the widest: svc 0x%x of the thread with TLS "
                      "0x%lx, %s, [0x%lx, +0x%lx)) and %lu because the SVCs in flight could not "
                      "be listed (why 0x%x); in-flight slots taken %u of %u, %u threads without one",
                      (unsigned long)g_z.named_now, g_z.wide.svc, (unsigned long)g_z.wide.owner,
                      kind[g_z.wide.kind < 5 ? g_z.wide.kind : 1], (unsigned long)g_z.wide_at,
                      (unsigned long)g_z.wide_size, (unsigned long)g_z.unread_now, g_z.unread_why,
                      taken, (unsigned)O2N_GATE_MAX_THREADS, without);
        g_z.named_now = g_z.unread_now = g_z.wide_at = g_z.wide_size = 0;
        g_z.unread_why = 0;
    }
}
