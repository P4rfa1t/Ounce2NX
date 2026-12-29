#pragma once

/*
 * Version and DLC: which of a game's versions on the SD card its title
 * boots, and which of its DLC are served. The settings app shows and
 * changes them; the desktop app's copy (scripts/sdftp.py) writes the files
 * read here. docs/usage.md, Settings app.
 *
 * Versions: games/<folder>/base and games/<folder>/updates/<n>. A parked
 * version has .off after its name, or .off-2, .off-3... when that name is
 * taken. The runtime boots the highest updates/<n> with exefs/main, else
 * base (o2n_dump_discover): the active version. Each version folder of a
 * profile of several versions holds its own game.ini, with
 * "game_version = <name>" when the profile names the version. The top
 * games/<folder>/game.ini is the active version's.
 *
 * DLC: dlc/<id> is on (served), dlc/<id>.off is off. <id> is the DLC's
 * title ID in 16 hex digits, either case (o2n/dlc.h).
 *
 * A switch stopped half way (the console off, the app closed) is finished
 * by running it again; o2n_content_repair puts the top game.ini right.
 * Plain POSIX, host-tested.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "o2n/dlc.h"

#define O2N_CONTENT_VERSION_MAX 16
#define O2N_CONTENT_DLC_MAX O2N_DLC_MAX
/* game_version's text at most, with the terminator; a longer one is cut. */
#define O2N_GAME_VERSION_MAX 48
/* The file a switch writes first: the next top game.ini. */
#define O2N_GAME_INFO_NEXT "game.ini.new"

typedef struct {
    char dir[40];    /* from the game's folder: "base", "updates/131072.off-2" */
    bool update;     /* updates/<n>; else the base game */
    uint32_t number; /* the update's number; 0 for the base game */
    bool parked;     /* a .off name */
    bool active;     /* the version the runtime boots */
    /* It can be switched to: it has exefs/main and its own game.ini with
       the top one's title_id, its name without .off is free (or it is not
       parked), and no version listed before it has the same number. */
    bool switchable;
    char name[O2N_GAME_VERSION_MAX]; /* game_version in its own game.ini, or "" */
} O2nContentVersion;

typedef struct {
    uint64_t id;
    uint32_t index; /* id & 0xfff */
    bool on;        /* dlc/<id> is there; else only dlc/<id>.off */
} O2nContentDlc;

typedef struct {
    uint64_t title_id; /* the top game.ini's; 0 when it has none */
    /* Base first, then the updates by number; for one number the plain
       folder first, then .off, then .off-2 and on. */
    O2nContentVersion v[O2N_CONTENT_VERSION_MAX];
    uint32_t count;
    int active;          /* index of the active version in v, or -1 */
    uint32_t switchable; /* how many versions can be switched to */
    O2nContentDlc dlc[O2N_CONTENT_DLC_MAX]; /* by ID */
    uint32_t dlc_count;
} O2nContent;

/* Reads a game's versions and DLC from root/games/<folder>. Returns -1 with
   a message for a folder name that is not allowed (o2n_remove_folder_ok). */
int o2n_content_read(const char *root, const char *folder, O2nContent *c, char *err,
                     size_t errsz);

/* A version as the desktop app names it: "Version 2.0.1a (update 131072)",
   "Version 1.0.0 (base game)", else "Update 131072" or "Base game". */
void o2n_content_label(const O2nContentVersion *v, char *out, size_t size);
/* Shorter, for the switch question: "Version 2.0.1a", "Update 131072",
   "Base game". */
void o2n_content_short_label(const O2nContentVersion *v, char *out, size_t size);

/* Makes version `dir` (O2nContentVersion.dir) the one the title boots:
   a. checks its own game.ini (the top one's title_id) and writes it to
      game.ini.new;
   b. parks every other unparked version folder (the first free .off,
      .off-2...), then gives `dir` its name without .off; when a rename
      fails, the renames done are undone;
   c. puts game.ini.new in place of the top game.ini.
   The shader pack, the movie pack and settings.ini stay. Runs
   o2n_content_repair first, so a switch stopped at any point is finished by
   running it again. Refuses, before any change, a version without
   exefs/main, one without its own game.ini with the top one's title_id,
   and one whose name without .off is taken. Returns 0, or -1 with a
   message. */
int o2n_content_switch(const char *root, const char *folder, const char *dir, char *err,
                       size_t errsz);

/* For tests: called before each change a switch makes, numbered from 0.
   O2N_CONTENT_GO lets it run; O2N_CONTENT_STOP stops the switch there,
   nothing undone (the console turned off); O2N_CONTENT_FAIL makes that
   change fail as the card would refuse it. */
enum { O2N_CONTENT_GO, O2N_CONTENT_STOP, O2N_CONTENT_FAIL };
typedef int (*O2nContentStep)(void *ctx, uint32_t change);
int o2n_content_switch_steps(const char *root, const char *folder, const char *dir,
                             O2nContentStep step, void *ctx, char *err, size_t errsz);

/* Turns DLC `id` on (dlc/<id>.off back to dlc/<id>) or off (dlc/<id> to
   dlc/<id>.off). Turning one off deletes an older dlc/<id>.off first.
   Nothing to do when it is so already. Returns 0, or -1 with a message. */
int o2n_content_dlc_set(const char *root, const char *folder, uint64_t id, bool on, char *err,
                        size_t errsz);

/* A packed game (o2n/packed.h): no versions to switch; its DLC are those
   its card packed.ini lists (the title's own), each on unless dlc-off.ini
   in its card folder names it. Returns -1 with a message when the folder
   is not a game's or its packed.ini cannot be read. */
int o2n_content_read_packed(const char *root, const char *folder, O2nContent *c, char *err,
                            size_t errsz);

/* Turns a packed game's DLC `id` on or off: out of or into dlc-off.ini in
   its card folder. Returns 0, or -1 with a message. */
int o2n_content_packed_dlc_set(const char *root, const char *folder, uint64_t id, bool on,
                               char *err, size_t errsz);

/* Puts the top game.ini right: with no top game.ini, a game.ini.new left
   by a stopped switch takes its place; when the active version has its own
   game.ini with the top one's title_id and the top one differs from it, the
   top one is replaced by it. A game.ini.new left over is deleted.
   *changed is set when the top game.ini was replaced. Returns 0, or -1 with
   a message. */
int o2n_content_repair(const char *root, const char *folder, bool *changed, char *err,
                       size_t errsz);
