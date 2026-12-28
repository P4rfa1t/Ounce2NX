/* RAM compression of the lazy heap. See o2n/zram.h. */

#include <switch.h>

#include <malloc.h>
#include <string.h>

#include "o2n/gpumap.h"
#include "o2n/boot.h"
#include "o2n/codec.h"
#include "o2n/commit_boot.h"
#include "o2n/gate.h"
#include "o2n/gfx.h"
#include "o2n/log.h"
#include "o2n/misalign.h"
#include "o2n/reclaim.h"
#include "o2n/zram.h"
#include "o2n/zheat.h"
#include "o2n/ztail.h"
#include "o2n/heapalias.h"

#define PAGE 0x1000u
#define ZSTACK 0x2000u
#define ZRAM_JOINS 4u /* one per core */
/* A copy starts with its data's size (2 bytes) and the place of its tail
   (4 bytes: the shared pages' unit + 1, o2n/ztail.h; 0 without one). It must
   save at least a quarter of its chunk. */
#define HEAD 6u
#define CAP(chunk) ((chunk) / 4 * 3 - HEAD)
/* A chunk's word (g_o2n_commit.zrec) names its copy's first page + 1, or
   with this bit, for a copy of less than a page, its first unit. */
#define REC_TAIL 0x80000000u
/* The shared pages: the store's first 128 MiB. */
#define TAIL_PAGES 0x8000u

static struct {
    bool on;
    uint64_t store;    /* VA of the store */
    uint64_t store_size;
    uint64_t *pages;   /* one bit per store page: in use (not for the shared ones) */
    uint32_t npages, cursor;
    O2nZtail tail;     /* the shared pages */
    uint64_t *skip;    /* one bit per chunk: not to be compressed this lap */
    uint64_t *was;     /* one bit per chunk: brought back before */
    uint64_t *hot;     /* one bit per chunk: brought back twice (with the backoff once),
                          does not compress or could not be taken; kept out for
                          ZRAM_HOT_LAPS or its backoff's laps */
    uint64_t *hard;    /* one bit per chunk: did not compress when last tried */
    uint64_t *nope;    /* one bit per chunk, with the backoff: in hot because it does not
                          compress or could not be taken, not because the game uses it */
    u64 nope_t;        /* when those last went again */
    /* zram_hot_backoff (o2n/zheat.h): per chunk its level and the lap it
       may go again (NULL when off); hot bits then end chunk by chunk. */
    bool backoff;
    uint8_t *heat;
    uint16_t *until;
    uint8_t *buf;      /* a decoded chunk (supervisor: the check before a give-back) */
    uint8_t *ibuf;     /* a decoded chunk (the exception entry: one thread at a time) */
    uint8_t *out;      /* a copy being made, or one with a tail put together (supervisor) */
    uint8_t *join[ZRAM_JOINS];     /* copies with a tail put together (faults) */
    uint32_t join_busy[ZRAM_JOINS];
    bool serial;       /* zram_parallel = off */
    uint32_t waiters;  /* threads waiting in o2n_zram_outside for a busy chunk */
    uint64_t outside, waited; /* restores and such waits outside the entry */
    u64 back_t[4];     /* aliases, ticks: memory, decoded, shown, copy freed */
    uint16_t *tab;
    /* Counters. */
    uint64_t now, store_pages, made, back, small, unread, changed, full, failed, bad;
    uint64_t saved, back_ns_max, back_ns_total, again, laps, touched, seen_far;
    /* Give-backs without a pause (o2n_zram_commit_live): refused because an
       SVC in flight names the chunk, or the game could not be shown out of
       it whole (a module's source, an attribute). */
    uint64_t live, named, held;
    /* Chunks of NVN pool memory with no GPU block that passed may_take
       (zram_pools). */
    uint64_t pool_ok;
    /* Chunks left because the SVCs in flight could not be read. */
    uint64_t blind;
    /* Refusals for SVCs in flight since the last status line: with the list
       unreadable (and why), and named, with the widest naming among them. */
    uint64_t named_now, unread_now, wide_at, wide_size;
    uint32_t unread_why;
    O2nGateNamer wide;
    /* Probation: put on it, came back warm (touched), given back cold. */
    uint64_t probed, warm, cold;
    uint32_t probing;
    /* Chunks on probation whose B was not plain memory when they were to
       be copied (b_plain): shown again by a path that did not take the
       chunk's word first. Not copied; they count as shown. */
    uint64_t b_lost;
    /* Squeezes (o2n_zram_squeeze): chunks given back before their copy's
       store pages were mapped, for a thread waiting for memory; copies put
       in the reserve because those pages could not be mapped; copies moved
       out of it later. */
    uint64_t squeezed, reserved, tidied;
    /* Where the squeezes' time went, step by step (SqStep, ticks), and how
       many of them took the chunk from the game (the others: off probation). */
    u64 sq_t[6];
    uint64_t sq_fresh;
    /* Restores per second (exception entry), and the hold they cause. */
    u64 win_t, hold_until, hold_ns;
    uint32_t win_n, rate_max, holds;
} g_z;

/* The last pages of the store, mapped from the start and never unmapped:
   a squeeze's copy goes there when no memory is left for its own pages. */
#define ZRAM_RESERVE_PAGES 64u

/* Kept out of compression for this many laps once brought back twice. */
#define ZRAM_HOT_LAPS 8
/* With the backoff: chunks that do not compress or could not be taken are
   tried again this long after the last time at the earliest. */
#define ZRAM_NOPE_NS 60000000000ull
#define ZRAM_NOPE_LAST_NS 1000000000ull /* with nothing else left to take */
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

uint64_t g_o2n_zstack_top; /* the exception entry's stack for o2n_zram_fault */

static uint8_t *page_at(uint32_t p)
{
    return (uint8_t *)(uintptr_t)(g_z.store + (uint64_t)p * PAGE);
}

static uint8_t *unit_at(uint32_t u)
{
    return (uint8_t *)(uintptr_t)(g_z.store + (uint64_t)u * O2N_ZTAIL_UNIT);
}

/* Where a copy lies: whole pages of its own, units of a shared page after
   them, or only one of the two. */
typedef struct {
    uint32_t n; /* bytes of data after the head */
    uint32_t page, pages;
    uint32_t unit, units;
} Copy;

static Copy copy_of(uint32_t rec)
{
    const bool only = rec & REC_TAIL;
    const uint8_t *b = only ? unit_at(rec & ~REC_TAIL) : page_at(rec - 1);
    uint32_t tail;
    memcpy(&tail, b + 2, sizeof(tail));
    Copy k = {(uint32_t)b[0] | (uint32_t)b[1] << 8, 0, 0, 0, 0};
    if (only || tail) {
        o2n_ztail_split(k.n + HEAD, &k.pages, &k.units);
        k.unit = only ? rec & ~REC_TAIL : tail - 1;
    } else {
        k.pages = (k.n + HEAD + PAGE - 1) / PAGE;
    }
    k.page = only ? 0 : rec - 1;
    return k;
}

static uint64_t copy_room(const Copy *k)
{
    return (uint64_t)k->pages * PAGE + (uint64_t)k->units * O2N_ZTAIL_UNIT;
}

/* The copy's data in one piece: where it lies, or put together in buf. */
static const uint8_t *copy_data(const Copy *k, uint8_t *buf)
{
    if (!k->units) {
        return page_at(k->page) + HEAD;
    }
    if (!k->pages) {
        return unit_at(k->unit) + HEAD;
    }
    uint32_t own = k->pages * PAGE - HEAD;
    memcpy(buf, page_at(k->page) + HEAD, own);
    memcpy(buf + own, unit_at(k->unit), k->n - own);
    return buf;
}

/* A free one of the buffers for copies with a tail; waits while all are in
   use. */
static uint32_t join_take(void)
{
    for (;;) {
        for (uint32_t i = 0; i < ZRAM_JOINS; i++) {
            if (g_z.join[i] && !__atomic_exchange_n(&g_z.join_busy[i], 1, __ATOMIC_ACQUIRE)) {
                return i;
            }
        }
        svcSleepThread(20000);
    }
}

/* Decodes the copy into size bytes at out (a fault, on any number of threads
   at a time). */
static bool fault_decode(uint32_t rec, uint8_t *out, uint64_t size)
{
    const Copy k = copy_of(rec);
    const bool join = k.pages && k.units;
    const uint32_t j = join ? join_take() : 0;
    bool ok = o2n_lz4_decompress(copy_data(&k, g_z.join[j]), k.n, out, size) == (long)size;
    if (join) {
        __atomic_store_n(&g_z.join_busy[j], 0, __ATOMIC_RELEASE);
    }
    return ok;
}

static bool page_used(uint32_t p)
{
    return (__atomic_load_n(&g_z.pages[p / 64], __ATOMIC_ACQUIRE) >> (p % 64)) & 1;
}

/* n free pages in a row from the cursor on, after the shared ones
   (supervisor only: others only free pages). UINT32_MAX if there are none. */
static uint32_t store_alloc(uint32_t n)
{
    const uint32_t top = g_z.npages - ZRAM_RESERVE_PAGES;
    if (g_z.cursor < TAIL_PAGES || g_z.cursor >= top) {
        g_z.cursor = TAIL_PAGES;
    }
    for (uint32_t tried = TAIL_PAGES, p = g_z.cursor; tried < top;) {
        if (p + n > top) {
            tried += top - p;
            p = TAIL_PAGES;
            continue;
        }
        uint32_t k = 0;
        while (k < n && !page_used(p + k)) {
            k++;
        }
        if (k == n) {
            for (k = 0; k < n; k++) {
                __atomic_fetch_or(&g_z.pages[(p + k) / 64], 1ull << ((p + k) % 64),
                                  __ATOMIC_ACQ_REL);
            }
            g_z.cursor = p + n;
            return p;
        }
        tried += k + 1;
        p += k + 1;
    }
    return UINT32_MAX;
}

