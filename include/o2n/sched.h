#pragma once

/*
 * The schedule trace (diagnostics). While a frame trace runs (nvn.c), every
 * system call of the game's threads leaves one record: when it began, how
 * long it took, how much CPU time the thread had used by then, what it
 * waited for or woke, and where in the game it came from. They give
 * each thread's running and waiting times and the chain of waits a frame's
 * CPU part consists of. A call that ends one of
 * the SDK's critical sections leaves none: the record needs calls the kernel
 * refuses there.
 *
 * The records go to logs/sched-<n>.bin after each trace: O2nSchedHead, then
 * its threads (O2nSchedThread), then its records (O2nSchedEv).
 *
 * One atomic load a system call while no trace runs.
 */

#include <stdbool.h>
#include <stdint.h>

/* svc numbers of the runtime's own notes. */
#define O2N_SCHED_IDLE 0xF0u   /* the graphics service thread waits for work */
#define O2N_SCHED_WINDOW 0xF1u /* the game's window texture thread comes to its waits
                                  for the display and the GPU: its CPU part ends */
#define O2N_SCHED_FRAME 0xF2u  /* and they are over: its next frame begins */

typedef struct {
    uint64_t t0;    /* tick at which the call began */
    uint32_t dt;    /* ticks it took; 0: it had not returned */
    uint32_t cpu;   /* the thread's CPU ticks so far at t0, low half */
    uint32_t arg;   /* the address it waits on or wakes (low half), or what it asks for */
    uint32_t val;
    uint32_t site;  /* the innermost return address in the game's main module, its offset */
    uint32_t outer; /* the next one */
    uint16_t tid;   /* low half of the thread id */
    uint8_t svc;
    uint8_t core;   /* the console's core it was called on */
    uint32_t zero;
} O2nSchedEv;
_Static_assert(sizeof(O2nSchedEv) == 40, "schedule trace records are 40 bytes");

typedef struct {
    uint32_t tid;
    int32_t prio;
    uint32_t mask;  /* console cores */
    int32_t vcore;  /* the game core it asked for, -1: several */
} O2nSchedThread;

typedef struct {
    char magic[8]; /* "O2NSCHD1" */
    uint32_t threads, events;
    uint32_t lost;    /* calls that found no room */
    uint32_t present; /* the present the trace began at */
    uint64_t begin, end, freq; /* ticks */
    uint32_t service, zero;    /* the graphics service thread's id */
} O2nSchedHead;
_Static_assert(sizeof(O2nSchedHead) == 56, "the schedule trace head is 56 bytes");

extern uint32_t g_o2n_sched_on;

/* Boot, before the game, with diagnostics: the records' memory. */
void o2n_sched_init(void);
/* The game's presenting thread: a frame trace begins (at that present) and
   ends. A trace whose file before is still being written is left out. */
void o2n_sched_begin(uint32_t present);
void o2n_sched_end(void);
/* A system call of a game thread (gate.c) with its arguments x, its caller lr
   and frame pointer fp: the record to give to o2n_sched_done, or NULL. */
O2nSchedEv *o2n_sched_call(uint32_t svc, const uint64_t *x, uint64_t lr, uint64_t fp);
void o2n_sched_done(O2nSchedEv *e);
/* One of the runtime's own notes, on the thread it is about. */
static inline void o2n_sched_note(uint32_t what)
{
    if (__atomic_load_n(&g_o2n_sched_on, __ATOMIC_RELAXED)) {
        o2n_sched_done(o2n_sched_call(what, 0, 0, 0));
    }
}
/* The graphics service thread, at every present: posts a trace that ended. */
void o2n_sched_post(void);
