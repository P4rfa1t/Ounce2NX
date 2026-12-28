#pragma once

/*
 * A player's own patches for a game: word patches somebody else made, such as
 * a cheat overlay's, in a file of their own beside game.ini. The game's
 * profile never holds them.
 *
 *   sdmc:/switch/ounce2nx/games/<folder>/patches.ini
 *
 *   module_id = main <build ID>
 *   patch = <module>+0x<offset> 0x<old word> 0x<new word> [note]
 *   code = cave+0x<offset> <word> [<word> ...]
 *   end
 *
 * The patch and code lines are the profile's (o2n/patch.h). Three things
 * differ: module "cave" is an area of the file's own, apart from the
 * profile's cave; the build ID says which update of the game the words are
 * for; and "end" closes the file, so one that was cut short shows.
 *
 * All or nothing: whatever is wrong with the file, no word of it is written
 * and the game starts as without it. It never stops the boot. The runtime
 * and the profile come first: a file that changes a word they use, or one
 * they would use with another choice of the settings, is left out.
 *
 * Boot reads the file and checks all it can before it lays the modules out
 * (o2n_patch_file_load, o2n_patch_file_check), so one that is left out there
 * takes no room. The hooks and the distances of its branches are known after
 * the profile's patches: o2n_patch_file_place checks those, then writes.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "o2n/config.h"
#include "o2n/layout.h"
#include "o2n/patch.h"
#include "o2n/rewrite.h"

#define O2N_PATCH_FILE_NAME "patches.ini"
#define O2N_PATCH_FILE_MAX (256u << 10) /* bytes, more than all lines it may have take */
#define O2N_PATCH_FILE_WHY 176          /* a reason, for one line of the log */

/* About 100 KiB: on the heap, and only while a game with a file boots. */
typedef struct {
    struct {
        char module[O2N_PATCH_MODULE_MAX];
        uint8_t id[32];
        uint32_t len, line;
    } id[O2N_MAX_MODULES];
    uint32_t id_count;
    O2nPatch patch[O2N_PATCH_MAX];
    uint32_t patch_line[O2N_PATCH_MAX];
    uint32_t patch_count;
    O2nCode code;
    uint32_t code_line[O2N_CODE_BRANCH_MAX]; /* of code.branch */
    uint32_t area; /* bytes of its own area (0: none), a multiple of 4 */
} O2nPatchFile;

/* Parses a file's text (len bytes, and room for one more; it is changed).
   Returns 0, or -1 with the reason in why. */
int o2n_patch_file_parse(O2nPatchFile *pf, char *text, size_t len, char *why, size_t whysz);

/* Reads the file at path into *out (freed with free). Returns 1, 0 without a
   file, or -1 with the reason in why; *out is NULL then. */
int o2n_patch_file_load(const char *path, O2nPatchFile **out, char *why, size_t whysz);

/* Checks the file against the game's modules as they are in its dump (at
   lay's offsets from image, before the rewrite) and against the profile.
   Returns 0, or -1 with the reason in why. */
int o2n_patch_file_check(const O2nPatchFile *pf, const O2nArenaLayout *lay, const uint8_t *image,
                         const O2nRewriteOptions *opt, const O2nGameInfo *gi, char *why,
                         size_t whysz);

/* Writes the words into the rewritten, hooked and patched image, which runs
   at addr, and into the file's own area (pf->area bytes, 16-byte aligned,
   running at area_addr). Returns the number of words, or -1 with the reason
   in why and nothing written. */
int o2n_patch_file_place(O2nPatchFile *pf, const O2nArenaLayout *lay, uint8_t *image,
                         uint64_t addr, uint32_t *area, uint64_t area_addr, char *why,
                         size_t whysz);
