/*
 * The SD card's reads against the pack store's writes to it (memory_pack_card,
 * o2n/packcard.h).
 *
 * The card serves one command at a time. A read that comes while the store
 * writes waits for the write in flight: EVT216's console log has single reads of
 * 0.5 to 1 s while the store was written in runs of 2 MiB during a scene's load,
 * and shader loads of 371 and 484 ms that were all reading. So a run is written
 * in pieces (memory_pack_card_piece_kib), and before each piece, including the first,
 * the writer waits while reads are in flight, a short time at most: a read then
 * waits behind one piece, not behind the whole run.
 *
 * The reads counted: the store's own (packed chunks back from the card, on the
 * thread that needs them, the exception entry's included), the shader pack's
 * (the graphics service thread and the shader prefetch) and the RomFS image's
 * (the game's file reads). Each read notes whether a store write was in flight
 * when it began, so the frame pacing lines tell how long reads waited behind
 * writes and how long reads took in all. It also notes whether a write of the
 * runtime's own files (the log, the shader lists) was in flight, or a store
 * piece or such a write had ended in the second before: the SD status line
 * ("SD card:", src/runtime/boot.c) gives the longest read of each class, so a
 * run shows whether the card's slow reads follow its writes.
 *
 * Portable (tested on the host, tests/cardq.c); the counters are in
 * src/runtime/reclaim.c, read and written with atomics only (general
 * registers: the exception entry counts its reads too).
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#ifdef __SWITCH__
#include <switch/arm/counter.h>
#endif

enum { O2N_CARDQ_PACK, O2N_CARDQ_SHADER, O2N_CARDQ_ROMFS, O2N_CARDQ_KINDS };

/* memory_pack_card_piece_kib: its default, and the limits of the switch. */
#define O2N_CARDQ_PIECE_KIB 128u
#define O2N_CARDQ_PIECE_MIN_KIB 64u
#define O2N_CARDQ_PIECE_MAX_KIB 2048u
/* Background reads get a short pause per piece. Demand reads and their
   quiet tail can use the remaining budget of the entire write transaction. */
#define O2N_CARDQ_STEP_NS 250000ull
#define O2N_CARDQ_PAUSE_NS 2000000ull
#define O2N_CARDQ_RUN_PAUSE_NS 100000000ull
#define O2N_CARDQ_URGENT_PAUSE_NS 20000000ull

/* Where a read stood against the runtime's SD writes when it began (the bits
   o2n_cardq_begin gives): a store piece in flight, a write of the runtime's own
   files in flight (the log, the shader lists: o2n_cardq_file_begin), a store
   piece or a file write that ended less than O2N_CARDQ_AFTER_TICKS before. */
#define O2N_CARDQ_IN_STORE 1u
#define O2N_CARDQ_IN_FILE 2u
#define O2N_CARDQ_AFTER_STORE 4u
#define O2N_CARDQ_AFTER_FILE 8u
/* The system counter's rate on the console (armGetSystemTick), and the
   "after" window: 1 s. */
#define O2N_CARDQ_TICK_HZ 19200000ull
#define O2N_CARDQ_BURST_TICKS (O2N_CARDQ_TICK_HZ * 10 / 1000)
#define O2N_CARDQ_QUIET_TICKS (O2N_CARDQ_TICK_HZ * 2 / 1000)
#define O2N_CARDQ_AFTER_TICKS O2N_CARDQ_TICK_HZ
/* The classes the reads are counted in, the first that applies. */
enum {
    O2N_CARDQ_NEAR_STORE,       /* a store piece in flight */
    O2N_CARDQ_NEAR_FILE,        /* a log or list write (or fsync) in flight */
    O2N_CARDQ_NEAR_AFTER_STORE, /* within 1 s after a store piece */
    O2N_CARDQ_NEAR_AFTER_FILE,  /* within 1 s after a file write */
    O2N_CARDQ_NEAR_CLEAR,       /* none of those */
    O2N_CARDQ_NEARS
};