/* n free pages in a row in the reserve (supervisor only), or UINT32_MAX. */
static uint32_t reserve_alloc(uint32_t n)
{
    for (uint32_t p = g_z.npages - ZRAM_RESERVE_PAGES; p + n <= g_z.npages; p++) {
        uint32_t k = 0;
        while (k < n && !page_used(p + k)) {
            k++;
        }
        if (k == n) {
            for (k = 0; k < n; k++) {
                __atomic_fetch_or(&g_z.pages[(p + k) / 64], 1ull << ((p + k) % 64),
                                  __ATOMIC_ACQ_REL);
            }
            return p;
        }
        p += k;
    }
    return UINT32_MAX;
}

static void pages_clear(uint32_t p, uint32_t n)
{
    for (uint32_t k = 0; k < n; k++) {
        __atomic_fetch_and(&g_z.pages[(p + k) / 64], ~(1ull << ((p + k) % 64)), __ATOMIC_ACQ_REL);
    }
}

/* Unmaps a copy's pages and frees them (any thread); the reserve's stay
   mapped, and so do the shared ones (o2n_zram_tidy unmaps those left
   empty). */
static void store_free(uint32_t rec)
{
    const Copy k = copy_of(rec);
    if (k.pages) {
        if (k.page < g_z.npages - ZRAM_RESERVE_PAGES) {
            o2n_commit_svc_unmap((uint64_t)(uintptr_t)page_at(k.page), (uint64_t)k.pages * PAGE);
        }
        pages_clear(k.page, k.pages);
        __atomic_sub_fetch(&g_z.store_pages, k.pages, __ATOMIC_RELAXED);
    }
    if (k.units) {
        o2n_ztail_give(&g_z.tail, k.unit, k.units);
    }
}

/* Room for a copy's tail: in a shared page, a fresh one if none has it. */
static uint32_t tail_take(uint32_t units)
{
    uint32_t u = o2n_ztail_take(&g_z.tail, units);
    if (u != O2N_ZTAIL_NONE) {
        return u;
    }
    uint32_t p = o2n_ztail_unmapped(&g_z.tail);
    if (p == O2N_ZTAIL_NONE) {
        g_z.full++;
        return O2N_ZTAIL_NONE;
    }
    if (o2n_commit_svc_map((uint64_t)(uintptr_t)page_at(p), PAGE)) {
        g_z.failed++;
        return O2N_ZTAIL_NONE;
    }
    return o2n_ztail_open(&g_z.tail, p, units);
}

static void head_put(uint8_t *b, uint32_t n, uint32_t tail)
{
    b[0] = (uint8_t)n;
    b[1] = (uint8_t)(n >> 8);
    memcpy(b + 2, &tail, sizeof(tail));
}

/* A copy (its head and n bytes of data at copy) into the store, its pages
   mapped: its word, or 0 without room or memory. Supervisor only. */
static uint32_t store_put(const uint8_t *copy, uint32_t n)
{
    uint32_t pages, units, p = 0, u = O2N_ZTAIL_NONE;
    o2n_ztail_split(n + HEAD, &pages, &units);
    if (units && (u = tail_take(units)) == O2N_ZTAIL_NONE) {
        return 0;
    }
    if (pages) {
        p = store_alloc(pages);
        bool ok = p != UINT32_MAX;
        if (!ok) {
            g_z.full++;
        } else if (o2n_commit_svc_map((uint64_t)(uintptr_t)page_at(p), (uint64_t)pages * PAGE)) {
            pages_clear(p, pages);
            g_z.failed++;
            ok = false;
        }
        if (!ok) {
            if (units) {
                o2n_ztail_give(&g_z.tail, u, units);
            }
            return 0;
        }
        __atomic_add_fetch(&g_z.store_pages, pages, __ATOMIC_RELAXED);
    }
    uint32_t all = n + HEAD, own = all < pages * PAGE ? all : pages * PAGE;
    if (pages) {
        memcpy(page_at(p), copy, own);
    }
    if (units) {
        memcpy(unit_at(u), copy + own, all - own);
    }
    head_put(pages ? page_at(p) : unit_at(u), n, pages && units ? u + 1 : 0);
    return pages ? p + 1 : REC_TAIL | u;
}

static void skip_set(uint64_t idx)
{
    __atomic_fetch_or(&g_z.skip[idx / 64], 1ull << (idx % 64), __ATOMIC_RELAXED);
}

/* Does not compress, not plain memory, or could not be taken: out for
   ZRAM_HOT_LAPS laps, not one. Laps come every few seconds when memory is
   short (o2n/zlap.h), and each would try these again for nothing. With the
   backoff they are marked (nope) and go again by the clock instead
   (ZRAM_NOPE_NS): laps come close together while a thread waits. */
static void keep_out(uint64_t idx)
{
    const uint64_t bit = 1ull << (idx % 64);
    if (g_z.heat) {
        const uint16_t now = (uint16_t)__atomic_load_n(&g_z.laps, __ATOMIC_RELAXED);
        const uint16_t left =
            o2n_zheat_left(__atomic_load_n(&g_z.until[idx], __ATOMIC_RELAXED), now);
        if (left < ZRAM_HOT_LAPS) {
            __atomic_store_n(&g_z.until[idx], (uint16_t)(now + ZRAM_HOT_LAPS), __ATOMIC_RELAXED);
        }
        __atomic_fetch_or(&g_z.nope[idx / 64], bit, __ATOMIC_RELAXED);
    }
    __atomic_fetch_or(&g_z.hot[idx / 64], bit, __ATOMIC_RELEASE);
    skip_set(idx);
}

/* Notes that the chunk was brought back (or touched on probation); whether it
   had been before. */
static bool back_before(uint64_t idx)
{
    const uint64_t bit = 1ull << (idx % 64);
    return (__atomic_fetch_or(&g_z.was[idx / 64], bit, __ATOMIC_RELAXED) & bit) != 0;
}

/* Brought back (or touched on probation) again: hot, for ZRAM_HOT_LAPS
   laps, or with the backoff for its level's laps (o2n/zheat.h). Exception
   entry (one thread at a time) or the supervisor. */
static void hot_again(uint64_t idx)
{
    if (g_z.heat) {
        uint16_t now = (uint16_t)__atomic_load_n(&g_z.laps, __ATOMIC_RELAXED);
        uint8_t l = g_z.heat[idx];
        uint16_t u = __atomic_load_n(&g_z.until[idx], __ATOMIC_RELAXED);
        o2n_zheat_back(&l, &u, now);
        __atomic_fetch_and(&g_z.nope[idx / 64], ~(1ull << (idx % 64)), __ATOMIC_RELAXED);
        g_z.heat[idx] = l;
        __atomic_store_n(&g_z.until[idx], u, __ATOMIC_RELAXED);
    }
    __atomic_fetch_or(&g_z.hot[idx / 64], 1ull << (idx % 64), __ATOMIC_RELEASE);
}

/* A restore at tick now: counted in its second; past ZRAM_RATE_MAX in one
   second, compression holds (o2n_zram_may_give). Exception entry only. */
static void rate_note(u64 now)
{
    if (armTicksToNs(now - __atomic_load_n(&g_z.win_t, __ATOMIC_RELAXED)) >= 1000000000ull) {
        __atomic_store_n(&g_z.win_t, now, __ATOMIC_RELAXED);
        __atomic_store_n(&g_z.win_n, 0, __ATOMIC_RELAXED);
    }
    const uint32_t n = __atomic_add_fetch(&g_z.win_n, 1, __ATOMIC_RELAXED);
    if (n > g_z.rate_max) {
        g_z.rate_max = n;
    }
    if (n == ZRAM_RATE_MAX + 1) {
        u64 hold = __atomic_load_n(&g_z.hold_until, __ATOMIC_RELAXED) > now
                       ? g_z.hold_ns * 2
                       : ZRAM_HOLD_MIN_NS;
        g_z.hold_ns = hold < ZRAM_HOLD_MAX_NS ? hold : ZRAM_HOLD_MAX_NS;
        __atomic_store_n(&g_z.hold_until, now + armNsToTicks(g_z.hold_ns), __ATOMIC_RELEASE);
        g_z.holds++;
    }
}

bool o2n_zram_calm(void)
{
    const u64 t = __atomic_load_n(&g_z.win_t, __ATOMIC_RELAXED);
    return __atomic_load_n(&g_z.win_n, __ATOMIC_RELAXED) <= ZRAM_RATE_MAX ||
           armTicksToNs(armGetSystemTick() - t) >= 1000000000ull;
}

bool o2n_zram_may_give(bool urgent)
{
    return urgent || armGetSystemTick() >= __atomic_load_n(&g_z.hold_until, __ATOMIC_ACQUIRE);
}

/* The word of a chunk a restore had taken; wakes the threads that wait for it
   (busy_wait). */
static void word_put(uint64_t idx, uint32_t r)
{
    uint32_t *w = &g_o2n_commit.zrec[idx];
    __atomic_store_n(w, r, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&g_z.waiters, __ATOMIC_SEQ_CST)) {
        svcSignalToAddress(w, SignalType_Signal, 0, -1);
    }
}

