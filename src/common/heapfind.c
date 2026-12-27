/* Finds the function of the game's heap library that the runtime hooks
   (o2n/heapfree.h) by its code. Portable; startup only. */

#include "o2n/codec.h"
#include "o2n/heapfree.h"
#include "o2n/util.h"

#include <string.h>

/* The builds of the function known here. It calls nothing and branches only
   within itself, so its code is the same wherever it lies. Another build needs
   a look at its code and at the places that call it before it gets a line
   (docs/profile.md, What the game's heaps free). */
static const O2nKnownCode k_heap_free[] = {
    {0x39433408u, 161,
     {0xaf, 0x31, 0x2c, 0x23, 0x9c, 0x59, 0x03, 0x53, 0xac, 0x57, 0x20,
      0x79, 0x29, 0x69, 0x83, 0x94, 0x80, 0x94, 0x6e, 0x59, 0x02, 0xad,
      0xd5, 0x54, 0x1d, 0xc4, 0x96, 0xfb, 0xf8, 0x82, 0xd5, 0xed}},
};

uint32_t o2n_known_code_find(const uint32_t *text, uint64_t words, const O2nKnownCode *known,
                             uint32_t n, uint64_t *off)
{
    uint32_t found = 0;
    for (uint32_t k = 0; k < n; k++) {
        const O2nKnownCode *c = &known[k];
        for (uint64_t i = 0; i + c->words <= words; i++) {
            if (text[i] != c->first) {
                continue;
            }
            uint8_t sha[32];
            o2n_sha256(&text[i], (size_t)c->words * 4, sha);
            if (memcmp(sha, c->sha256, sizeof(sha)) == 0) {
                *off = i * 4;
                found++;
            }
        }
    }
    return found;
}

uint32_t o2n_heap_free_find(const uint32_t *text, uint64_t words, uint64_t *off)
{
    return o2n_known_code_find(text, words, k_heap_free, O2N_ARRAY_SIZE(k_heap_free), off);
}
