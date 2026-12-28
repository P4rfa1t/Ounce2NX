/*
 * The descriptor a texture's last registration made (nvn.c register_tex).
 * A game may take new ids for the textures of each draw and so register the
 * same textures with the same views every frame: such a registration gets a
 * copy of the last one's descriptor instead of a new one. Portable: tested
 * on the host.
 */
#ifndef O2N_DESCKEEP_H
#define O2N_DESCKEEP_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint32_t d[8];    /* the descriptor */
    uint64_t view[2]; /* the game's view it is of (o2n_desc_what: with one) */
    uint32_t what;    /* o2n_desc_what; 0: none kept */
    uint32_t pad;
} O2nDescKept;

/* What a descriptor is: of a texture or an image, with or without a view. */
static inline uint32_t o2n_desc_what(bool image, bool view)
{
    return 1u | (image ? 2u : 0u) | (view ? 4u : 0u);
}

/* Whether the kept descriptor is the one for this registration. view: the
   game's 16 bytes, unread unless what says there is a view. */
static inline bool o2n_desc_same(const O2nDescKept *k, uint32_t what, const uint64_t view[2])
{
    return k->what == what &&
           (!(what & 4u) || ((k->view[0] ^ view[0]) | (k->view[1] ^ view[1])) == 0);
}

static inline void o2n_desc_keep(O2nDescKept *k, uint32_t what, const uint64_t view[2],
                                 const uint32_t d[8])
{
    for (int i = 0; i < 8; i++) {
        k->d[i] = d[i];
    }
    k->view[0] = what & 4u ? view[0] : 0;
    k->view[1] = what & 4u ? view[1] : 0;
    k->what = what;
}

#endif
