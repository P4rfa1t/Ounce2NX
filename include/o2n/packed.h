#pragma once

/*
 * A packed title: an NSP that carries its game's files in its own RomFS
 * (scripts/pack-game.py pack --packed). It is optional; a title without a
 * RomFS finds its game on the SD card as before.
 *
 * The title's RomFS, as libnx mounts it at "romfs:":
 *
 *   ounce2nx/packed.ini        what was packed (O2nPacked)
 *   ounce2nx/Ounce2NX.nro      the settings app
 *   ounce2nx/game/             the read-only part of the game's folder, laid
 *                              out as on the card: game.ini,
 *                              base|updates/<v>/exefs/, its
 *                              romfs.o2n-pack/, dlc/<id>/romfs.o2n-pack/,
 *                              the shader pack files
 *
 * The card stays the one home of what is written and of what the settings
 * apps read: games/<folder>/game.ini, settings.ini, logs/ and the rest. At
 * each start the title installs into the card what is missing there or
 * came from another pack (o2n_packed_install). settings.ini is never
 * written by it. The card's packed.ini names the title's DLC, so the
 * settings app can show them; dlc-off.ini there turns some off. It also says
 * whether the title holds frame generation's network.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "o2n/config.h"
#include "o2n/dlc.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The title's RomFS mount and the folders in it. */
#define O2N_PACKED_ROOT "romfs:/ounce2nx"
#define O2N_PACKED_GAME_DIR O2N_PACKED_ROOT "/game"
/* Frame generation's network, for a game that offers it. The title's own is
   read before the card's (O2N_FG_PACK_PATH). */
#define O2N_PACKED_FG_PACK O2N_PACKED_ROOT "/limitlessnx-network.pack"
/* In the RomFS root, and in the game's card folder once installed. */
#define O2N_PACKED_NAME "packed.ini"
/* The settings app: in the RomFS root and in the card's Ounce2NX folder. */
#define O2N_PACKED_NRO "Ounce2NX.nro"
/* In the game's card folder for a moment: a title's restart after the
   settings app (src/game/title.h). Any title, packed or not. */
#define O2N_RESTART_NAME ".o2n-restart"

/* In the RomFS root: the title's build, O2N_PACKED_STAMP_LEN hex digits that
   no two builds share. An update (pack-game.py --update) leaves the file to
   the title below it and names the build it is for in its packed.ini. */
#define O2N_PACKED_BUILD "build"

#define O2N_PACKED_STAMP_LEN 16 /* hex digits */
/* DLC a packed.ini lists at most; more are left out of the list. */
#define O2N_PACKED_DLC_MAX O2N_DLC_MAX

typedef struct {
    char folder[O2N_NAME_MAX];            /* the game's folder under games/ */
    uint64_t title_id;                    /* the title's own ID */
    char stamp[O2N_PACKED_STAMP_LEN + 1]; /* names this pack's game.ini */
    char runtime[32];                     /* O2N_VERSION of the packing runtime */
    /* The DLC in the title (ounce2nx/game/dlc/<id>), as packed.ini lists
       them: "dlc = <ID in 16 hex digits>", a line each. */
    uint64_t dlc[O2N_PACKED_DLC_MAX];
    uint32_t dlc_count;
    bool network; /* "network = on": the title holds O2N_PACKED_FG_PACK */
    char update[O2N_PACKED_STAMP_LEN + 1]; /* an update: the build it is for */
} O2nPacked;

/* Reads a packed.ini. False when it is missing or lacks folder, title_id or
   stamp, the folder is not a plain name, or a dlc line holds no DLC ID. */
bool o2n_packed_read(const char *path, O2nPacked *out);

/* False when the title in nsp_root (O2N_PACKED_ROOT) is an update on another
   build of the title: the game's files are not where it looks for them. *out
   is filled in any case, as o2n_packed_read does. */
bool o2n_packed_fits(const char *nsp_root, O2nPacked *out);

/* Installs the packed title's card files: games/<folder>/game.ini and
   packed.ini from nsp_root (O2N_PACKED_ROOT) into card_root (O2N_SD_ROOT)
   when the card has none or its packed.ini names another stamp, and
   Ounce2NX.nro when the card has none, one cut short or an older one (by
   version, then by build date). Each file is written to a temporary name
   first. Returns 0 with *out filled, or -1 with err
   set (no card, card full, a broken pack). */
int o2n_packed_install(const char *nsp_root, const char *card_root, O2nPacked *out, char *err,
                       size_t errsz);

/* The first part of it: game.ini and packed.ini, with which the settings app
   lists the game. nsp_root needs only the two (packed.ini, game/game.ini).
   A title holds copies of them in its Control part too, in O2N_PACKED_DIR
   beside its icon and name: the console opens that part of any installed
   title, so an install in the settings app does this before the title's first
   start. */
#define O2N_PACKED_DIR "ounce2nx"
int o2n_packed_enter(const char *nsp_root, const char *card_root, O2nPacked *out, char *err,
                     size_t errsz);

/* In O2N_PACKED_DIR of every title's Control part, packed or not: the
   O2N_VERSION that built the title, as text. The card's packed.ini does not
   answer that: one of the same stamp stays when the title is built again. */
#define O2N_BUILT_NAME "version"
/* The last version whose titles lack the file. A packed one of them can hold
   a packed.ini there, which names its version. */
#define O2N_BUILT_LAST_WITHOUT "0.1.7.1"

/* The O2N_VERSION that built an installed title. False for a title that does
   not say: out is O2N_BUILT_LAST_WITHOUT then. entry: O2N_PACKED_DIR in its
   Control part. */
bool o2n_packed_version(const char *entry, char *out, size_t outsz);

/* What built an installed title, in words: "Ounce2NX 0.1.8", or "Ounce2NX
   0.1.7.1 or older" for a title that does not say. True when that is older
   than version (an O2N_VERSION). */
bool o2n_packed_built(const char *entry, const char *version, char *out, size_t outsz);

/* In the game's card folder: the packed title's DLC turned off in the
   settings app, a DLC ID (16 hex digits) a line. The runtime does not
   serve them; the title's files stay as they are. No file: all on. */
#define O2N_PACKED_DLC_OFF_NAME "dlc-off.ini"

/* The IDs in the off list at path into ids (at most max, each once).
   Lines that hold no DLC ID are skipped. 0 when there is no file. */
uint32_t o2n_packed_dlc_off_read(const char *path, uint64_t *ids, uint32_t max);

/* Turns DLC id on (out of the off list at path) or off (into it). The list
   is written to <path>.tmp first; an empty list removes the file. Returns
   0, or -1 with err set. */
int o2n_packed_dlc_off_set(const char *path, uint64_t id, bool on, char *err, size_t errsz);

#ifdef __cplusplus
}
#endif
