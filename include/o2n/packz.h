#pragma once

/*
 * Unpacks the entries of a compressed shader pack (o2n/nvn_pack.h,
 * O2N_PACK_MAGIC_Z): a raw deflate stream (RFC 1951) of the entry with the
 * scheduling words of its code moved before the instructions.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define O2N_INFLATE_LIT_BITS 9u
#define O2N_INFLATE_DIST_BITS 8u
#define O2N_INFLATE_LIT_ENTS 852u /* the most a complete code of 286 symbols needs */
#define O2N_INFLATE_DIST_ENTS 402u /* and one of 32 */

/* The decoder's tables: about 5 KiB, kept off the threads' stacks. One per
   thread that unpacks. */
typedef struct {
    uint32_t lit[O2N_INFLATE_LIT_ENTS];
    uint32_t dist[O2N_INFLATE_DIST_ENTS];
} O2nInflate;

/* Unpacks a raw deflate stream that holds exactly nout bytes into out; the
   stream may end before in + nin (padding). False when it is damaged, cut
   short or holds another number of bytes. */
bool o2n_inflate(O2nInflate *w, const uint8_t *in, size_t nin, uint8_t *out, size_t nout);

/* Unpacks one entry of size bytes (O2nPackIndex.size) stored in nin bytes at
   in. tmp holds size bytes for the work; out receives the entry and may be
   in, when its buffer holds the larger of the two. */
bool o2n_pack_unpack(O2nInflate *w, const uint8_t *in, size_t nin, uint8_t *tmp, uint8_t *out,
                     uint32_t size);