typedef struct {
    uint32_t readers; /* reads in flight, every kind */
    uint32_t sync_readers; /* blocking RomFS and shader I/O only */
    uint32_t writing; /* 1 while a piece of a store write is in flight */
    uint32_t file_writing; /* number of log and list writes in flight */
    uint64_t reads[O2N_CARDQ_KINDS], read_ticks[O2N_CARDQ_KINDS];
    /* Reads that began while a store write was in flight, and their ticks. */
    uint64_t behind[O2N_CARDQ_KINDS], behind_ticks[O2N_CARDQ_KINDS];
    /* The longest read that began behind a write since the frame pacing last
       took it (ticks). */
    uint64_t behind_max;
    /* Store writes: pieces written, their ticks, pauses for readers and their
       ticks, pauses that ended at a limit under read pressure. */
    uint64_t pieces, piece_ticks, pauses, pause_ticks, pause_cut;
    /* When the last store piece and the last file write ended (ticks, 0: none
       yet). */
    uint64_t store_end, file_end;
    uint64_t slow_demand_tick; /* Last lock wait >= 32 ms, independent of interval stats. */
    uint64_t slow_write_tick; /* Last swap write or flush that held the file for >= 12 ms. */
    uint64_t demand_end; /* Last swap demand completion in ticks, 0 until the first. */
    /* Reads of every kind by class (O2N_CARDQ_NEAR_*): count, ticks, and the
       longest since the SD status line last took it. */
    uint64_t near_reads[O2N_CARDQ_NEARS], near_ticks[O2N_CARDQ_NEARS];
    uint64_t near_max[O2N_CARDQ_NEARS];
    uint64_t read_end, burst_end; /* Demand and blocking file I/O completions. */
} O2nCardQ;

/* The run's counters (src/runtime/reclaim.c). */
extern O2nCardQ g_o2n_cardq;

/* Separate from read timing, which can include cache hits, shader
   inflation and prefetch. Count only the blocking I/O itself. */
static inline void o2n_cardq_sync_begin(O2nCardQ *q)
{
    __atomic_add_fetch(&q->sync_readers, 1u, __ATOMIC_ACQ_REL);
}

/* A read begins at tick now: O2N_CARDQ_IN_STORE and the other bits above. */
static inline uint32_t o2n_cardq_begin(O2nCardQ *q, uint64_t now)
{
    __atomic_add_fetch(&q->readers, 1u, __ATOMIC_ACQ_REL);
    uint32_t b = __atomic_load_n(&q->writing, __ATOMIC_ACQUIRE) ? O2N_CARDQ_IN_STORE : 0u;
    b |= __atomic_load_n(&q->file_writing, __ATOMIC_ACQUIRE) ? O2N_CARDQ_IN_FILE : 0u;
    const uint64_t se = __atomic_load_n(&q->store_end, __ATOMIC_RELAXED);
    const uint64_t fe = __atomic_load_n(&q->file_end, __ATOMIC_RELAXED);
    b |= se && now >= se && now - se < O2N_CARDQ_AFTER_TICKS ? O2N_CARDQ_AFTER_STORE : 0u;
    b |= fe && now >= fe && now - fe < O2N_CARDQ_AFTER_TICKS ? O2N_CARDQ_AFTER_FILE : 0u;
    return b;
}

/* The class of a read that began with bits b. */
static inline uint32_t o2n_cardq_near(uint32_t b)
{
    return b & O2N_CARDQ_IN_STORE      ? O2N_CARDQ_NEAR_STORE
           : b & O2N_CARDQ_IN_FILE     ? O2N_CARDQ_NEAR_FILE
           : b & O2N_CARDQ_AFTER_STORE ? O2N_CARDQ_NEAR_AFTER_STORE
           : b & O2N_CARDQ_AFTER_FILE  ? O2N_CARDQ_NEAR_AFTER_FILE
                                       : O2N_CARDQ_NEAR_CLEAR;
}

