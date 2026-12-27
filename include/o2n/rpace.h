/*
 * The reclaim supervisor's pace (src/runtime/reclaim.c): how a pass that no
 * game thread waits for runs at a given free memory. Portable: tested on
 * the host.
 *
 * The urgent form prescans at the supervisor's priority on the game main
 * thread's core and squeezes chunks with no look at whether the game still
 * uses them. The game soon touches many of them again and brings them back,
 * and each such pass costs long frames. So a pass no thread waits for keeps
 * the background form at any free memory:
 * RAM compression's probation (chunks the game left alone for probe_ns,
 * copied while it runs), with a shorter probation, more chunks put on it
 * and passes closer together the less is free. Only a thread waiting for
 * memory (or a failed map) gets the urgent form.
 *
 * A look for zero pages reads up to 1 GiB of the heap and asks the kernel
 * for thousands of memory blocks: 40 to 60 ms of a core. It has a pace of
 * its own (scan_ns), so passes close together do not each make one.
 */
#ifndef O2N_RPACE_H
#define O2N_RPACE_H

#include <stdbool.h>
#include <stdint.h>

#define O2N_RPACE_BELOW (512ull << 20)  /* passes run under this free */
#define O2N_RPACE_LIGHT (384ull << 20)  /* light pauses at or above this */
#define O2N_RPACE_SHORT (256ull << 20)  /* shorter probation under this */
#define O2N_RPACE_LOW (128ull << 20)    /* shortest probation under this */
#define O2N_RPACE_MUCH (32ull << 20)    /* a pass or a look that gave this much: go on */

typedef struct {
    bool light;          /* the light pauses (zero pages) */
    bool short_laps;     /* o2n/zlap.h O2N_ZLAP_SHORT, not CALM */
    bool ignore_hold;    /* under O2N_RPACE_LOW: compress during a restore hold too,
                            and give back the data finalized pools left */
    uint64_t probe_ns;   /* left alone this long on probation: cold */
    uint32_t probe_step; /* chunks put on probation per pass at most */
    uint64_t every_ns;   /* passes at least this far apart */
    /* RAM compression's rounds a pass at most (each up to a batch of
       chunks: probed, or copied and given back) and the sleep after each,
       with the heap as aliases (no pause). */
    uint32_t zram_rounds;
    uint64_t zram_gap_ns;
    uint64_t scan_ns; /* looks for zero pages at least this far apart (o2n_rpace_scan) */
} O2nRpace;

/* left: free memory now. probing: chunks on probation now that a pass may
   give back (0 while a restore hold keeps RAM compression from it, or passes
   that can do nothing for them would follow each other for the whole hold).
   last_got: what the last pass gave back. */
static inline O2nRpace o2n_rpace(uint64_t left, uint32_t probing, uint64_t last_got)
{
    const uint64_t ms = 1000000ull;
    O2nRpace p = {left >= O2N_RPACE_LIGHT, false, false, 4000 * ms, 1024, 2000 * ms,
                  32, 25 * ms, 2000 * ms};
    if (left < O2N_RPACE_SHORT) {
        p.short_laps = true;
        p.probe_ns = 2000 * ms;
        p.probe_step = 2048;
        p.zram_rounds = 64;
        p.zram_gap_ns = 5 * ms;
        /* Close together while a pass gives back something or chunks wait
           out their probation (a pass puts them on it, a later one gives
           them back). */
        if (probing || last_got >= O2N_RPACE_MUCH) {
            p.every_ns = 250 * ms;
        }
    }
    if (left < O2N_RPACE_LOW) {
        p.ignore_hold = true;
        p.probe_ns = 1000 * ms;
        p.probe_step = 4096;
        p.every_ns = 250 * ms;
        p.zram_rounds = 128;
        p.zram_gap_ns = 2 * ms;
        p.scan_ns = 1000 * ms;
    }
    return p;
}

/* Whether a pass no thread waits for looks for zero pages first, since_ns
   after the last such look began. One that gave back much is followed by
   another at once: the game just freed or cleared a lot, and the next look
   goes on where that one stopped. A pass without a look serves RAM
   compression only. */
static inline bool o2n_rpace_scan(const O2nRpace *p, uint64_t since_ns, uint64_t last_gave)
{
    return since_ns >= p->scan_ns || last_gave >= O2N_RPACE_MUCH;
}

/* The most a steady run of passes at pace p can give back a second (a
   model of reclaim.c's zram_pass, for the host test): each pass spends half
   its rounds putting batch chunks on probation and half giving back the
   cold ones, warm_pct of which came back first; a pass takes its rounds'
   gaps plus round_ns of work each, and passes are every_ns apart at least.
   Probation caps it too: probe_step chunks a pass (its time on probation
   delays them, it does not cap the steady rate). */
static inline uint64_t o2n_rpace_rate(const O2nRpace *p, uint32_t batch, uint64_t chunk,
                                      uint32_t warm_pct, uint64_t round_ns)
{
    uint64_t pass_ns = (uint64_t)p->zram_rounds * (p->zram_gap_ns + round_ns);
    uint64_t span = pass_ns > p->every_ns ? pass_ns : p->every_ns;
    uint64_t cold = (uint64_t)(p->zram_rounds / 2) * batch * (100 - warm_pct) / 100;
    uint64_t by_loop = cold * chunk * 1000000000ull / span;
    uint64_t by_probe = (uint64_t)p->probe_step * (100 - warm_pct) / 100 * chunk * 1000000000ull /
                        span;
    return by_loop < by_probe ? by_loop : by_probe;
}

#endif
