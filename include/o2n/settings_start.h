#pragma once

/*
 * How the settings app was started, and which games are packed.
 *
 * From the homebrew menu it shows every game. A packed title (o2n/packed.h)
 * starts it for its own game with "--title <folder>": the app then opens on
 * that game, and leaving it starts the game. A packed game keeps its files
 * in its title; its card folder holds packed.ini (O2N_PACKED_NAME) beside
 * game.ini, settings.ini and the logs.
 *
 * Plain POSIX, host-tested.
 */

#include <stdbool.h>

#include "o2n/config.h"

typedef struct {
    bool title;               /* started by a packed title (--title given) */
    char folder[O2N_NAME_MAX]; /* its game's folder; "" when the name is not
                                  a card folder name (o2n_remove_folder_ok) */
} O2nSettingsStart;

/* Reads argv (argv[0] is the app's path): "--title <folder>", the first one
   counts. */
void o2n_settings_start(int argc, char *const argv[], O2nSettingsStart *out);

/* True when root/games/<folder>/packed.ini is a file: the game's files are
   in its installed title, not on the card. */
bool o2n_settings_packed(const char *root, const char *folder);
