#pragma once

/*
 * The parts of a game's title before the game (main.c), packed or not: the
 * start screen (when the game's settings have start_screen on), the settings
 * app run inside the title, and their log.
 */

#include <stdbool.h>
#include <stddef.h>

#include "o2n/config.h"
#include "o2n/packed.h"

/* The settings app: the card's copy (a packed title keeps it current). */
#define O2N_TITLE_SETTINGS_NRO O2N_SD_ROOT "/" O2N_PACKED_NRO

/* What the title gives itself as its launch parameter (the user channel)
   when it restarts after the settings app: start the game, no start screen. */
#define O2N_TITLE_BOOT_MARKER "O2NBOOT1"
#define O2N_TITLE_BOOT_MARKER_LEN 8
/* The same as a file in the game's folder, in case the user channel
   arrives empty: the system tick of the restart, in decimal. A start takes
   it when it is at most O2N_TITLE_RESTART_SECONDS old, and deletes it
   either way. */
#define O2N_TITLE_RESTART_FILE O2N_RESTART_NAME
#define O2N_TITLE_RESTART_SECONDS 30

/* The log of a title's own steps when the game is not started in the
   same run (the settings app, a failed install): in the game's logs
   folder. A run that starts the game keeps them in last.log instead. */
#define O2N_TITLE_LOG "title.log"

typedef enum {
    O2N_START_GAME,     /* start the game */
    O2N_START_SETTINGS, /* + or - was pressed: open the settings app */
    O2N_START_CLOSE,    /* the title was closed from the HOME menu */
} O2nStartChoice;

/* Shows the start screen (o2n/splash.h) for the game called game (NULL if
   unknown); settings: the settings app can be opened. The display is
   released again before it returns. */
O2nStartChoice o2n_title_start_screen(const char *game, bool settings);

/* The module dump title's start screen, in place of the one above:
   O2N_DUMP_INTRO (o2n/dumpscreen.h) and the game's name, with no
   settings. */
O2nStartChoice o2n_title_dump_intro(const char *game);

/* Whether the settings app at path can be loaded. */
bool o2n_title_settings_ok(const char *path);

/* Runs the settings app (O2N_TITLE_SETTINGS_NRO) inside this process for
   the game in folder, then restarts the title, which then starts the game.
   Returns only when the settings app could not be started: err says why,
   and the title is as it was. */
int o2n_title_run_settings(const char *folder, char *err, size_t errsz);

/* Shows a message until a button is pressed (main.c); log: the log file
   it names, in the game's logs folder. */
void o2n_title_message(const char *title, const char *text, const char *log);

/* O2N_TITLE_LOG: opened when logging is on (o2n_log_get_level), written
   from the log ring, closed. The first open in a run starts it anew, later
   ones add to it. Launcher main thread only. */
void o2n_title_log_open(void);
void o2n_title_log_pump(void);
void o2n_title_log_close(void);
