#ifndef O2N_OOMPASS_H
#define O2N_OOMPASS_H

#include <stdbool.h>
#include <stdint.h>

/* How much a reclaim pass for waiting game threads gives back
   (src/runtime/reclaim.c). A thread waits for one chunk or a few, and each
   chunk goes to a waiting thread as soon as it is given back. RAM compression
   takes the chunks of such a pass without probation, so each one more than
   needed is likely one the game still uses: it comes back a moment later,
   and the thread that touches it waits again. One that leaves next to
   nothing over is needed again at once, though.

   A blocked thread counts a new wait every O2N_COMMIT_OOM_WAIT_NS (5 ms).
   The pass goes on while new waits come, and ends once it gave back `spare`
   since the last one, for what the game takes until the background passes
   made more room. A pass needed again within O2N_OOMPASS_CALM_NS leaves
   twice as much, O2N_OOMPASS_MOST at most: the game takes memory faster than
   they give it. */
#define O2N_OOMPASS_SPARE (16ull << 20)
#define O2N_OOMPASS_MOST (64ull << 20)
#define O2N_OOMPASS_CALM_NS 2000000000ull

/* What the next pass leaves over. last: what the last one did (0: none yet).
   since_ns: from its end to now. */
static inline uint64_t o2n_oompass_spare(uint64_t last, uint64_t since_ns)
{
    if (!last || since_ns >= O2N_OOMPASS_CALM_NS) {
        return O2N_OOMPASS_SPARE;
    }
    return last < O2N_OOMPASS_MOST / 2 ? last * 2 : O2N_OOMPASS_MOST;
}

typedef struct {
    uint64_t spare; /* o2n_oompass_spare */
    uint64_t waits; /* the waits counted at the last look that saw a new one */
    int64_t got;    /* signed net given back by then, including slab debt */
} O2nOomPass;

/* waits: all waits so far. got: signed net for this pass so far. */
static inline bool o2n_oompass_done(O2nOomPass *p, uint64_t waits, int64_t got)
{
    if (waits != p->waits) {
        p->waits = waits;
        p->got = got;
        return false;
    }
    return got >= p->got && (uint64_t)got - (uint64_t)p->got >= p->spare;
}

#endif
