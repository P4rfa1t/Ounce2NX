#pragma once

/*
 * The module dump title's screen: the title for a game's first run, before
 * its modules are fetched (docs/usage.md, Shader pack). The game runs
 * without its shader pack, so it draws nothing; the runtime shows this
 * screen in place of its picture: how many of the modules the game
 * registered are on the SD card, where they are, and when it is done.
 *
 * This is the portable part: the text, the rule for done, and one picture
 * drawn into a 1280x720 RGBA8888 buffer with the 16x16 console font. The
 * runtime fills O2nDumpView (src/runtime/ro.c) and copies the picture over
 * each frame it presents (src/runtime/nvn_dk.c).
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "o2n/textdraw.h"

#define O2N_DUMP_W 1280u
#define O2N_DUMP_H 720u
/* With no new module for this long, the modules the game loads at its
   start are on the card: done, also when the game registered more (those
   load later in play). */
#define O2N_DUMP_QUIET_S 20u
/* With every registered module saved, the time with no new one before it
   is done: a game may register its next list only once it loaded the
   first one's modules. */
#define O2N_DUMP_SETTLE_S 5u
/* Modules listed by name; more are counted. */
#define O2N_DUMP_LIST 6u
/* Text lines the screen holds, and their length. */
#define O2N_DUMP_ROWS 24u
#define O2N_DUMP_COLS 72u

/* The title's mark, a file in its RomFS (pack-game.py --module-dump). */
#define O2N_DUMP_MARK "module-dump"

/* The first line of the title's start screen (o2n/splash.h), before it;
   the second is the game's name, or O2N_DUMP_INTRO_ANY without one or for
   one too long. */
#define O2N_DUMP_INTRO "Module dump"
#define O2N_DUMP_INTRO_ANY "Saves the game's modules"

typedef struct {
    char id[17];   /* the first 16 hex digits of its build ID */
    uint64_t size; /* bytes */
    bool had;      /* on the card from an earlier run */
} O2nDumpModule;

typedef struct {
    char game[64];      /* the game's name, or empty */
    char dir[160];      /* where the modules go on the SD card */
    uint32_t registered; /* modules the game registered (its NRRs' hashes) */
    uint32_t saved;      /* of those, on the card: saved now or there already */
    uint32_t failed;     /* could not be written */
    uint64_t bytes;      /* the saved ones' size */
    uint32_t seconds;    /* since the game started */
    uint32_t quiet;      /* since the last module was saved */
    bool input;          /* the buttons can be read */
    uint32_t nlist;
    O2nDumpModule list[O2N_DUMP_LIST];
} O2nDumpView;

/* Done: at least one module saved, and nothing new for O2N_DUMP_SETTLE_S
   with every registered one saved, or for O2N_DUMP_QUIET_S. */
bool o2n_dump_done(const O2nDumpView *v);

/* The screen's lines: rows[i] the text (at most O2N_DUMP_COLS), kind[i]
   what it is (O2N_DUMP_*). Returns how many. */
enum {
    O2N_DUMP_TITLE, /* drawn twice the size */
    O2N_DUMP_TEXT,
    O2N_DUMP_DIM,
    O2N_DUMP_GOOD,
    O2N_DUMP_BAD,
    O2N_DUMP_GAP, /* an empty line */
};
size_t o2n_dump_lines(const O2nDumpView *v, char rows[][O2N_DUMP_COLS + 1], int *kind,
                      size_t max);

/* Draws the whole screen into px (O2N_DUMP_W x O2N_DUMP_H, stride in
   pixels): black, the lines from the left third. */
void o2n_dump_draw(uint32_t *px, uint32_t stride, const O2nDumpView *v, const O2nFont *font);
