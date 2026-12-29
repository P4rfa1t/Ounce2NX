#pragma once

/*
 * Arena layout for the game's modules.
 *
 * Modules are placed in load order (rtld, main, subsdk*, sdk), each at a
 * page-aligned offset. This matches how the system loader lays out a
 * process's static modules, except that the base is wherever the launcher
 * maps the arena.
 *
 * The words the rewriter and the hooks change branch into a patch area, and
 * a B or BL reaches 128 MiB either way. One area after the last module serves
 * every game whose modules are smaller than that together. A larger game gets
 * more of them, between its modules, as few as reach all of its code; the
 * modules behind one move up by its size. The game never sees an area: the
 * gate reports it as inaccessible, and rtld, which finds the modules by
 * querying the address space, steps over it.
 *
 * What no area can reach is code more than 128 MiB behind its module's start
 * and more than 128 MiB before its end: a module's own parts cannot move.
 */

#include <stdint.h>

#include "o2n/dump.h"
#include "o2n/nso.h"
#include "o2n/patch.h"
#include "o2n/rewrite.h"

/* How far a B or BL reaches, forward or back. */
#define O2N_BRANCH_REACH (128ull << 20)
/* One place before each module and one after the last. */
#define O2N_PATCH_AREAS_MAX (O2N_MAX_MODULES + 1)

typedef struct {
    char name[12];
    O2nNsoHeader hdr;
    uint64_t offset;      /* from the arena start */
    uint64_t size;        /* image + BSS, page aligned */
    uint64_t patch_words; /* what its rewrite may take (o2n_rewrite_scan), set by the caller */
} O2nModuleLayout;

typedef struct {
    uint64_t offset, size;
    uint32_t before; /* the module it stands before (O2nArenaLayout.count: after the last) */
} O2nPatchArea;

typedef struct {
    O2nModuleLayout mod[O2N_MAX_MODULES];
    uint32_t count;
    /* In address order, matching the rewrite target chain. */
    O2nPatchArea area[O2N_PATCH_AREAS_MAX];
    uint32_t area_count;
    uint64_t modules_end; /* the end of the last module */
    uint64_t total_size;
    uint64_t far_bytes;   /* code out of every area's reach (0: none), */
    uint32_t far_module;  /* the first of it: its module */
    uint64_t far_offset;  /* and place in that */
} O2nArenaLayout;

/* Adds a module after the previous ones. */
void o2n_layout_add(O2nArenaLayout *l, const char *name, const O2nNsoHeader *hdr);

/* Places the patch areas and computes the total. Each area has room for the
 * rewrite of every module it reaches, `more_words` for hooks and the cave,
 * and slack. The modules' offsets change when an area stands before them:
 * o2n_layout_move moves what is loaded already. */
void o2n_layout_finish(O2nArenaLayout *l, uint64_t more_words);

/* Choose one aligned cave that can encode every active branch across its
 * boundary. On success the selected target's cursor points to the cave. */
O2nRewriteTarget *o2n_layout_cave(const O2nArenaLayout *l, O2nRewriteTarget *targets,
                                  uint32_t bytes, const O2nCode *code, const O2nPatch *patches,
                                  uint32_t count, char *err, size_t errsz);

/* Moves the modules, loaded at base back to back, to their final offsets,
 * and clears the patch areas. base has room for total_size bytes. */
void o2n_layout_move(const O2nArenaLayout *l, uint8_t *base);