static inline void o2n_cardq_max(uint64_t *m, uint64_t v)
{
    uint64_t was = __atomic_load_n(m, __ATOMIC_RELAXED);
    while (v > was &&
           !__atomic_compare_exchange_n(m, &was, v, true, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
    }
}

/* Publish before dropping the active-reader count. Concurrent completions
   can arrive in reverse timestamp order, so keep both clocks monotonic. */
static inline void o2n_cardq_read_completed(O2nCardQ *q, uint64_t now)
{
    uint64_t last = __atomic_load_n(&q->read_end, __ATOMIC_RELAXED);
    while (last < now && !__atomic_compare_exchange_n(&q->read_end, &last, now, true,
                                                       __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
    }
    uint64_t end = last > now ? last : now;
    if (last && (end - (last > now ? now : last)) <= O2N_CARDQ_BURST_TICKS) {
        o2n_cardq_max(&q->burst_end, end);
    }
}

static inline void o2n_cardq_sync_end_at(O2nCardQ *q, uint64_t now)
{
    if (now) {
        o2n_cardq_read_completed(q, now);
    }
    __atomic_sub_fetch(&q->sync_readers, 1u, __ATOMIC_ACQ_REL);
}

static inline void o2n_cardq_sync_end(O2nCardQ *q)
{
#ifdef __SWITCH__
    o2n_cardq_sync_end_at(q, armGetSystemTick());
#else
    o2n_cardq_sync_end_at(q, 0);
#endif
}

/* The read of kind that began with behind (o2n_cardq_begin) ended, ticks after. */
static inline void o2n_cardq_end(O2nCardQ *q, uint32_t kind, uint32_t behind, uint64_t ticks)
{
    __atomic_sub_fetch(&q->readers, 1u, __ATOMIC_ACQ_REL);
    if (kind >= O2N_CARDQ_KINDS) {
        return;
    }
    __atomic_add_fetch(&q->reads[kind], 1u, __ATOMIC_RELAXED);
    __atomic_add_fetch(&q->read_ticks[kind], ticks, __ATOMIC_RELAXED);
    const uint32_t c = o2n_cardq_near(behind);
    __atomic_add_fetch(&q->near_reads[c], 1u, __ATOMIC_RELAXED);
    __atomic_add_fetch(&q->near_ticks[c], ticks, __ATOMIC_RELAXED);
    o2n_cardq_max(&q->near_max[c], ticks);
    if (!(behind & O2N_CARDQ_IN_STORE)) {
        return;
    }
    __atomic_add_fetch(&q->behind[kind], 1u, __ATOMIC_RELAXED);
    __atomic_add_fetch(&q->behind_ticks[kind], ticks, __ATOMIC_RELAXED);
    o2n_cardq_max(&q->behind_max, ticks);
}

/* A write of the runtime's own files (the log, a list) or its fsync: begins,
   and ends at tick now. The log writer and the supervisor can overlap. */
static inline void o2n_cardq_file_begin(O2nCardQ *q)
{
    __atomic_add_fetch(&q->file_writing, 1u, __ATOMIC_ACQ_REL);
}

static inline void o2n_cardq_file_end(O2nCardQ *q, uint64_t now)
{
    o2n_cardq_max(&q->file_end, now);
    __atomic_sub_fetch(&q->file_writing, 1u, __ATOMIC_ACQ_REL);
}

/* Two short raw windows. Never use the run maximum for live policy. */
#define O2N_CARDQ_WAIT_TICKS (O2N_CARDQ_TICK_HZ * 32 / 1000)
#define O2N_CARDQ_SLOW_WRITE_TICKS (O2N_CARDQ_TICK_HZ * 12 / 1000)
#define O2N_CARDQ_WRITE_BACKOFF_TICKS (O2N_CARDQ_TICK_HZ / 4)
static inline bool o2n_cardq_recent_wait(uint64_t slow_tick, uint64_t now)
{
    return slow_tick && now >= slow_tick && now - slow_tick < O2N_CARDQ_TICK_HZ / 2;
}

static inline void o2n_cardq_store_latency(O2nCardQ *q, uint64_t start, uint64_t end)
{
    if (end - start >= O2N_CARDQ_SLOW_WRITE_TICKS) {
        o2n_cardq_max(&q->slow_write_tick, end);
    }
}

static inline bool o2n_cardq_write_pressure(const O2nCardQ *q, uint64_t now)
{
    /* The acquired reader count also orders its completion timestamp. */
    if (__atomic_load_n(&q->sync_readers, __ATOMIC_ACQUIRE)) {
        return true;
    }
    uint64_t slow = __atomic_load_n(&q->slow_write_tick, __ATOMIC_RELAXED);
    uint64_t burst = __atomic_load_n(&q->burst_end, __ATOMIC_RELAXED);
    uint64_t last = slow > burst ? slow : burst;
    return last && (last > now || now - last < O2N_CARDQ_WRITE_BACKOFF_TICKS);
}

static inline unsigned o2n_card_write_batch_limit(uint64_t free_bytes, bool urgent, bool oom,
                                                   unsigned manual_rate, unsigned pending_raw,
                                                   bool read_pressure)
{
    if ((oom || free_bytes < (32ull << 20)) && read_pressure) {
        return 4;
    }
    return read_pressure || oom || urgent || free_bytes < (96ull << 20) ||
               (manual_rate >= 4 && pending_raw)
               ? 8 : 16;
}

/* Configuration keeps its 64 KiB minimum. Only internal slicing can go
   below it. Round down the cap, never pad a record's final fragment. */
static inline uint32_t o2n_card_piece_bytes(unsigned configured_piece_kib, uint64_t free_bytes,
                                            bool urgent, bool oom, bool read_pressure)
{
    unsigned kib = configured_piece_kib ? configured_piece_kib : O2N_CARDQ_PIECE_KIB;
    unsigned cap = oom || read_pressure || free_bytes < (48ull << 20) ? 32 :
                   urgent || free_bytes < (96ull << 20) ? 64 : O2N_CARDQ_PIECE_MAX_KIB;
    if (kib > cap) {
        kib = cap;
    }
    return (kib >= 4 ? kib & ~3u : kib) << 10;
}

/* The next piece of a write with left bytes to go: piece bytes (0: all of it). */
static inline uint32_t o2n_cardq_piece(uint32_t left, uint32_t piece)
{
    return piece && piece < left ? piece : left;
}

/* A shared writable FsFile serializes all swap I/O. Limit each write's
   mutex occupancy even when the configured transaction piece is larger. */
static inline uint32_t o2n_cardq_shared_piece(uint32_t left, uint32_t piece)
{
    const uint32_t cap = O2N_CARDQ_PIECE_KIB << 10;
    return o2n_cardq_piece(left, piece && piece < cap ? piece : cap);
}

/* Before the next piece, with readers in flight, after paused_ns of this pause
   and run_ns of all of the run's: how long to sleep before looking again, 0 to
   write now. urgent: a thread waits for memory, which the write makes room for. */
static inline uint64_t o2n_cardq_pause(uint32_t readers, bool urgent, uint64_t paused_ns,
                                       uint64_t run_ns)
{
    if (!readers || urgent || paused_ns >= O2N_CARDQ_PAUSE_NS ||
        run_ns >= O2N_CARDQ_RUN_PAUSE_NS) {
        return 0;
    }
    uint64_t left = O2N_CARDQ_PAUSE_NS - paused_ns;
    if (left > O2N_CARDQ_RUN_PAUSE_NS - run_ns) {
        left = O2N_CARDQ_RUN_PAUSE_NS - run_ns;
    }
    return left < O2N_CARDQ_STEP_NS ? left : O2N_CARDQ_STEP_NS;
}

/* Pending includes the demand in service. A new completion extends the quiet
   window but never replenishes the write budget. */
static inline bool o2n_cardq_demand_busy(bool pending, uint64_t end, uint64_t now)
{
    return pending || (end && now >= end && now - end < O2N_CARDQ_QUIET_TICKS);
}

static inline uint64_t o2n_cardq_demand_pause(bool urgent, uint64_t run_ns)
{
    uint64_t limit = urgent ? O2N_CARDQ_URGENT_PAUSE_NS : O2N_CARDQ_RUN_PAUSE_NS;
    if (run_ns >= limit) {
        return 0;
    }
    uint64_t left = limit - run_ns;
    return left < O2N_CARDQ_STEP_NS ? left : O2N_CARDQ_STEP_NS;
}

/* Only a burst earns a quiet tail. Recheck backlog every step and share
   the transaction budget with the separate wait for active readers. */
static inline uint64_t o2n_card_quiet_wait_ns(bool read_waiting, uint64_t end, uint64_t now,
                                              uint64_t run_ns, bool urgent, bool oom,
                                              unsigned raw_pending, bool half_batch)
{
    if (read_waiting || urgent || oom || raw_pending >= 4 || half_batch ||
        !o2n_cardq_demand_busy(false, end, now)) {
        return 0;
    }
    uint64_t remaining = O2N_CARDQ_QUIET_TICKS - (now - end);
    uint64_t ns = remaining * 1000000000ull / O2N_CARDQ_TICK_HZ;
    uint64_t step = o2n_cardq_demand_pause(false, run_ns);
    return ns < step ? ns : step;
}