/* Until the chunk's word is no longer busy, 20 ms at most: the fault then
   comes again. What the supervisor puts wakes no one, so each wait is
   short. */
static void busy_wait(uint64_t idx)
{
    uint32_t *w = &g_o2n_commit.zrec[idx];
    __atomic_add_fetch(&g_z.waiters, 1, __ATOMIC_SEQ_CST);
    for (uint32_t t = 0; t < 40 && __atomic_load_n(w, __ATOMIC_SEQ_CST) == O2N_ZREC_BUSY; t++) {
        svcWaitForAddress(w, ArbitrationType_WaitIfEqual, (s32)O2N_ZREC_BUSY, 500000);
    }
    __atomic_sub_fetch(&g_z.waiters, 1, __ATOMIC_SEQ_CST);
    __atomic_add_fetch(&g_z.waited, 1, __ATOMIC_RELAXED);
}

void o2n_zram_let_by(void)
{
    if (__atomic_load_n(&g_z.waiters, __ATOMIC_RELAXED)) {
        svcSleepThread(100000);
    }
}

void o2n_zram_set_parallel(bool on)
{
    g_z.serial = !on;
}

/* A chunk is back (shown, or mapped and filled): its copy is freed and the
   restore counted. */
static void back_done(uint64_t idx, uint32_t r, uint64_t chunk, u64 t0, u64 t1)
{
    store_free(r);
    skip_set(idx);
    __atomic_sub_fetch(&g_z.now, 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&g_z.back, 1, __ATOMIC_RELAXED);
    if (back_before(idx)) {
        __atomic_add_fetch(&g_z.again, 1, __ATOMIC_RELAXED);
        hot_again(idx);
    } else if (g_z.heat) {
        /* The game uses it now: with the backoff, out for level 0's laps. */
        const uint16_t now = (uint16_t)__atomic_load_n(&g_z.laps, __ATOMIC_RELAXED);
        __atomic_store_n(&g_z.until[idx], (uint16_t)(now + o2n_zheat_laps(0)), __ATOMIC_RELAXED);
        __atomic_fetch_and(&g_z.nope[idx / 64], ~(1ull << (idx % 64)), __ATOMIC_RELAXED);
        __atomic_fetch_or(&g_z.hot[idx / 64], 1ull << (idx % 64), __ATOMIC_RELEASE);
    }
    word_put(idx, 0);
    u64 t2 = armGetSystemTick(), tid = 0;
    rate_note(t2);
    svcGetThreadId(&tid, CUR_THREAD_HANDLE);
    g_recent[__atomic_fetch_add(&g_nrecent, 1, __ATOMIC_RELAXED) % RECENT] =
        (ZRecent){chunk, t1, t2, tid};
    uint64_t ns = armTicksToNs(t2 - t0);
    __atomic_add_fetch(&g_z.back_ns_total, ns, __ATOMIC_RELAXED);
    if (ns > g_z.back_ns_max) {
        g_z.back_ns_max = ns;
    }
}

/* The heap as code-memory aliases (o2n/heapalias.h): the chunk's memory B
   is mapped, the copy decoded straight into it, and only then is it shown
   at the game's address, whole. A thread that touches the chunk meanwhile
   faults and waits for this one to leave the exception entry: it never
   sees the chunk half filled. Out of memory, a reclaim pass is asked for
   and the map tried again after each wait (o2n_commit_entry_wait); after a
   visit's waits the copy stays as it was and the fault comes again. */
static uint32_t fault_alias(uint64_t idx, uint32_t r, uint64_t chunk, uint64_t size, u64 t0)
{
    O2nCommit *c = &g_o2n_commit;
    uint64_t at = o2n_heap_b(chunk);
    uint32_t rc, visit = 0;
    O2nOomNext next = O2N_OOM_AGAIN;
    while (next == O2N_OOM_AGAIN && (rc = o2n_commit_svc_map(at, size)) &&
           o2n_commit_rc_waits(rc)) {
        next = o2n_commit_entry_wait(c, &visit);
    }
    if (rc) {
        word_put(idx, r);
        if (next == O2N_OOM_LEAVE) {
            return 0; /* the fault comes again and reads the chunk's state anew */
        }
        __atomic_add_fetch(&g_z.failed, 1, __ATOMIC_RELAXED);
        return rc; /* the crash path; the copy stays */
    }
    o2n_commit_entry_mapped(c);
    u64 t1 = armGetSystemTick();
    if (!fault_decode(r, (uint8_t *)(uintptr_t)at, size)) {
        o2n_commit_svc_unmap(at, size);
        word_put(idx, r);
        g_z.bad++;
        return 0xdead;
    }
    u64 t2 = armGetSystemTick();
    rc = o2n_heap_show(chunk, size);
    if (rc) {
        o2n_commit_svc_unmap(at, size);
        word_put(idx, r);
        __atomic_add_fetch(&g_z.failed, 1, __ATOMIC_RELAXED);
        return rc;
    }
    u64 t3 = armGetSystemTick();
    back_done(idx, r, chunk, t0, t1);
    const u64 took[4] = {t1 - t0, t2 - t1, t3 - t2, armGetSystemTick() - t3};
    for (uint32_t i = 0; i < 4; i++) {
        __atomic_add_fetch(&g_z.back_t[i], took[i], __ATOMIC_RELAXED);
    }
    return 0;
}

static uint32_t zram_fault(uint64_t idx, bool hold)
{
    O2nCommit *c = &g_o2n_commit;
    touched_check();
    uint32_t r = __atomic_load_n(&c->zrec[idx], __ATOMIC_ACQUIRE);
    if (!r || r == O2N_ZREC_BUSY) {
        return r ? 1 : 0;
    }
    /* gpu_map_first (o2n/gpumap.h): a chunk that needs new memory waits
       while a GPU map holds the game back, as a new chunk's map does (not
       for a pinned thread, which spins meanwhile, nor for that GPU map). */
    if (hold && r != O2N_ZREC_PROBE && armGetTls() != g_o2n_gpu_first_tls &&
        o2n_gpu_first_holding(armGetSystemTick())) {
        do {
            __atomic_add_fetch(&g_o2n_gpu_first_held, 1, __ATOMIC_RELAXED);
            svcSleepThread(1000000);
        } while (o2n_gpu_first_holding(armGetSystemTick()));
        return 0; /* the fault comes again and reads the chunk's state anew */
    }
    if (!__atomic_compare_exchange_n(&c->zrec[idx], &r, O2N_ZREC_BUSY, false, __ATOMIC_ACQ_REL,
                                     __ATOMIC_ACQUIRE)) {
        return 0;
    }
    u64 t0 = armGetSystemTick();
    uint64_t size = 1ull << c->shift, chunk = c->base + (idx << c->shift);
    if (r == O2N_ZREC_PROBE) {
        /* Touched on probation: warm. Its memory is all there; shown again. */
        uint32_t rc = o2n_heap_reshow(chunk, size);
        if (rc) {
            __atomic_store_n(&c->zrec[idx], r, __ATOMIC_RELEASE);
            return rc;
        }
        skip_set(idx);
        if (back_before(idx)) {
            /* warm again: left alone for ZRAM_HOT_LAPS (or its backoff) */
            hot_again(idx);
        }
        __atomic_sub_fetch(&g_z.probing, 1, __ATOMIC_RELAXED);
        g_z.warm++;
        __atomic_store_n(&c->zrec[idx], 0, __ATOMIC_RELEASE);
        return 0;
    }
    if (o2n_heap_inside(chunk, size)) {
        return fault_alias(idx, r, chunk, size, t0);
    }
    if (!fault_decode(r, g_z.ibuf, size)) {
        __atomic_store_n(&c->zrec[idx], r, __ATOMIC_RELEASE);
        g_z.bad++;
        return 0xdead;
    }
    /* A page at a time, each filled as soon as it is mapped: a thread that
       touches a page not mapped yet faults and waits for this one to leave
       the exception entry. Out of memory, a reclaim pass is asked for and the
       page tried again after each wait. With the first page mapped the thread
       stays until the chunk is whole: the game may write to the pages that
       are back. */
    u64 t1 = armGetSystemTick();
    for (uint64_t off = 0; off < size; off += PAGE) {
        uint32_t rc, visit = 0;
        O2nOomNext next = O2N_OOM_AGAIN;
        while (next == O2N_OOM_AGAIN && (rc = o2n_commit_svc_map(chunk + off, PAGE)) &&
               o2n_commit_rc_waits(rc)) {
            next = o2n_commit_entry_wait(c, &visit);
            if (next == O2N_OOM_LEAVE && off) {
                visit = 0;
                next = O2N_OOM_AGAIN;
            }
        }
        if (rc && next == O2N_OOM_LEAVE) {
            __atomic_store_n(&c->zrec[idx], r, __ATOMIC_RELEASE);
            return 0;
        }
        if (rc) {
            g_z.failed++;
            return rc; /* the crash path: the copy stays, the chunk half back */
        }
        o2n_commit_entry_mapped(c);
        memcpy((void *)(uintptr_t)(chunk + off), g_z.ibuf + off, PAGE);
    }
    back_done(idx, r, chunk, t0, t1);
    return 0;
}

uint32_t o2n_zram_fault(uint64_t idx)
{
    return zram_fault(idx, true);
}

uint32_t o2n_zram_fault_pinned(uint64_t idx)
{
    return zram_fault(idx, false);
}

O2nZramOut g_o2n_zout[O2N_ZOUT_SLOTS];
uint32_t g_o2n_zout_n;

/* On the faulting thread, outside the entry: with SVCs, but without any lock
   the thread may hold (it may be anywhere in the runtime's own code too). */
