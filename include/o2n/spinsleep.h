#pragma once

/*
 * Spin sleep (game.ini spin_sleep; docs/architecture.md, Spin sleep).
 *
 * A game waits for its spinlocks in a loop around one compare-and-swap that
 * fails until the lock is free. On the Switch 2 the thread that holds the
 * lock runs on another core meanwhile. Here threads of two game cores can
 * share a core, and the kernel gives a core to the highest priority and
 * never takes turns between equal ones: a thread that spins can keep the
 * core the lock's holder needs, for good.
 *
 * So the stub of a compare-and-swap (rewrite.c) counts the tries that fail
 * the same way: at the same address, with the same value found, and no try
 * in between that worked. After each O2N_SPIN_TRIES of them the runtime
 * follows the game's code from the failed try (o2n_spin_waits). If it only
 * computes and branches, and ends at the same try with every register as it
 * was, the thread does nothing but wait, and it sleeps before its next try.
 * Every other thread gets a turn on its core meanwhile. A loop that counts,
 * calls or stores something is left alone.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define O2N_SPIN_TRIES 256u        /* a power of two; rewrite.c k_spin_count has it too */
#define O2N_SPIN_SLEEP_NS 20000ull /* a wait's first sleep, as long as a game yield's */
#define O2N_SPIN_DOUBLINGS 5u      /* each next one is twice as long, up to 640 us */

/* What the counter keeps between two tries, below the game's stack pointer.
   Anything the game puts there only starts the count again. */
typedef struct {
    uint64_t addr, value; /* the last try that failed: where, and what it found */
    uint64_t tries;       /* how many in a row before it failed the same way */
    uint64_t nzcv;        /* slow path only: incoming game flags */
} O2nSpinState;

/* A thread's registers before the instruction at pc. */
typedef struct {
    uint64_t x[31];
    uint64_t sp, pc;
    uint64_t nzcv; /* bits 31 to 28, as in NZCV */
} O2nSpinRegs;

/* Does what the instruction at r->pc does to the registers. False if it does
   more than compute, load or branch (a store, a call, an atomic), or is one
   not known here. */
bool o2n_spin_step(O2nSpinRegs *r);

/* Follows the code from *at, the place in a compare-and-swap's stub after its
   try failed. True if it comes back to that compare-and-swap with every
   register and the flags as they were at this try: the thread goes round
   without end unless the memory it tries changes. *site gets the address of
   the compare-and-swap once the code is back in the game, 0 before. */
bool o2n_spin_waits(const O2nSpinRegs *at, uint64_t *site);

/* The sleep before the next try of a wait that failed `tries` times. */
uint64_t o2n_spin_ns(uint64_t tries);

/* Counters for the frame pacing report; all only grow. */
typedef struct {
    uint64_t sleeps, ns;  /* sleeps of waiting threads, and the time they asked for */
    uint64_t other;       /* looks at a loop that does more than wait: no sleep */
    uint64_t held;        /* no sleep: the SDK allowed no SVC (o2n_gate_may_svc) */
    uint64_t lasted;      /* waits that went on for O2N_SPIN_LONG tries, and the last of them: */
    uint64_t site;        /* the compare-and-swap */
    uint64_t addr, value; /* the lock, and what it held */
} O2nSpinStat;
#define O2N_SPIN_LONG (8u * O2N_SPIN_TRIES) /* about 2 ms, the sleeps before it included */
extern O2nSpinStat g_o2n_spin_stat;

/* asm (spin_asm.s): where a module's counter jumps to after each
   O2N_SPIN_TRIES tries. Keeps every register, and calls o2n_spin_wait. */
void o2n_spin_entry(void);
