/*
 * When the log's lines go to the SD card (src/runtime/logfile.c).
 *
 * Up to EVT218 the supervisor wrote the log at the end of each of its rounds
 * (every 100 ms) and flushed it to the card with an fsync each time: some 4000
 * writes of a few KiB and as many fsyncs in a run of 7 minutes, each one a small
 * write to the card where the file's last cluster and its directory entry lie.
 * EVT217's console log has single SD reads of 0.5 to 1.5 s with no pack store
 * write in flight, all of them while the supervisor was in such a log write
 * (frames 979, 1020, 2394, 2396, 2397, 3572, 4506); one write of 104 KiB took
 * 5.2 s, 553 ms of it in the fsync.
 *
 * Now the lines gather in memory, and go out in one write every write_ms, or at
 * once when high_bytes wait; the fsync comes every sync_ms. A stop, a crash, a
 * watchdog and the game going to the background (HOME) write and fsync at once
 * (force). write_ms 0: every round, with an fsync, as before.
 *
 * Portable (tested on the host, tests/logflush.c).
 */
#ifndef O2N_LOGFLUSH_H
#define O2N_LOGFLUSH_H

#include <stdbool.h>
#include <stdint.h>

/* log_write_ms and log_sync_ms (game.ini): their defaults and limits. */
#define O2N_LOG_WRITE_MS 2000u
#define O2N_LOG_WRITE_MAX_MS 30000u
#define O2N_LOG_SYNC_MS 5000u
#define O2N_LOG_SYNC_MAX_MS 120000u
/* The buffer in memory, and how full it may get before a write is due. */
#define O2N_LOG_BUF_BYTES (128u << 10)
#define O2N_LOG_HIGH_BYTES (64u << 10)

typedef struct {
    uint32_t write_ms;   /* 0: each round, with an fsync */
    uint32_t sync_ms;    /* 0: an fsync after each write */
    uint32_t high_bytes; /* this much waiting: written at once */
} O2nLogFlushRule;

enum { O2N_LOGF_WRITE = 1u, O2N_LOGF_SYNC = 2u };

/* What a round does: O2N_LOGF_WRITE for the pending bytes in memory, then
   O2N_LOGF_SYNC for the unsynced bytes on the card (counting those it writes
   now). since_write_ns and since_sync_ns: since the last write and fsync. */
static inline uint32_t o2n_logflush_due(const O2nLogFlushRule *r, uint32_t pending,
                                        uint64_t since_write_ns, uint64_t unsynced,
                                        uint64_t since_sync_ns, bool force)
{
    uint32_t d = 0;
    if (force || !r->write_ms) {
        d = pending ? O2N_LOGF_WRITE : 0u;
        return d | (pending || unsynced ? O2N_LOGF_SYNC : 0u);
    }
    if (pending &&
        (pending >= r->high_bytes || since_write_ns >= (uint64_t)r->write_ms * 1000000ull)) {
        d |= O2N_LOGF_WRITE;
    }
    if ((unsynced || (d & O2N_LOGF_WRITE)) &&
        since_sync_ns >= (uint64_t)r->sync_ms * 1000000ull) {
        d |= O2N_LOGF_SYNC;
    }
    return d;
}

#endif
