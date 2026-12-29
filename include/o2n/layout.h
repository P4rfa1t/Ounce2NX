#pragma once

/*
 * Arena layout for the game's modules.
 *
 * Static modules keep their segment offsets and load order. The patch
 * areas sit outside their images, with one area assigned to each module.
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
    uint64_t offset; /* from the arena start */
    uint64_t size;   /* image + BSS, page aligned */
    uint64_t patch_words; /* rewrite scan budget */
    uint32_t patch_area;
    bool partitioned; /* validate individual ranges during emission */
} O2nModuleLayout;

typedef struct {
    uint64_t offset, size;
    uint32_t before; /* the module it stands before (O2nArenaLayout.count: after the last) */
} O2nPatchArea;

typedef struct {
    O2nModuleLayout mod[O2N_MAX_MODULES];
    uint32_t count;
    O2nPatchArea patch[O2N_MAX_MODULES];
    uint32_t patch_count;
    uint32_t cave_area; /* preferred until o2n_layout_cave selects the final area */
    uint64_t modules_end;
    uint64_t total_size;
    uint64_t far_bytes;   /* code out of every area's reach (0: none), */
    uint32_t far_module;  /* the first of it: its module */
    uint64_t far_offset;  /* and place in that */
} O2nArenaLayout;

/* Adds a module after the previous ones. */
void o2n_layout_add(O2nArenaLayout *l, const char *name, const O2nNsoHeader *hdr);

/* Plans reachable patch areas including hooks and the profile cave. Existing
 * module bytes can move to the returned offsets in reverse module order.
 * Returns false if an individual text segment cannot reach its area. */
bool o2n_layout_finish(O2nArenaLayout *l, uint64_t hook_words, uint64_t cave_words);

/* Boot can defer the reach proof for a private prefix to the partitioned
 * emitter. Callers without access to the text must use the strict API. */
bool o2n_layout_plan(O2nArenaLayout *l, uint64_t hook_words, uint64_t cave_words);

/* After rewrites and hooks, choose one aligned cave for all code lines and
 * active boot patches. On success advance only the selected area's cursor
 * to the start of the cave. The caller writes and accounts for its words. */
bool o2n_layout_cave(O2nArenaLayout *l, O2nRewriteTarget *targets, uint32_t bytes,
                     const O2nCode *code, const O2nPatch *patches, uint32_t count,
                     char *err, size_t errsz);
