#ifndef O2N_FARCORE_H
#define O2N_FARCORE_H

#include <stdbool.h>
#include <stdint.h>

/* The threads a game pins to the Switch 2's cores 3 and up (game.ini
   far_cores; docs/profile.md, CPU cores; src/runtime/gate.c).

   There each has a core of its own. Here it shares one: a folded one
   (4 -> 1, 5 -> 2), or core 3 with the system's services. Pinned, it waits
   while that core is taken, even when another is idle, as the main thread's
   is while the main thread waits for the very jobs such threads do.

   Free, it may use every core the game has, and the kernel moves it to one
   that goes idle. The main thread must not wait for it there: the kernel
   never switches between threads of one priority on a core, so a thread of
   the main thread's priority runs one step below it. A thread above the main
   thread keeps off its core. Portable: tested on the host. */
typedef struct {
    uint32_t mask; /* the console's cores it may use */
    int32_t prio;  /* the priority it runs at */
} O2nFarPlace;

/* fold: the core it folds onto; prio: the priority the game gave it (< 0:
   not known); cores: those the game has. */
static inline O2nFarPlace o2n_far_place(bool free, int32_t fold, int32_t prio, uint32_t cores,
                                        int main_core, int main_prio)
{
    if (!free || prio < 0) {
        return (O2nFarPlace){1u << fold, prio};
    }
    if (prio < main_prio) {
        return (O2nFarPlace){(cores | 1u << fold) & ~(1u << main_core), prio};
    }
    return (O2nFarPlace){cores | 1u << fold, prio == main_prio ? prio + 1 : prio};
}

#endif
