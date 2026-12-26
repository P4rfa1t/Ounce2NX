/* When the log's lines go to the SD card (o2n/logflush.h): a run of supervisor
 * rounds with lines coming in, and the writes and fsyncs they make. Built by
 * tests/test_logflush.py. */
#include <stdio.h>
#include <stdlib.h>

#include "o2n/logflush.h"

#define CHECK(x)                                                                                   \
    do {                                                                                           \
        if (!(x)) {                                                                                \
            printf("%s:%d: %s\n", __FILE__, __LINE__, #x);                                         \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)

#define MS 1000000ull

static void single(void)
{
    const O2nLogFlushRule r = {O2N_LOG_WRITE_MS, O2N_LOG_SYNC_MS, O2N_LOG_HIGH_BYTES};
    /* Nothing waiting, nothing unsynced: nothing, forced or not. */
    CHECK(o2n_logflush_due(&r, 0, 60000 * MS, 0, 60000 * MS, false) == 0);
    CHECK(o2n_logflush_due(&r, 0, 0, 0, 0, true) == 0);
    /* Lines waiting, not long: they wait. */
    CHECK(o2n_logflush_due(&r, 300, 100 * MS, 0, 100 * MS, false) == 0);
    /* Their time came: a write, no fsync before its own time. */
    CHECK(o2n_logflush_due(&r, 300, r.write_ms * MS, 0, r.write_ms * MS, false) == O2N_LOGF_WRITE);
    CHECK(o2n_logflush_due(&r, 300, r.write_ms * MS, 900, r.sync_ms * MS, false) ==
          (O2N_LOGF_WRITE | O2N_LOGF_SYNC));
    /* Many lines: written at once. */
    CHECK(o2n_logflush_due(&r, O2N_LOG_HIGH_BYTES, 0, 0, 0, false) == O2N_LOGF_WRITE);
    /* Written but unsynced, nothing new: the fsync at its time. */
    CHECK(o2n_logflush_due(&r, 0, 0, 500, (r.sync_ms - 1) * MS, false) == 0);
    CHECK(o2n_logflush_due(&r, 0, 0, 500, r.sync_ms * MS, false) == O2N_LOGF_SYNC);
    /* Forced (a stop, a crash, HOME): everything now. */
    CHECK(o2n_logflush_due(&r, 1, 0, 0, 0, true) == (O2N_LOGF_WRITE | O2N_LOGF_SYNC));
    CHECK(o2n_logflush_due(&r, 0, 0, 1, 0, true) == O2N_LOGF_SYNC);
    /* log_write_ms 0: each round with lines writes and fsyncs, as up to EVT218. */
    const O2nLogFlushRule old = {0, O2N_LOG_SYNC_MS, O2N_LOG_HIGH_BYTES};
    CHECK(o2n_logflush_due(&old, 10, 0, 0, 0, false) == (O2N_LOGF_WRITE | O2N_LOGF_SYNC));
    CHECK(o2n_logflush_due(&old, 0, 0, 0, 0, false) == 0);
    /* log_sync_ms 0: an fsync with each write. */
    const O2nLogFlushRule each = {O2N_LOG_WRITE_MS, 0, O2N_LOG_HIGH_BYTES};
    CHECK(o2n_logflush_due(&each, 10, r.write_ms * MS, 0, 0, false) == (O2N_LOGF_WRITE | O2N_LOGF_SYNC));
    CHECK(o2n_logflush_due(&each, 10, 10 * MS, 0, 0, false) == 0);
}

/* Seven minutes of rounds every 100 ms with 1.8 KiB of lines each, and a burst of
   200 KiB at 60 s (EVT217: 7.5 MB of log in 414 s, rounds of 100 ms): the old
   rule wrote and fsynced 4140 times; this one some 415 writes and 207 fsyncs,
   and no line waits more than write_ms plus a round, nor goes unsynced more
   than sync_ms plus write_ms. */
static void run(const O2nLogFlushRule *r, uint32_t *writes, uint32_t *syncs, uint64_t *wait_most,
                uint64_t *unsynced_most)
{
    uint64_t now = 0, last_write = 0, last_sync = 0, unsynced = 0, oldest = 0;
    uint32_t pending = 0;
    *writes = *syncs = 0;
    *wait_most = *unsynced_most = 0;
    uint64_t unsynced_since = 0;
    for (uint32_t round = 0; round < 4140; round++) {
        now += 100 * MS;
        uint32_t in = 1800 + (round == 600 ? 200u << 10 : 0u);
        while (in) {
            /* The buffer is written when the next line does not fit (logfile.c sink). */
            const uint32_t take = in < 240 ? in : 240;
            if (pending + take > O2N_LOG_BUF_BYTES) {
                (*writes)++;
                unsynced_since = unsynced ? unsynced_since : now;
                unsynced += pending;
                pending = 0;
                last_write = now;
            }
            oldest = pending ? oldest : now;
            pending += take;
            in -= take;
        }
        const uint32_t d =
            o2n_logflush_due(r, pending, now - last_write, unsynced, now - last_sync, false);
        if (d & O2N_LOGF_WRITE) {
            (*writes)++;
            const uint64_t w = now - oldest;
            *wait_most = w > *wait_most ? w : *wait_most;
            unsynced_since = unsynced ? unsynced_since : now;
            unsynced += pending;
            pending = 0;
            last_write = now;
        }
        if (d & O2N_LOGF_SYNC) {
            (*syncs)++;
            const uint64_t u = unsynced ? now - unsynced_since : 0;
            *unsynced_most = u > *unsynced_most ? u : *unsynced_most;
            unsynced = 0;
            last_sync = now;
        }
    }
}

static void rounds(void)
{
    uint32_t w, s;
    uint64_t wait, uns;
    const O2nLogFlushRule old = {0, 0, O2N_LOG_HIGH_BYTES};
    run(&old, &w, &s, &wait, &uns);
    CHECK(w >= 4140 && s == 4140);
    const O2nLogFlushRule r = {O2N_LOG_WRITE_MS, O2N_LOG_SYNC_MS, O2N_LOG_HIGH_BYTES};
    run(&r, &w, &s, &wait, &uns);
    printf("logflush: %u writes, %u fsyncs, a line waited %llu ms at most, unsynced %llu ms\n", w,
           s, (unsigned long long)(wait / MS), (unsigned long long)(uns / MS));
    CHECK(w >= 410 && w <= 420 && s >= 205 && s <= 210);
    CHECK(wait <= (O2N_LOG_WRITE_MS + 100) * MS);
    CHECK(uns <= (O2N_LOG_SYNC_MS + O2N_LOG_WRITE_MS + 100) * MS);
}

int main(void)
{
    single();
    rounds();
    printf("logflush: ok\n");
    return 0;
}
