#pragma once

/*
 * The vertex attribute and stream states a game binds, each different one
 * kept once and known by a number. A game binds a state with nearly every
 * draw, 16 attributes and 16 streams of it (192 bytes), and has only a few
 * dozen different ones. A command that binds one then holds its number: the
 * lists the game records get smaller, the replay reads less of them (their
 * memory is uncached for the CPU in some games), and two states are the same
 * exactly when their numbers are.
 *
 * o2n_vstate_id may be called from any thread. A state never changes once it
 * has a number, and keeps it until the game ends.
 */

#include <stdint.h>

#define O2N_VSTATE_WORDS 32u /* 32 attributes, or 16 streams of 2 words */
#define O2N_VSTATES 1024u    /* number 0 stands for no state */

typedef struct {
    uint32_t n; /* words */
    uint32_t w[O2N_VSTATE_WORDS]; /* 0 past n */
} O2nVstate;

extern O2nVstate g_o2n_vstates[O2N_VSTATES];

/* The number of the state of these n words. 0: none, for no words, too many
   or more different states than fit; the caller then keeps the words. */
uint32_t o2n_vstate_id(const uint32_t *w, uint32_t n);

/* The state with that number; an empty one (all 0) for a number no state
   has. */
static inline const O2nVstate *o2n_vstate(uint32_t id)
{
    return &g_o2n_vstates[id < O2N_VSTATES ? id : 0];
}
