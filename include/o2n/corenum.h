#ifndef O2N_CORENUM_H
#define O2N_CORENUM_H

#include <stdbool.h>
#include <stdint.h>

#include "o2n/spin.h"

/* The game's core numbers (src/runtime/gate.c). A thread the game pins to one
   of the Switch 2's cores 3 and up runs on a folded core, but
   GetCurrentProcessorNumber gives it the core it asked for: the game keys
   per-core data (job contexts, heaps) by that number, and two threads it
   keeps on separate cores would otherwise share the data without a lock.

   Such a thread has a place here from its pin to its end (or to a pin
   elsewhere), and the next thread takes the place over: a game may make its
   pinned threads again at every load.

   Lookups take no lock: games make thousands a frame, on every core. A place
   is one word with the thread's id and its core, read and written whole, so
   a lookup never sees half an entry. The kernel gives no thread id twice, so
   an entry with the id looked for is that thread's, whoever had the place
   before. An entry stays where it is while it lasts, so a lookup finds it in
   one pass. Portable: tested on the host. */
#define O2N_CORENUM_MAX 256u
/* The gate's list of game threads (O2N_GATE_MAX_THREADS): o2n_corenum_end. */
#define O2N_CORENUM_SLOTS 128u
#define O2N_CORENUM_IDS 64u

typedef struct {
    uint32_t top;                    /* the places used so far: [0, top) */
    uint64_t place[O2N_CORENUM_MAX]; /* id << 8 | core; 0: free */
    /* A thread's id by its TLS address, which saves a GetThreadId per
       lookup: (tls >> 9) << 32 | id. */
    uint64_t ids[O2N_CORENUM_IDS];
    /* The rest is written under the lock. */
    O2nSpin lock __attribute__((aligned(64)));
    uint32_t now, most;  /* places in use, and the most at once */
    uint32_t left_out;   /* pins that found no place */
    uint64_t given;      /* places given in all */
    uint64_t ended[O2N_CORENUM_SLOTS];
} O2nCoreNums;

/* The core a thread is pinned to now. One from 3 on takes a place (the
   thread's own, else a free one); any other (-1: several) gives its place
   back. A thread that has ended gets none. The first pin that finds no place
   is logged as an error. */
void o2n_corenum_set(O2nCoreNums *t, uint64_t id, int32_t core);

/* The calling thread ends (ExitThread): its place is free again, and the
   next thread with its TLS address is another. Every game thread comes here:
   the SDK starts even a thread that is destroyed before its start.
   slot: its place in the gate's list, which it keeps until the game closes
   its handle. Until then the game can still pin it, so the slot remembers
   that it ended. From O2N_CORENUM_SLOTS on: it has none. */
void o2n_corenum_end(O2nCoreNums *t, uint64_t id, uint64_t tls, uint32_t slot);

/* The core that thread asked for, or -1. */
static inline int32_t o2n_corenum_of(const O2nCoreNums *t, uint64_t id)
{
    const uint32_t n = __atomic_load_n(&t->top, __ATOMIC_ACQUIRE);
    for (uint32_t i = 0; i < n; i++) {
        const uint64_t w = __atomic_load_n(&t->place[i], __ATOMIC_RELAXED);
        if (w >> 8 == id && w) {
            return (int32_t)(w & 0xFF);
        }
    }
    return -1;
}

/* The id kept for the thread with that TLS address; false: none yet. */
static inline bool o2n_corenum_id(const O2nCoreNums *t, uint64_t tls, uint64_t *id)
{
    const uint64_t key = tls >> 9;
    const uint64_t e = __atomic_load_n(&t->ids[key % O2N_CORENUM_IDS], __ATOMIC_RELAXED);
    *id = (uint32_t)e;
    return e && e >> 32 == key;
}

static inline void o2n_corenum_keep_id(O2nCoreNums *t, uint64_t tls, uint64_t id)
{
    const uint64_t key = tls >> 9;
    if (key >> 32 == 0 && id >> 32 == 0) {
        __atomic_store_n(&t->ids[key % O2N_CORENUM_IDS], key << 32 | id, __ATOMIC_RELAXED);
    }
}

#endif
