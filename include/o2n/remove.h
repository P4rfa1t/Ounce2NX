#pragma once

/*
 * Remove: what the settings app deletes of one game on the SD card, by part,
 * or all of it (Uninstall game). The same parts and rules as scripts/sdftp.py
 * rm-game; docs/usage.md, Removing a game.
 *
 * Only these paths can go (o2n_remove_allowed): games/<folder>/ and what is
 * in it, and install/<title>.nsp (and its .part). Never the settings app,
 * card-id, the shared logs/, other games or the games/ and install/ folders.
 * The installed title is the system's: the player deletes it in System
 * Settings.
 *
 * Plain POSIX, host-tested; links are deleted, never followed.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "o2n/config.h"

enum {
    O2N_RM_ROMFS,    /* Game data: every version's romfs/, parked ones too */
    O2N_RM_OTHER,    /* Other versions: every parked version folder (base.off*,
                        updates/<n>.off*), whole, or only those of the versions
                        chosen (O2nRemoveItems); the one the runtime boots stays */
    O2N_RM_DLC,      /* DLC: dlc/, every DLC in it, turned off ones too, or only
                        the DLC chosen (dlc/<id> and dlc/<id>.off) */
    O2N_RM_CODE,     /* Game code: every version's exefs/ and its own game.ini, modules/ */
    O2N_RM_PACK,     /* Shader pack: its parts, the fix pack, shaders.alt.pack, shaders.sbuf,
                        shaders.gsfold, the warm list */
    O2N_RM_FIX,      /* Shader fix pack: shaders.fix.pack only */
    O2N_RM_MOVIES,   /* Movie pack */
    O2N_RM_LOGS,     /* Logs: the game's logs/ and drawdump.txt */
    O2N_RM_SETTINGS, /* Settings: settings.ini, settings.ext.ini and their backups */
    O2N_RM_TITLE,    /* Title (NSP): install/<title>.nsp, the file to install */
    O2N_RM_PARTS,
    O2N_RM_GAME = O2N_RM_PARTS /* Uninstall: the whole folder and the title */
};

#define O2N_RM_BIT(part) (1u << (part))
#define O2N_RM_TARGET_MAX 256
#define O2N_RM_ITEM_MAX 64

typedef struct {
    char path[O2N_PATH_MAX];
    uint8_t part; /* O2N_RM_* */
    bool dir;
} O2nRemoveTarget;

typedef struct {
    O2nRemoveTarget t[O2N_RM_TARGET_MAX];
    uint32_t count;
} O2nRemovePlan;

/* Single versions and DLC: the parked versions (0 the base game, else the
   update's number) and the DLC IDs (on or off), each in ascending order. */
typedef struct {
    uint32_t version[O2N_RM_ITEM_MAX];
    uint32_t versions;
    uint64_t dlc[O2N_RM_ITEM_MAX];
    uint32_t dlcs;
} O2nRemoveItems;

/* The label of a part ("Game data"); O2N_RM_GAME is "Uninstall game". */
const char *o2n_remove_title(unsigned part);

/* The title's file name without .nsp from game.ini's name: its letters,
   digits, spaces and ._()- , trimmed; the folder when nothing is left
   (o2n_profile.title_name). */
void o2n_title_file_name(const char *name, const char *folder, char *out, size_t size);

/* A card folder name a game can have: 1 to 64 of A-Z a-z 0-9 . _ - , not
   "." or "..". */
bool o2n_remove_folder_ok(const char *folder);

/* True only for root/games/<folder>, a path inside it without empty, "."
   or ".." parts, and root/install/<title>.nsp(.part). */
bool o2n_remove_allowed(const char *root, const char *folder, const char *title,
                        const char *path);

/* The files and folders on the card of the parts in `parts` (bits of
   O2N_RM_BIT, O2N_RM_GAME for everything), in the order they go; only those
   that exist. A path inside a folder already in the plan is not listed
   again (Other versions goes first). `title` may be NULL or empty (the title's name is unknown).
   Returns -1 with a message for a folder name that is not allowed or too
   many targets. */
int o2n_remove_plan(const char *root, const char *folder, const char *title, uint32_t parts,
                    O2nRemovePlan *plan, char *err, size_t errsz);

/* As o2n_remove_plan; with `only`, Other versions takes only the parked
   folders of the versions in only->version (every copy of each: .off,
   .off-2...) and DLC only dlc/<id> and dlc/<id>.off of the IDs in
   only->dlc. An empty list there: all of them, as without `only`. */
int o2n_remove_plan_items(const char *root, const char *folder, const char *title,
                          uint32_t parts, const O2nRemoveItems *only, O2nRemovePlan *plan,
                          char *err, size_t errsz);

/* The parked versions and the DLC of root/games/<folder> that can be
   chosen one by one. Returns -1 with a message for a folder name that is
   not allowed. */
int o2n_remove_items(const char *root, const char *folder, O2nRemoveItems *out, char *err,
                     size_t errsz);

/* Called after each file or folder deleted, with the count so far. */
typedef void (*O2nRemoveProgress)(void *ctx, uint32_t removed);

/* Deletes the plan's targets in order, then the version folders, updates/
   and dlc/ that are left empty. Each target leaves its folder's file list
   (o2n_files_forget). Stops at the first file it cannot
   delete: -1 with "<path>: <reason>"; running it again goes on from there.
   A target already gone counts as done. */
int o2n_remove_run(const char *root, const char *folder, const char *title,
                   const O2nRemovePlan *plan, O2nRemoveProgress progress, void *ctx, char *err,
                   size_t errsz);

/* Deletes one file or folder inside root/games/<folder> (o2n_remove_allowed),
   a folder with everything in it, and takes it out of its folder's file
   list (o2n_files_forget). Gone already: done. Returns 0, or -1 with
   "<path>: <reason>". */
int o2n_remove_path(const char *root, const char *folder, const char *path, char *err,
                    size_t errsz);
