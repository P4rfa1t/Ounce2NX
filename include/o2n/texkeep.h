/*
 * Textures the game finalized whose images stay usable for a while
 * (nvn_dk.c, NC_TEX_FINI). NVN's commands hold a texture's GPU address, so
 * a game may record a command buffer that renders to or reads a texture,
 * finalize the texture, and submit the command buffer after. The runtime's
 * records name a texture by its slot, so a finalized slot normally keeps its
 * image until O2N_TEX_KEEP later finalizations have passed. The service can
 * drop entries earlier when destroying their pool or reclaiming aged partial
 * GPU blocks after a queue fence. Portable: tested on the host.
 */
#ifndef O2N_TEXKEEP_H
#define O2N_TEXKEEP_H

#include <stdbool.h>
#include <stdint.h>

#define O2N_TEX_KEEP 2048u

typedef struct {
    uint32_t slot[O2N_TEX_KEEP]; /* 0: empty */
    uint64_t n;                  /* slots added so far */
} O2nTexKeep;

/* Adds a finalized slot. Returns the slot that leaves the ring, to be freed
   now (0: none). */
uint32_t o2n_tex_keep_add(O2nTexKeep *k, uint32_t slot);

/* Takes out every kept slot for which drop(slot, arg) holds (drop frees it).
   Returns how many. */
uint32_t o2n_tex_keep_drop(O2nTexKeep *k, bool (*drop)(uint32_t slot, void *arg), void *arg);

#endif