void o2n_zram_outside(O2nZramOut *o)
{
    uint32_t rc = 1;
    if (__atomic_load_n(&g_o2n_commit.zrec[o->idx], __ATOMIC_ACQUIRE) != O2N_ZREC_BUSY) {
        rc = zram_fault(o->idx, true);
        __atomic_add_fetch(&g_z.outside, 1, __ATOMIC_RELAXED);
    }
    if (rc == 1) { /* another thread has it */
        busy_wait(o->idx);
        rc = 0;
    }
    o->rc = rc;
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

/* o2n_commit_drop, o2n_commit_drop_range and release: the chunk's content is
   not needed. False when there was a stored copy: the chunk has no memory. */
static bool zdrop(uint64_t idx)
{
    O2nCommit *c = &g_o2n_commit;
    for (;;) {
        uint32_t r = __atomic_load_n(&c->zrec[idx], __ATOMIC_ACQUIRE);
        if (!r) {
            return true;
        }
        if (r == O2N_ZREC_PROBE &&
            __atomic_compare_exchange_n(&c->zrec[idx], &r, 0, false, __ATOMIC_ACQ_REL,
                                        __ATOMIC_ACQUIRE)) {
            __atomic_sub_fetch(&g_z.probing, 1, __ATOMIC_RELAXED);
            return true; /* nothing stored; the caller unmaps its memory */
        }
        if (r != O2N_ZREC_BUSY && r != O2N_ZREC_PROBE &&
            __atomic_compare_exchange_n(&c->zrec[idx], &r, O2N_ZREC_BUSY, false, __ATOMIC_ACQ_REL,
                                        __ATOMIC_ACQUIRE)) {
            store_free(r);
            __atomic_sub_fetch(&g_z.now, 1, __ATOMIC_RELAXED);
            __atomic_store_n(&c->zrec[idx], 0, __ATOMIC_RELEASE);
            return false;
        }
        svcSleepThread(100000);
    }
}

/* o2n_commit_drop_range: the chunk starts anew, as one never used. */
static void zfresh(uint64_t idx)
{
    const uint64_t keep = ~(1ull << (idx % 64));
    __atomic_fetch_and(&g_z.was[idx / 64], keep, __ATOMIC_RELAXED);
    __atomic_fetch_and(&g_z.skip[idx / 64], keep, __ATOMIC_RELAXED);
    __atomic_fetch_and(&g_z.hot[idx / 64], keep, __ATOMIC_RELEASE);
    if (g_z.heat) {
        g_z.heat[idx] = 0;
        __atomic_fetch_and(&g_z.nope[idx / 64], keep, __ATOMIC_RELAXED);
        __atomic_store_n(&g_z.until[idx], (uint16_t)__atomic_load_n(&g_z.laps, __ATOMIC_RELAXED),
                         __ATOMIC_RELAXED);
    }
}

void o2n_zram_back_totals(uint64_t *n, uint64_t *ns)
{
    *n = __atomic_load_n(&g_z.back, __ATOMIC_RELAXED);
    *ns = __atomic_load_n(&g_z.back_ns_total, __ATOMIC_RELAXED);
}

bool o2n_zram_on(void)
{
    return g_z.on;
}

void o2n_zram_set_hot_backoff(bool on)
{
    g_z.backoff = on;
}

bool o2n_zram_hot_backoff(void)
{
    return g_z.heat != NULL;
}

bool o2n_zram_candidate(uint64_t idx)
{
    return !__atomic_load_n(&g_o2n_commit.zrec[idx], __ATOMIC_ACQUIRE) &&
           !((__atomic_load_n(&g_z.skip[idx / 64], __ATOMIC_RELAXED) >> (idx % 64)) & 1);
}

static uint32_t pack(uint64_t idx);

uint32_t o2n_zram_prepare(uint64_t addr)
{
    O2nCommit *c = &g_o2n_commit;
    uint64_t size = 1ull << c->shift;
    /* Only plain memory, read through the safe copy: a chunk can be the
       source of the game's MapMemory (thread stacks) or an IPC buffer, both
       NotMapped. A plain read of one faults again and again in the
       exception entry, which holds the user exception slot, and the game
       freezes. */
    if (!o2n_reclaim_ops()->plain(addr, size) ||
        o2n_safe_copy(g_z.buf, (const void *)(uintptr_t)addr, size)) {
        keep_out((addr - c->base) >> c->shift);
        g_z.unread++;
        return 0;
    }
    return pack((addr - c->base) >> c->shift);
}

/* g_z.buf (chunk idx) compressed into g_z.out after a head's room: its size,
   or 0 when it does not compress enough (the chunk is kept out). */
static uint32_t squash(uint64_t idx)
{
    const uint64_t size = 1ull << g_o2n_commit.shift, bit = 1ull << (idx % 64);
    size_t n = o2n_lz4_compress(g_z.buf, size, g_z.out + HEAD, CAP(size), g_z.tab);
    if (n) {
        __atomic_fetch_and(&g_z.hard[idx / 64], ~bit, __ATOMIC_RELAXED);
    } else {
        __atomic_fetch_or(&g_z.hard[idx / 64], bit, __ATOMIC_RELAXED);
        keep_out(idx);
        g_z.small++;
    }
    return (uint32_t)n;
}

/* g_z.buf (chunk idx) compressed into the store: its word, or 0. */
static uint32_t pack(uint64_t idx)
{
    uint32_t n = squash(idx);
    return n ? store_put(g_z.out, n) : 0;
}

/* The supervisor's check before a chunk's memory goes: its copy decodes to
   what is at `at` now. */
static bool copy_right(uint32_t rec, uint64_t at, uint64_t size)
{
    const Copy k = copy_of(rec);
    return o2n_lz4_decompress(copy_data(&k, g_z.out), k.n, g_z.buf, size) == (long)size &&
           memcmp(g_z.buf, (const void *)(uintptr_t)at, size) == 0;
}

/* What a chunk's memory given back for its copy saves. */
static uint64_t saved_by(uint32_t rec, uint64_t size)
{
    const Copy k = copy_of(rec);
    uint64_t saved = size - copy_room(&k);
    g_z.saved += saved;
    return saved;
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

/* After a chunk was marked busy and the fence: whether it may be taken from
   the game now. Still marked mapped (o2n_commit_drop clears the mark before
   it gives the memory back, then waits while the chunk is busy), named by
   no SVC in flight, outside every NVN pool's GPU memory blocks as they are
   now and the one being made (o2n_nvn_gpu_held; outside every pool with
   zram_pools off), outside a block lazy memory maps whole right now, not
   where the exception entry runs a misaligned atomic (o2n/misalign.h), and
   plain read-write (not a range the game protected). */
static bool may_take(uint64_t addr, uint64_t size, uint64_t idx)
{
    O2nCommit *c = &g_o2n_commit;
    if (!((__atomic_load_n(&c->bitmap[idx / 64], __ATOMIC_ACQUIRE) >> (idx % 64)) & 1) ||
        o2n_commit_block_held(c, idx) || o2n_misalign_in(addr, size)) {
        return false;
    }
    Named n = {addr, addr + size, false, true, 0, 0, {0, 0, 0}};
    /* The list could not be read: about every thread, often for a moment
       (no slot, an IPC message), so the chunk stays a candidate. */
    if (!o2n_gate_inflight(named_fn, &n)) {
        g_z.named++;
        g_z.blind++;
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
    bool pool = false;
    if (o2n_nvn_gpu_held(addr, size, &pool) || !o2n_reclaim_ops()->plain(addr, size)) {
        keep_out(idx);
        g_z.held++;
        return false;
    }
    g_z.pool_ok += pool;
    return true;
}

uint64_t o2n_zram_commit_live(uint64_t addr, uint32_t rec)
{
    O2nCommit *c = &g_o2n_commit;
    uint64_t size = 1ull << c->shift, idx = (addr - c->base) >> c->shift;
    if (!rec) {
        return 0;
    }
    uint32_t zero = 0;
    if (o2n_commit_has_holes(c, addr) ||
        !__atomic_compare_exchange_n(&c->zrec[idx], &zero, O2N_ZREC_BUSY, false,
                                     __ATOMIC_SEQ_CST, __ATOMIC_ACQUIRE)) {
        store_free(rec);
        return 0;
    }
    /* Busy first, then the SVCs in flight: a thread that enters the gate
       after this check finds the chunk busy when the gate commits its
       arguments (its slot is written before), and waits for it to come
       back; one that entered before is seen here. */
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    if (!may_take(addr, size, idx)) {
        __atomic_store_n(&c->zrec[idx], 0, __ATOMIC_RELEASE);
        store_free(rec);
        return 0;
    }
    uint32_t rc;
    uint64_t b = o2n_heap_take(addr, size, &rc);
    if (!b) {
        __atomic_store_n(&c->zrec[idx], 0, __ATOMIC_RELEASE);
        store_free(rec);
        keep_out(idx);
        g_z.held++;
        return 0;
    }
    /* Nobody can write it now: the copy must decode to it exactly. */
    if (!copy_right(rec, b, size)) {
        o2n_heap_reshow(addr, size); /* written since its copy was made: in use */
        __atomic_store_n(&c->zrec[idx], 0, __ATOMIC_RELEASE);
        store_free(rec);
        skip_set(idx);
        g_z.changed++;
        return 0;
    }
    if (o2n_commit_svc_unmap(b, size)) {
        o2n_heap_reshow(addr, size);
        __atomic_store_n(&c->zrec[idx], 0, __ATOMIC_RELEASE);
        store_free(rec);
        g_z.failed++;
        return 0;
    }
    uint64_t saved = saved_by(rec, size); /* before a touch may free it */
    __atomic_store_n(&c->zrec[idx], rec, __ATOMIC_RELEASE);
    __atomic_add_fetch(&g_z.now, 1, __ATOMIC_RELAXED);
    g_z.made++;
    g_z.live++;
    return saved;
}

/* Chunk index + 1 of the copy that starts at each reserve page (0: none,
   or one brought back since). Supervisor only. */
static uint64_t g_res[ZRAM_RESERVE_PAGES];

uint64_t o2n_zram_blind(void)
{
    return g_z.blind;
}

bool o2n_zram_in_store(uint64_t addr, uint64_t size)
{
    return g_z.store && addr < g_z.store + g_z.store_size && addr + size > g_z.store;
}

/* Squeeze's way back when it gives up before the chunk's memory went: the
   game is shown into the chunk again. */
static uint64_t squeeze_undo(uint64_t addr, uint64_t size, uint64_t idx)
{
    o2n_heap_reshow(addr, size);
    __atomic_store_n(&g_o2n_commit.zrec[idx], 0, __ATOMIC_RELEASE);
    return 0;
}

/* For a thread waiting for memory, when there may be none left for a copy.
   One chunk start to end: taken off probation (or, with fresh, from the game),
   copied and compressed while busy, its memory given back, and only then
   its copy's store pages mapped (fewer than the chunk's). Room in the
   reserve is claimed before the memory goes, so the copy always has a
   place: the reserve if those pages cannot be mapped (another thread took
   the memory meanwhile). With the reserve full, the store pages are mapped
   first, as a background pass does, and a failure there shows the chunk
   again with nothing lost. Busy from the take to the end: a thread that
   touches it waits about 0.1 ms. Supervisor only, at its own priority.
   The memory saved, or 0. */
/* B of a chunk on probation is plain heap memory, read-write, as
   o2n_zram_probe left it. The supervisor reads it; a part that is not (a
   show from B made by a path that did not take the chunk's word first
   leaves B locked and unreadable; a give-back leaves it unmapped) would
   stop the supervisor. About 2 us. */
static bool b_plain(uint64_t b, uint64_t size)
{
    for (uint64_t a = b; a < b + size;) {
        MemoryInfo mi;
        u32 pi;
        if (R_FAILED(svcQueryMemory(&mi, &pi, a)) || mi.type != MemType_Heap ||
            mi.perm != Perm_Rw || mi.attr != 0 || mi.addr + mi.size <= a) {
            return false;
        }
        a = mi.addr + mi.size;
    }
    return true;
}

/* The steps of a squeeze, for the log: the checks, the game shown out of the
   chunk, the copy, the compression, the chunk's memory back to the kernel,
   the copy into the store. */
typedef enum { SQ_CHECK, SQ_TAKE, SQ_COPY, SQ_PACK, SQ_UNMAP, SQ_STORE, SQ_STEPS } SqStep;
_Static_assert(SQ_STEPS == sizeof(g_z.sq_t) / sizeof(g_z.sq_t[0]), "one sum a step");

uint64_t o2n_zram_squeeze(uint64_t addr, bool fresh)
{
    O2nCommit *c = &g_o2n_commit;
    uint64_t size = 1ull << c->shift, idx = (addr - c->base) >> c->shift;
    uint32_t r = 0;
    uint64_t b;
    bool probe = false;
    u64 t[SQ_STEPS + 1]; /* when each step began, and the end */
    t[SQ_CHECK] = armGetSystemTick();
    if (o2n_commit_has_holes(c, addr)) {
        return 0;
    }
    if (fresh && __atomic_compare_exchange_n(&c->zrec[idx], &r, O2N_ZREC_BUSY, false,
                                             __ATOMIC_SEQ_CST, __ATOMIC_ACQUIRE)) {
        __atomic_thread_fence(__ATOMIC_SEQ_CST); /* as o2n_zram_commit_live */
        uint32_t rc;
        if (!may_take(addr, size, idx)) {
            __atomic_store_n(&c->zrec[idx], 0, __ATOMIC_RELEASE);
            return 0;
        }
        t[SQ_TAKE] = armGetSystemTick();
        if (!(b = o2n_heap_take(addr, size, &rc))) {
            __atomic_store_n(&c->zrec[idx], 0, __ATOMIC_RELEASE);
            keep_out(idx);
            g_z.held++;
            return 0;
        }
    } else {
        /* Off probation only: one touched since is warm (and marked so). */
        r = O2N_ZREC_PROBE;
        if (!__atomic_compare_exchange_n(&c->zrec[idx], &r, O2N_ZREC_BUSY, false,
                                         __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            return 0;
        }
        probe = true;
        __atomic_sub_fetch(&g_z.probing, 1, __ATOMIC_RELAXED);
        b = o2n_heap_b(addr);
        if (!b_plain(b, size)) {
            g_z.b_lost++;
            __atomic_store_n(&c->zrec[idx], 0, __ATOMIC_RELEASE);
            return 0;
        }
        t[SQ_TAKE] = armGetSystemTick();
    }
    /* Nobody can write B now: the game is shown out of it. */
    t[SQ_COPY] = armGetSystemTick();
    memcpy(g_z.buf, (const void *)(uintptr_t)b, size);
    t[SQ_PACK] = armGetSystemTick();
    const uint32_t n = squash(idx);
    if (!n) {
        return squeeze_undo(addr, size, idx);
    }
    const uint32_t pages = (n + HEAD + PAGE - 1) / PAGE;
    uint32_t q = reserve_alloc(pages), rec = 0;
    if (q == UINT32_MAX && !(rec = store_put(g_z.out, n))) {
        return squeeze_undo(addr, size, idx);
    }
    t[SQ_UNMAP] = armGetSystemTick();
    if (o2n_commit_svc_unmap(b, size)) {
        if (rec) {
            store_free(rec);
        } else {
            pages_clear(q, pages);
        }
        g_z.failed++;
        return squeeze_undo(addr, size, idx);
    }
    t[SQ_STORE] = armGetSystemTick();
    if (!rec) {
        /* The chunk's memory is free now: room in the store if it can be
           had, else the reserve's pages. */
        rec = store_put(g_z.out, n);
        if (rec) {
            pages_clear(q, pages);
        } else {
            head_put(g_z.out, n, 0);
            memcpy(page_at(q), g_z.out, n + HEAD);
            __atomic_add_fetch(&g_z.store_pages, pages, __ATOMIC_RELAXED);
            g_res[q - (g_z.npages - ZRAM_RESERVE_PAGES)] = idx + 1;
            g_z.reserved++;
            rec = q + 1;
        }
    }
    uint64_t saved = saved_by(rec, size); /* before a touch may free it */
    __atomic_store_n(&c->zrec[idx], rec, __ATOMIC_RELEASE);
    __atomic_add_fetch(&g_z.now, 1, __ATOMIC_RELAXED);
    g_z.made++;
    g_z.squeezed++;
    g_z.sq_fresh += !probe;
    o2n_commit_oom_freed(c); /* a thread may wait for this memory */
    t[SQ_STEPS] = armGetSystemTick();
    for (int k = 0; k < SQ_STEPS; k++) {
        g_z.sq_t[k] += t[k + 1] - t[k];
    }
    g_z.cold += probe;
    return saved;
}

void o2n_zram_tidy(void)
{
    O2nCommit *c = &g_o2n_commit;
    if (!g_z.on) {
        return;
    }
    for (uint32_t from = 0, p; (p = o2n_ztail_idle(&g_z.tail, &from)) != O2N_ZTAIL_NONE;) {
        o2n_commit_svc_unmap((uint64_t)(uintptr_t)page_at(p), PAGE);
    }
    const uint32_t base = g_z.npages - ZRAM_RESERVE_PAGES;
    for (uint32_t k = 0; k < ZRAM_RESERVE_PAGES; k++) {
        if (!g_res[k]) {
            continue;
        }
        uint64_t idx = g_res[k] - 1;
        uint32_t rec = base + k + 1, r = rec;
        /* Busy while it moves: a touch, a restore or a drop waits. */
        if (!__atomic_compare_exchange_n(&c->zrec[idx], &r, O2N_ZREC_BUSY, false,
                                         __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            if (r != O2N_ZREC_BUSY) {
                g_res[k] = 0; /* brought back or dropped: its pages are free */
            }
            continue;
        }
        const Copy was = copy_of(rec);
        uint32_t to = store_put(page_at(was.page), was.n);
        if (!to) {
            __atomic_store_n(&c->zrec[idx], rec, __ATOMIC_RELEASE);
            return; /* no memory for it now */
        }
        __atomic_store_n(&c->zrec[idx], to, __ATOMIC_RELEASE);
        pages_clear(was.page, was.pages);
        __atomic_sub_fetch(&g_z.store_pages, was.pages, __ATOMIC_RELAXED);
        g_res[k] = 0;
        g_z.tidied++;
    }
}

/* --- Probation (the heap as aliases) ---------------------------------------
   Supervisor only. A chunk on probation has the game shown out of it and
   its memory kept (O2N_ZREC_PROBE); a touch shows it again (warm). Those
   left alone ZRAM_PROBE_NS or more are cold: copied, then their memory is
   given back. The list is in the order they were put on probation. */
#define PROBE_MAX 8192u
static struct {
    uint64_t addr;
    u64 t;
} g_probe[PROBE_MAX];
static uint32_t g_probe_head, g_probe_n;

bool o2n_zram_probe(uint64_t addr)
{
    O2nCommit *c = &g_o2n_commit;
    uint64_t size = 1ull << c->shift, idx = (addr - c->base) >> c->shift;
    uint32_t zero = 0;
    if (g_probe_n >= PROBE_MAX || o2n_commit_has_holes(c, addr) ||
        !__atomic_compare_exchange_n(&c->zrec[idx], &zero, O2N_ZREC_BUSY, false,
                                     __ATOMIC_SEQ_CST, __ATOMIC_ACQUIRE)) {
        return false;
    }
    __atomic_thread_fence(__ATOMIC_SEQ_CST); /* as o2n_zram_commit_live */
    uint32_t rc;
    if (!may_take(addr, size, idx)) {
    } else if (!o2n_heap_take(addr, size, &rc)) {
        keep_out(idx);
        g_z.held++;
    } else {
        g_probe[(g_probe_head + g_probe_n++) % PROBE_MAX].addr = addr;
        g_probe[(g_probe_head + g_probe_n - 1) % PROBE_MAX].t = armGetSystemTick();
        __atomic_add_fetch(&g_z.probing, 1, __ATOMIC_RELAXED);
        g_z.probed++;
        __atomic_store_n(&c->zrec[idx], O2N_ZREC_PROBE, __ATOMIC_RELEASE);
        return true;
    }
    __atomic_store_n(&c->zrec[idx], 0, __ATOMIC_RELEASE);
    return false;
}

uint32_t o2n_zram_cold(uint64_t *addrs, uint32_t max, uint64_t min_age_ns)
{
    O2nCommit *c = &g_o2n_commit;
    u64 now = armGetSystemTick();
    uint32_t k = 0;
    while (g_probe_n && k < max) {
        uint64_t a = g_probe[g_probe_head].addr;
        if (armTicksToNs(now - g_probe[g_probe_head].t) < min_age_ns) {
            break;
        }
        g_probe_head = (g_probe_head + 1) % PROBE_MAX;
        g_probe_n--;
        uint64_t idx = (a - c->base) >> c->shift;
        if (__atomic_load_n(&c->zrec[idx], __ATOMIC_ACQUIRE) == O2N_ZREC_PROBE) {
            addrs[k++] = a; /* else warm or dropped meanwhile */
        }
    }
    return k;
}

bool o2n_zram_copy_cold(uint64_t addr)
{
    O2nCommit *c = &g_o2n_commit;
    uint64_t size = 1ull << c->shift, idx = (addr - c->base) >> c->shift;
    /* Busy while its memory is read: it cannot be shown again (a touch
       waits) nor given back (a drop waits), so the read never faults; the
       supervisor must not fault, a thread waiting for memory may hold the
       exception entry. About 10 us. */
    uint32_t r = O2N_ZREC_PROBE;
    if (!__atomic_compare_exchange_n(&c->zrec[idx], &r, O2N_ZREC_BUSY, false, __ATOMIC_ACQ_REL,
                                     __ATOMIC_ACQUIRE)) {
        return false;
    }
    uint64_t b = o2n_heap_b(addr);
    if (!b_plain(b, size)) {
        g_z.b_lost++;
        __atomic_sub_fetch(&g_z.probing, 1, __ATOMIC_RELAXED);
        __atomic_store_n(&c->zrec[idx], 0, __ATOMIC_RELEASE);
        return false;
    }
    memcpy(g_z.buf, (const void *)(uintptr_t)b, size);
    __atomic_store_n(&c->zrec[idx], O2N_ZREC_PROBE, __ATOMIC_RELEASE);
    return true;
}

uint32_t o2n_zram_pack_copied(uint64_t addr)
{
    O2nCommit *c = &g_o2n_commit;
    return pack((addr - c->base) >> c->shift);
}

uint64_t o2n_zram_evict(uint64_t addr, uint32_t rec)
{
    O2nCommit *c = &g_o2n_commit;
    uint64_t size = 1ull << c->shift, idx = (addr - c->base) >> c->shift;
    /* Still on probation: nobody has touched it since it was put there,
       and only this thread puts chunks there, so the copy is exact. */
    uint32_t r = O2N_ZREC_PROBE;
    if (!__atomic_compare_exchange_n(&c->zrec[idx], &r, O2N_ZREC_BUSY, false, __ATOMIC_ACQ_REL,
                                     __ATOMIC_ACQUIRE)) {
        o2n_zram_forget(rec);
        return 0;
    }
    __atomic_sub_fetch(&g_z.probing, 1, __ATOMIC_RELAXED);
    if (!rec || o2n_commit_svc_unmap(o2n_heap_b(addr), size)) {
        /* Does not compress, store full, or the unmap failed: shown again. */
        g_z.failed += rec != 0;
        o2n_zram_forget(rec);
        o2n_heap_reshow(addr, size);
        __atomic_store_n(&c->zrec[idx], 0, __ATOMIC_RELEASE);
        return 0;
    }
    uint64_t saved = saved_by(rec, size); /* before a touch may free it */
    __atomic_store_n(&c->zrec[idx], rec, __ATOMIC_RELEASE);
    __atomic_add_fetch(&g_z.now, 1, __ATOMIC_RELAXED);
    g_z.made++;
    g_z.cold++;
    return saved;
}

uint32_t o2n_zram_probing(void)
{
    return __atomic_load_n(&g_z.probing, __ATOMIC_RELAXED);
}

void o2n_zram_forget(uint32_t rec)
{
    if (rec) {
        store_free(rec);
    }
}

uint64_t o2n_zram_commit(uint64_t addr, uint32_t rec, const O2nReclaimOps *ops)
{
    O2nCommit *c = &g_o2n_commit;
    uint64_t size = 1ull << c->shift, idx = (addr - c->base) >> c->shift;
    if (!rec) {
        return 0;
    }
    if (__atomic_load_n(&c->zrec[idx], __ATOMIC_ACQUIRE) || o2n_commit_has_holes(c, addr) ||
        !ops->plain(addr, size) || ops->protect(addr, size, false)) {
        store_free(rec);
        return 0;
    }
    if (!copy_right(rec, addr, size)) {
        ops->protect(addr, size, true); /* written since its copy was made: in use */
        store_free(rec);
        skip_set(idx);
        g_z.changed++;
        return 0;
    }
    /* Busy while it is unmapped: a fault meanwhile waits instead of mapping
       a fresh chunk. A chunk without its mark is being given back by a thread
       that clears the mark first and looks for a copy after the same fence
       (o2n_commit_drop, o2n_commit_drop_range); a paused one may be past that
       look and would leave a copy behind. A paused thread that maps the
       chunk's whole block would map fresh pages under the copy. */
    __atomic_store_n(&c->zrec[idx], O2N_ZREC_BUSY, __ATOMIC_RELEASE);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    if (!o2n_commit_mapped(c, addr) || o2n_commit_block_held(c, idx) ||
        ops->unmap(addr, size)) {
        __atomic_store_n(&c->zrec[idx], 0, __ATOMIC_RELEASE);
        ops->protect(addr, size, true);
        store_free(rec);
        g_z.failed++;
        return 0;
    }
    uint64_t saved = saved_by(rec, size); /* before a touch may free it */
    __atomic_store_n(&c->zrec[idx], rec, __ATOMIC_RELEASE);
    __atomic_add_fetch(&g_z.now, 1, __ATOMIC_RELAXED);
    g_z.made++;
    return saved;
}

void o2n_zram_log_recent(uint64_t now)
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

bool o2n_zram_hot_before(uint64_t idx)
{
    return g_z.heat && g_z.heat[idx];
}

/* The laps until the first chunk kept out because the game uses it may go
   again (1 at least; 0: there is none). */
static uint32_t laps_to_first(size_t words)
{
    const uint16_t now = (uint16_t)__atomic_load_n(&g_z.laps, __ATOMIC_RELAXED);
    uint32_t first = UINT32_MAX;
    for (size_t k = 0; k < words && first > 1; k++) {
        for (uint64_t w = __atomic_load_n(&g_z.hot[k], __ATOMIC_ACQUIRE) &
                          ~__atomic_load_n(&g_z.nope[k], __ATOMIC_RELAXED);
             w; w &= w - 1) {
            const uint32_t b = (uint32_t)__builtin_ctzll(w);
            const uint16_t left =
                o2n_zheat_left(__atomic_load_n(&g_z.until[k * 64 + b], __ATOMIC_RELAXED), now);
            first = left < first ? left : first;
        }
    }
    return first == UINT32_MAX ? 0 : first ? first : 1;
}

void o2n_zram_lap(bool waiting, bool next)
{
    O2nCommit *c = &g_o2n_commit;
    size_t words = o2n_commit_bitmap_words(c->cap, c->shift);
    const uint32_t first = next && g_z.heat ? laps_to_first(words) : 1;
    __atomic_add_fetch(&g_z.laps, first ? first : 1, __ATOMIC_RELAXED);
    if (g_z.heat) {
        /* Each hot chunk goes again at its own lap; bits set meanwhile by
           the exception entry stay (only the ended ones are cleared). Those
           that do not compress or could not be taken go again by the clock,
           and not for a waiting thread, unless nothing else is left (then
           once a second at most: trying them all takes half of one). */
        const u64 t = armGetSystemTick();
        const uint64_t since = armTicksToNs(t - g_z.nope_t);
        const bool nope = first ? !waiting && since >= ZRAM_NOPE_NS : since >= ZRAM_NOPE_LAST_NS;
        if (nope) {
            g_z.nope_t = t;
        }
        uint16_t now = (uint16_t)g_z.laps;
        for (size_t k = 0; k < words; k++) {
            uint64_t w = __atomic_load_n(&g_z.hot[k], __ATOMIC_ACQUIRE), end = 0;
            while (w) {
                uint32_t b = (uint32_t)__builtin_ctzll(w);
                w &= w - 1;
                if ((__atomic_load_n(&g_z.nope[k], __ATOMIC_RELAXED) >> b) & 1) {
                    end |= (uint64_t)nope << b;
                    continue;
                }
                uint16_t u = __atomic_load_n(&g_z.until[k * 64 + b], __ATOMIC_RELAXED);
                if (!o2n_zheat_left(u, now)) {
                    end |= 1ull << b;
                }
            }
            if (end) {
                __atomic_fetch_and(&g_z.hot[k], ~end, __ATOMIC_ACQ_REL);
                const uint64_t tried =
                    __atomic_fetch_and(&g_z.nope[k], ~end, __ATOMIC_ACQ_REL) & end;
                /* The exception entry may have given one of them a new time
                   out between the read above and the clear: set it again. */
                uint64_t back = 0;
                for (uint64_t e = end & ~tried; e;) {
                    uint32_t b = (uint32_t)__builtin_ctzll(e);
                    e &= e - 1;
                    uint16_t u = __atomic_load_n(&g_z.until[k * 64 + b], __ATOMIC_RELAXED);
                    if (o2n_zheat_left(u, now)) {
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

/* The slots for restores outside the entry, as many as there is memory for. */
static void out_start(void)
{
    uint32_t n = 0;
    for (; n < O2N_ZOUT_SLOTS; n++) {
        uint8_t *s = memalign(16, ZSTACK);
        if (!s) {
            break;
        }
        g_o2n_zout[n].stack = (uint64_t)(uintptr_t)s + ZSTACK;
    }
    __atomic_store_n(&g_o2n_zout_n, n, __ATOMIC_RELEASE);
    O2N_INFO("RAM compression: up to %u threads bring chunks back at the same time", n);
}

bool o2n_zram_start(void)
{
    O2nCommit *c = &g_o2n_commit;
    uint64_t side = g_o2n_gate.lazy_side;
    if (!c->enabled || !side || c->shift > 16 || !o2n_commit_safe_reads()) {
        O2N_ERR("RAM compression: off (needs lazy memory with its side range, chunks of at "
                "most 64 KiB and the safe copy)");
        return false;
    }
    uint64_t store_size = O2N_ZRAM_STORE_SIZE, base = 0;
    for (; store_size >= O2N_ZRAM_STORE_SIZE_MIN; store_size /= 2) {
        MemoryInfo mi;
        u32 pi;
        base = side - store_size;
        if (base > g_o2n_gate.lazy_alias && R_SUCCEEDED(svcQueryMemory(&mi, &pi, base)) &&
            mi.type == MemType_Unmapped && mi.addr + mi.size >= side) {
            break;
        }
    }
    if (store_size < O2N_ZRAM_STORE_SIZE_MIN) {
        O2N_ERR("RAM compression: off (no room for its store below the side range)");
        return false;
    }
    size_t words = o2n_commit_bitmap_words(c->cap, c->shift);
    uint64_t chunks = c->cap >> c->shift, size = 1ull << c->shift;
    g_z.npages = (uint32_t)(store_size / PAGE);
    uint32_t *zrec = calloc(chunks, sizeof(uint32_t));
    g_z.skip = calloc(words, sizeof(uint64_t));
    g_z.was = calloc(words, sizeof(uint64_t));
    g_z.hot = calloc(words, sizeof(uint64_t));
    g_z.hard = calloc(words, sizeof(uint64_t));
    if (g_z.backoff) {
        g_z.heat = calloc(words * 64, sizeof(uint8_t));
        g_z.until = calloc(words * 64, sizeof(uint16_t));
        g_z.nope = calloc(words, sizeof(uint64_t));
        if (!g_z.heat || !g_z.until || !g_z.nope) {
            free(g_z.heat);
            free(g_z.until);
            free(g_z.nope);
            g_z.heat = NULL;
            g_z.until = NULL;
            O2N_ERR("RAM compression: no memory for the backoff's %lu KiB; zram_hot_backoff off",
                    (unsigned long)(words * 64 * 3 / 1024));
        }
    }
    g_z.pages = calloc(g_z.npages / 64, sizeof(uint64_t));
    g_z.buf = malloc(size);
    /* the decode buffer of the page-by-page restore (no aliases) */
    g_z.ibuf = o2n_heap_alias_on() ? NULL : malloc(size);
    g_z.out = malloc(size + 16);
    for (uint32_t i = 0; i < ZRAM_JOINS; i++) {
        g_z.join[i] = malloc(CAP(size));
    }
    uint8_t *used = malloc(TAIL_PAGES);
    uint64_t *mapped = malloc(TAIL_PAGES / 8);
    g_z.tab = malloc(sizeof(uint16_t) << O2N_LZ4_HASH_LOG);
    uint8_t *stack = memalign(16, ZSTACK);
    virtmemLock();
    VirtmemReservation *rv = virtmemAddReservation((void *)(uintptr_t)base, store_size);
    virtmemUnlock();
    if (!zrec || !g_z.skip || !g_z.was || !g_z.hot || !g_z.hard || !g_z.pages || !g_z.buf ||
        (!g_z.ibuf && !o2n_heap_alias_on()) || !g_z.out || !g_z.join[0] || !used || !mapped ||
        !g_z.tab || !stack || !rv) {
        O2N_ERR("RAM compression: off (no memory for its bookkeeping, or the store's range "
                "could not be reserved)");
        return false;
    }
    g_z.store = base;
    g_z.store_size = store_size;
    g_o2n_gate.lazy_store = base;
    o2n_ztail_init(&g_z.tail, used, mapped, TAIL_PAGES);
    uint32_t rp = g_z.npages - ZRAM_RESERVE_PAGES;
    uint32_t rrc = o2n_commit_svc_map(base + (uint64_t)rp * PAGE, (uint64_t)ZRAM_RESERVE_PAGES * PAGE);
    if (rrc) {
        O2N_ERR("RAM compression: off (its reserve could not be mapped: 0x%x)", rrc);
        return false;
    }
    g_o2n_zstack_top = (uint64_t)(uintptr_t)stack + ZSTACK;
    if (!g_z.serial && o2n_heap_alias_on()) {
        out_start();
    }
    c->zin = zin;
    c->zdrop = zdrop;
    c->zfresh = zfresh;
    __atomic_store_n(&c->zrec, zrec, __ATOMIC_RELEASE);
    g_z.on = true;
    O2N_INFO("RAM compression: on; store 0x%lx+0x%lx, %lu KiB of bookkeeping", (unsigned long)base,
             (unsigned long)store_size,
             (unsigned long)((chunks * 4 + words * 32 + g_z.npages / 8 + TAIL_PAGES / 8 * 9 +
                              4 * size + ZSTACK) >> 10));
    return true;
}

/* The self-test's contents: a pattern alone, whose copy is less than a page,
   and one after 13 KiB that do not compress, whose copy has whole pages and a
   tail. */
static uint64_t pattern(uint64_t i, bool noise)
{
    return noise && i < 1700 ? (i + 1) * 0x9e3779b97f4a7c15ull : (i % 61) * 0x0101010101010101ull;
}

/* The heap's first chunk filled, compressed and given back, then read (the
   exception entry brings it back); compressed again after a write the check
   must catch (the chunk stays and is writable); compressed again and
   released (its copy is freed). */
static bool self_test(bool noise)
{
    O2nCommit *c = &g_o2n_commit;
    const O2nReclaimOps *ops = o2n_reclaim_ops();
    uint64_t size = 1ull << c->shift, base = c->base, n = size / 8;
    volatile uint64_t *w = (volatile uint64_t *)(uintptr_t)base;
    uint64_t saved = 0, again = 1, last = 1, bad = 0, back = g_z.back, changed = g_z.changed;
    MemoryInfo mi = {0};
    u32 pi;
    __atomic_store_n(&c->limit, size, __ATOMIC_RELEASE);
    bool ok = o2n_commit_range(c, base, size) == 0;
    if (ok) {
        for (uint64_t i = 0; i < n; i++) {
            w[i] = pattern(i, noise);
        }
        saved = o2n_zram_commit(base, o2n_zram_prepare(base), ops);
        svcQueryMemory(&mi, &pi, base);
        for (uint64_t i = 0; i < n; i++) {
            bad += w[i] != pattern(i, noise); /* the first read faults */
        }
        uint32_t rec = o2n_zram_prepare(base);
        w[7] = 1; /* after the copy: the check must see it */
        again = o2n_zram_commit(base, rec, ops);
        w[8] = 2; /* still mapped and writable */
        last = o2n_zram_commit(base, o2n_zram_prepare(base), ops);
    }
    __atomic_store_n(&c->limit, 0, __ATOMIC_RELEASE);
    o2n_commit_release(c, o2n_heap_unmap);
    o2n_zram_tidy();
    const uint64_t left = g_z.store_pages + g_z.tail.nmapped;
    ok = ok && saved && mi.type == MemType_Unmapped && !bad && g_z.back == back + 1 && !again &&
         g_z.changed == changed + 1 && last && g_z.now == 0 && !left;
    O2N_INFO("RAM compression self-test: given back %lu of %lu bytes (then state 0x%x), read back "
             "with %lu words wrong in %lu us; a write after the copy %s; released with %lu "
             "chunks and %lu store pages left -> %s",
             (unsigned long)saved, (unsigned long)size, mi.type, (unsigned long)bad,
             (unsigned long)(g_z.back_ns_max / 1000), again ? "MISSED" : "caught",
             (unsigned long)g_z.now, (unsigned long)left, ok ? "ok" : "FAILED");
    return ok;
}

/* Diagnostics, at boot with the heap still empty. Everything is undone; a
   failure turns compression off. A broken entry stops the boot here (the
   summary says so). */
void o2n_zram_self_test(void)
{
    O2nCommit *c = &g_o2n_commit;
    if (!g_z.on || c->limit) {
        O2N_INFO("RAM compression self-test: skipped (limit 0x%lx)", (unsigned long)c->limit);
        return;
    }
    o2n_summary_write("Stopped in the RAM compression self-test at boot (a read of a compressed "
                      "chunk did not resume). See last.log.");
    O2N_INFO("RAM compression self-test: on 0x%lx (if the log ends here, the exception entry "
             "does not bring a compressed chunk back)",
             (unsigned long)c->base);
    o2n_logfile_pump();
    g_z.on = self_test(false) && self_test(true);
    g_z.made = g_z.back = g_z.changed = g_z.saved = g_z.back_ns_max = g_z.back_ns_total = 0;
    g_z.cursor = 0;
    o2n_zram_lap(false, false);
    g_z.outside = g_z.waited = 0;
    memset(g_z.back_t, 0, sizeof(g_z.back_t));
    g_z.again = g_z.laps = g_z.touched = g_nrecent = 0;
    g_z.seen_far = g_o2n_commit.repeat_far;
    memset(g_z.was, 0, o2n_commit_bitmap_words(g_o2n_commit.cap, g_o2n_commit.shift) * 8);
}

static uint32_t taken_out(uint64_t *left, uint64_t these)
{
    these &= *left;
    *left &= ~these;
    return (uint32_t)__builtin_popcountll(these);
}

void o2n_zram_census(const uint64_t *gpu, O2nZramCensus *out)
{
    const O2nCommit *c = &g_o2n_commit;
    const size_t words = o2n_commit_bitmap_words(c->cap, c->shift);
    memset(out, 0, sizeof(*out));
    for (size_t k = 0; g_z.on && k < words; k++) {
        uint64_t w = __atomic_load_n(&c->bitmap[k], __ATOMIC_RELAXED), copy = 0, busy = 0;
        out->all += (uint32_t)__builtin_popcountll(w);
        for (uint64_t m = w; m; m &= m - 1) {
            const uint32_t b = (uint32_t)__builtin_ctzll(m);
            const uint32_t r = __atomic_load_n(&c->zrec[k * 64 + b], __ATOMIC_RELAXED);
            const bool other = r == O2N_ZREC_BUSY || r == O2N_ZREC_PROBE;
            copy |= (uint64_t)(r && !other) << b;
            busy |= (uint64_t)other << b;
        }
        const uint64_t hot = __atomic_load_n(&g_z.hot[k], __ATOMIC_RELAXED);
        out->packed += taken_out(&w, copy);
        out->probing += taken_out(&w, busy);
        out->gpu += taken_out(&w, gpu ? gpu[k] : 0);
        out->holes += taken_out(&w, c->holes ? __atomic_load_n(&c->holes[k], __ATOMIC_RELAXED) : 0);
        out->hard += taken_out(&w, hot & __atomic_load_n(&g_z.hard[k], __ATOMIC_RELAXED));
        out->used += taken_out(&w, hot & __atomic_load_n(&g_z.was[k], __ATOMIC_RELAXED));
        out->held += taken_out(&w, hot);
        out->lap += taken_out(&w, __atomic_load_n(&g_z.skip[k], __ATOMIC_RELAXED));
        out->left += (uint32_t)__builtin_popcountll(w);
    }
}

void o2n_zram_each_held(const uint64_t *gpu, void (*fn)(void *ctx, uint64_t addr, uint64_t size),
                        void *ctx)
{
    const O2nCommit *c = &g_o2n_commit;
    const size_t words = o2n_commit_bitmap_words(c->cap, c->shift);
    for (size_t k = 0; g_z.on && k < words; k++) {
        /* As the census counts them. */
        uint64_t w = __atomic_load_n(&c->bitmap[k], __ATOMIC_RELAXED) &
                     __atomic_load_n(&g_z.hot[k], __ATOMIC_RELAXED) &
                     ~__atomic_load_n(&g_z.hard[k], __ATOMIC_RELAXED) &
                     ~__atomic_load_n(&g_z.was[k], __ATOMIC_RELAXED) & ~(gpu ? gpu[k] : 0) &
                     ~(c->holes ? __atomic_load_n(&c->holes[k], __ATOMIC_RELAXED) : 0);
        for (; w; w &= w - 1) {
            const uint64_t idx = k * 64 + (uint64_t)__builtin_ctzll(w);
            if (!__atomic_load_n(&c->zrec[idx], __ATOMIC_RELAXED)) {
                fn(ctx, c->base + (idx << c->shift), 1ull << c->shift);
            }
        }
    }
}

void o2n_zram_log_status(bool final)
{
    if (!g_z.on || (!g_z.made && !g_z.unread && !final)) {
        return;
    }
    O2N_INFO_LONG("RAM compression: %lu chunks compressed now in %lu KiB of store (%lu of it pages "
             "that copies share); %lu made in all "
             "(%lu MiB saved at the time), %lu brought back (%lu of them not for the first time; "
             "longest %lu us, %lu us on average; about %lu touched by another thread "
             "meanwhile); %lu laps; "
             "left: %lu that do not compress, %lu not plain memory, %lu written meanwhile, %lu "
             "store full, %lu failed; %lu copies bad; %lu given back without a pause (%lu "
             "named by SVCs, %lu held); %lu taken in NVN pools outside GPU blocks; probation: %lu put on it, %lu came back warm, %lu given "
             "back cold, %u on it now, %lu shown again under it; maps left to RAM compression %lu; "
             "restores at most %u a second, %u holds; squeezed for a "
             "thread waiting for memory %lu (%lu of them in the reserve, %lu moved out of it since)%s",
             (unsigned long)g_z.now,
             (unsigned long)((g_z.store_pages + g_z.tail.nmapped) * PAGE >> 10),
             (unsigned long)((uint64_t)g_z.tail.nmapped * PAGE >> 10),
             (unsigned long)g_z.made, (unsigned long)(g_z.saved >> 20), (unsigned long)g_z.back,
             (unsigned long)g_z.again, (unsigned long)(g_z.back_ns_max / 1000),
             (unsigned long)(g_z.back ? g_z.back_ns_total / g_z.back / 1000 : 0),
             (unsigned long)g_z.touched, (unsigned long)g_z.laps, (unsigned long)g_z.small,
             (unsigned long)g_z.unread,
             (unsigned long)g_z.changed,
             (unsigned long)g_z.full, (unsigned long)g_z.failed, (unsigned long)g_z.bad,
             (unsigned long)g_z.live, (unsigned long)g_z.named, (unsigned long)g_z.held,
             (unsigned long)g_z.pool_ok, (unsigned long)g_z.probed, (unsigned long)g_z.warm, (unsigned long)g_z.cold,
             g_z.probing, (unsigned long)g_z.b_lost,
             (unsigned long)__atomic_load_n(&g_o2n_commit.map_again, __ATOMIC_RELAXED),
             g_z.rate_max, g_z.holds, (unsigned long)g_z.squeezed,
             (unsigned long)g_z.reserved, (unsigned long)g_z.tidied, final ? "; final" : "");
    if (g_z.back && g_z.back_t[1]) {
        uint64_t us[4];
        for (int k = 0; k < 4; k++) {
            us[k] = armTicksToNs(g_z.back_t[k]) / g_z.back / 1000;
        }
        O2N_INFO("RAM compression: a chunk brought back took, us on average: memory %lu, decoded "
                 "%lu, shown %lu, its copy freed %lu; %lu of %lu outside the exception entry, %lu "
                 "waits for one another thread had",
                 (unsigned long)us[0], (unsigned long)us[1], (unsigned long)us[2],
                 (unsigned long)us[3], (unsigned long)g_z.outside, (unsigned long)g_z.back,
                 (unsigned long)g_z.waited);
    }
    if (g_z.squeezed) {
        uint64_t us[SQ_STEPS], all = 0;
        for (int k = 0; k < SQ_STEPS; k++) {
            us[k] = armTicksToNs(g_z.sq_t[k]) / g_z.squeezed / 1000;
            all += armTicksToNs(g_z.sq_t[k]);
        }
        O2N_INFO("RAM compression: a chunk squeezed took %lu us on average: checks %lu, taken from "
                 "the game %lu (%lu of %lu), copied %lu, compressed %lu, memory back %lu, stored "
                 "%lu",
                 (unsigned long)(all / g_z.squeezed / 1000), (unsigned long)us[SQ_CHECK],
                 (unsigned long)us[SQ_TAKE], (unsigned long)g_z.sq_fresh,
                 (unsigned long)g_z.squeezed, (unsigned long)us[SQ_COPY],
                 (unsigned long)us[SQ_PACK], (unsigned long)us[SQ_UNMAP],
                 (unsigned long)us[SQ_STORE]);
    }
    if (g_z.heat) {
        /* Chunks out now by level (o2n/zheat.h): 0 came back once, or does
           not compress or could not be taken. */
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
        O2N_INFO("RAM compression: chunks out now by backoff level (0: back once, or useless): "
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
