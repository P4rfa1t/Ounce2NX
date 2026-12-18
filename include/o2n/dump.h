#pragma once

/*
 * Raw dump discovery.
 *
 * Accepted layouts under a game folder:
 *   base/exefs, base/romfs, updates/<decimal version>/{exefs,romfs}
 *   exefs, romfs                      (bare dump)
 * The highest update with an exefs with `main` provides the ExeFS. RomFS
 * is picked independently. At each level a published romfs.o2n-img takes
 * precedence over romfs; base and the bare dump are fallbacks.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "o2n/config.h"

#define O2N_MAX_MODULES 13 /* rtld, main, subsdk0..9, sdk */

typedef struct {
    char name[O2N_NAME_MAX];
    char dir[O2N_PATH_MAX];
    char exefs[O2N_PATH_MAX];
    char romfs[O2N_PATH_MAX]; /* empty if none */
    uint32_t exefs_version;   /* 0 for base or bare */
    uint32_t romfs_version;
    bool has_npdm;
    uint32_t module_count;
    char modules[O2N_MAX_MODULES][12]; /* in load order */
} O2nDump;

/* Fills `dump` from one game folder. Returns 0 or -1 with a reason. */
int o2n_dump_discover(const char *game_dir, O2nDump *dump, char *err, size_t errsz);

/* Takes the named modules out of dump->modules, keeping the order of the
   rest (game.ini exefs_hide). Returns how many were there. */
uint32_t o2n_dump_hide(O2nDump *dump, const char (*names)[12], uint32_t count);

/* Lists subfolders of games_dir (sorted, at most `cap`). */
int o2n_dump_list(const char *games_dir, char names[][O2N_NAME_MAX], int cap);
