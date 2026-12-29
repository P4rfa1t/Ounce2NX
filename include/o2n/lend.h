#pragma once

/* Memory of the console's menus for the game (game.ini
   menu_memory).

   The kernel keeps the RAM in fixed pools: 3285 MiB for the application and
   about 467 MiB for the home menu and what opens over a game (keyboard,
   album, controller window). While a game runs the menus use about 50 MiB.

   At the start of the game the runtime makes a small process in the menus'
   pool. It takes a heap there, makes transfer memory of it and hands it over
   a named port; the runtime maps the pieces into the lazy heap at the places
   game.ini names, before the game touches them, and marks their chunks as
   mapped. The memory counts neither against the game's limit nor in its
   pool. The helper then waits for an answer that never comes: when the game
   ends in whatever way, its session closes and the helper exits, and the
   menus have all of their memory again.

   Mapped transfer memory (state 0x0D) can be shared with the GPU and the
   audio DSP and its attributes can change, but not its permission, and no
   stack can be mirrored from it: the places must be GPU or audio memory.
   Reclaim and RAM compression pass over it (it is not plain heap memory). */
#include <stdbool.h>
#include <stdint.h>

#define O2N_LEND_MAX 8u
#define O2N_LEND_ZRAM_MAX_MIB 192u

typedef struct {
    uint64_t at, size; /* from the lazy heap's start; whole pages */
} O2nLendPlace;

/* Before the game's first thread. Return only the bytes lent to the game
   heap. The optional private transfer gets its own virtual address. */
uint64_t o2n_lend_start(const O2nLendPlace *places, uint32_t n, uint32_t applet_mib,
                        uint64_t *applet_base, uint64_t *applet_bytes);

/* Whether all of [addr, addr + size) lies in one place lent by the menus (any
   thread; no SVC). */
bool o2n_lend_has(uint64_t addr, uint64_t size);

/* True for any overlap with a chunk containing transfer pages. */
bool o2n_lend_pinned(uint64_t addr, uint64_t size);

/* End of the first homogeneous span in [lo, hi). When supplied, *lent
   describes the actual pages at lo, independent of commit chunk pinning. */
uint64_t o2n_lend_span(uint64_t lo, uint64_t hi, bool *lent);

/* The first edge strictly inside (lo, hi), 0: none. The kernel shares a range
   with a device only if all of it is one kind of memory. */
uint64_t o2n_lend_edge(uint64_t lo, uint64_t hi);

/* o2n_lend_start's result, for the logs and the watch tools. */
extern uint64_t g_o2n_lent;
