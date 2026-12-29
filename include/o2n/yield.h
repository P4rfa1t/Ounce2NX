#ifndef O2N_YIELD_H
#define O2N_YIELD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* What becomes of a game's yield, nn::os::YieldThread (game.ini yield_sleep;
   docs/profile.md, CPU cores; src/runtime/gate.c, SleepThread).

   A yield hands the core only to threads of the same priority. A thread that
   spins on a lock with yields can so keep a lower one, the lock's owner, off
   its core for good, where the Switch 2 has another core for that one. With
   yield_sleep = always every yield is therefore a short sleep.

   Games also yield where they do not wait: the worker of a job list between
   two of its jobs, many of which are empty. There the sleep is lost time.
   With spinning, only two kinds of yield are a sleep:
   - one that comes less than O2N_YIELD_WORK_NS after the thread's last one,
     with O2N_YIELD_QUICK such yields before it: the thread only waits;
   - one that comes O2N_YIELD_AWAKE_NS or more after the thread's last sleep
     of these: a loop with longer rounds lets the lower threads run too.
   Any other yield is the kernel's. Portable: tested on the host. */
#define O2N_YIELD_WORK_NS 20000ull
#define O2N_YIELD_QUICK 48u
#define O2N_YIELD_AWAKE_NS 5000000ull

typedef struct {
    uint64_t owner; /* the thread's TLS address; 0: a free place */
    uint64_t last;  /* when its last yield came back */
    uint64_t slept; /* when its last sleep in place of a yield came back */
    uint32_t quick; /* yields in a row with no work before them */
} O2nYielder;

typedef struct {
    uint64_t work, awake, stale; /* times in ticks */
} O2nYieldTimes;

/* The yielding threads' places, found by their TLS address. A place is
   another thread's once its owner has not yielded for O2N_YIELD_STALE_NS. */
#define O2N_YIELD_PLACES 256u /* a power of two */
#define O2N_YIELD_PROBES 8u
#define O2N_YIELD_STALE_NS 1000000000ull

/* The place of thread owner, or NULL: none free near its first choice. Only
   the owner writes in a place, apart from the takeover here. */
static inline O2nYielder *o2n_yield_place(O2nYielder *places, const O2nYieldTimes *t,
                                          uint64_t owner, uint64_t now)
{
    /* TLS areas are 0x200 bytes apart, in pages at any address. */
    const uint32_t first = (uint32_t)(((owner >> 9) * 0x9E3779B97F4A7C15ull) >> 40);
    for (uint32_t k = 0; k < O2N_YIELD_PROBES; k++) {
        O2nYielder *y = &places[(first + k) & (O2N_YIELD_PLACES - 1u)];
        if (__atomic_load_n(&y->owner, __ATOMIC_RELAXED) == owner) {
            return y;
        }
    }
    for (uint32_t k = 0; k < O2N_YIELD_PROBES; k++) {
        O2nYielder *y = &places[(first + k) & (O2N_YIELD_PLACES - 1u)];
        uint64_t was = __atomic_load_n(&y->owner, __ATOMIC_RELAXED);
        const uint64_t last = __atomic_load_n(&y->last, __ATOMIC_RELAXED);
        if ((!was || (now > last && now - last >= t->stale)) &&
            __atomic_compare_exchange_n(&y->owner, &was, owner, false, __ATOMIC_RELAXED,
                                        __ATOMIC_RELAXED)) {
            __atomic_store_n(&y->last, now, __ATOMIC_RELAXED);
            y->slept = now;
            y->quick = 0;
            return y;
        }
    }
    return NULL;
}

/* Whether the yield that thread makes at now is to be a sleep. */
static inline bool o2n_yield_sleeps(O2nYielder *y, const O2nYieldTimes *t, uint64_t now)
{
    if (!y) {
        return true;
    }
    if (now - y->last >= t->work) {
        y->quick = 0;
    } else if (y->quick < O2N_YIELD_QUICK) {
        y->quick++;
    } else {
        return true;
    }
    return now - y->slept >= t->awake;
}

/* That yield, or the sleep in its place, has come back at now. */
static inline void o2n_yield_done(O2nYielder *y, uint64_t now, bool slept)
{
    if (!y) {
        return;
    }
    __atomic_store_n(&y->last, now, __ATOMIC_RELAXED);
    if (slept) {
        y->slept = now;
    }
}

#endif
