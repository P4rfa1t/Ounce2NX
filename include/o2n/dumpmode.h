#pragma once

/*
 * The module dump title's run (o2n/dumpscreen.h). The launcher turns it on
 * before o2n_boot when the title carries the mark. ro.c counts the modules
 * the game registers and the ones on the card, nvn_dk.c draws the screen in
 * place of each frame the game presents, and the supervisor ends the game
 * once it is done and a button is pressed.
 */

#include <stdbool.h>
#include <stdint.h>

#include "o2n/dumpscreen.h"

/* The launcher, before o2n_boot: this run is the module dump; game is the
   game's name (game.ini name). */
void o2n_dump_mode_set(const char *game);
bool o2n_dump_mode(void);
/* Boot, at game entry: the clock of the screen starts. */
void o2n_dump_mode_begin(void);

/* ro.c: an NRR the game registered (add) or unregistered, with count
   module hashes. */
void o2n_dump_note_nrr(uint64_t addr, uint32_t count, bool add);
/* ro.c: a module the game loaded, as its save went: saved now, on the card
   already, or not written. */
enum { O2N_DUMP_SAVED, O2N_DUMP_HAD, O2N_DUMP_FAILED };
void o2n_dump_note_module(const uint8_t build_id[32], uint64_t size, int how);

/* The screen's state now. */
void o2n_dump_view(O2nDumpView *v);
/* nvn_dk.c: v went to the screen. */
void o2n_dump_note_shown(const O2nDumpView *v);

/* The supervisor, each round: true once the screen showed it done with
   "Press any button" and a button was pressed after every button had been
   let go. */
bool o2n_dump_close_wanted(void);

/* The buttons held on any connected controller, from the game's HID shared
   memory: 1 and *held set, or -1 when none can be read (the game mapped no
   HID memory yet). */
int o2n_hid_buttons(uint64_t *held);
