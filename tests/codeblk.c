/* Shader code blocks: when one is made ahead, and the sizes a load tries
   without waiting for memory (o2n/codeblk.h). Built by tests/test_codeblk.py. */

#include "o2n/codeblk.h"

#include <stdio.h>

#define CHECK(c)                                                                                   \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            printf("failed at line %d: %s\n", __LINE__, #c);                                       \
            return 1;                                                                              \
        }                                                                                          \
    } while (0)

#define MIB (1u << 20)
#define KIB (1u << 10)

/* The sizes a load tries from a whole block for a shader of need bytes;
   returns how many, the last in *last. Fails on a size that does not shrink,
   is not a grain multiple, or is below the need. */
static int sequence(uint32_t need, uint32_t *last, uint32_t *n)
{
    uint32_t prev = 0;
    *n = 0;
    for (uint32_t bs = 4 * MIB; bs; bs = o2n_codeblk_smaller(bs, need)) {
        if (prev && bs >= prev) {
            return 1;
        }
        if (bs % O2N_CODE_GRAIN || bs < need) {
            return 1;
        }
        prev = bs;
        (*n)++;
        if (*n > 64) {
            return 1;
        }
    }
    *last = prev;
    return 0;
}

int main(void)
{
    uint32_t last = 0, n = 0;
    /* A small shader: 4, 2, 1 MiB, 512 and 256 KiB. */
    CHECK(sequence(3000, &last, &n) == 0 && n == 5 && last == O2N_CODE_SMALL_MIN);
    CHECK(o2n_codeblk_smaller(4 * MIB, 3000) == 2 * MIB);
    CHECK(o2n_codeblk_smaller(512 * KIB, 3000) == 256 * KIB);
    CHECK(o2n_codeblk_smaller(256 * KIB, 3000) == 0);
    /* A shader of 1.5 MiB: 4, 2 MiB, then its own size rounded to 64 KiB. */
    CHECK(sequence(1536 * KIB + 100, &last, &n) == 0 && n == 3 && last == 1600 * KIB);
    CHECK(o2n_codeblk_smaller(2 * MIB, 1536 * KIB + 100) == 1600 * KIB);
    /* A shader that needs the whole block: no smaller try. */
    CHECK(o2n_codeblk_smaller(4 * MIB, 4 * MIB) == 0);
    CHECK(o2n_codeblk_smaller(4 * MIB, 4 * MIB - 1) == 0);
    /* Every need up to a block ends at its floor and never repeats a size. */
    for (uint32_t need = 1; need <= 4 * MIB; need += 4093) {
        CHECK(sequence(need, &last, &n) == 0);
        uint32_t floor = o2n_codeblk_round(need);
        floor = floor < O2N_CODE_SMALL_MIN ? O2N_CODE_SMALL_MIN : floor;
        CHECK(last == (floor < 4 * MIB ? floor : 4 * MIB));
    }
    CHECK(o2n_codeblk_round(0xFFFFFFFFu) == 0 && o2n_codeblk_smaller(4 * MIB, 0xFFFFFFFFu) == 0);

    /* Made ahead: off never; half once half full (EVT217); on whenever none
       is spare. Never over a spare, before the first block, or while
       skipping. */
    CHECK(!o2n_codeblk_ahead_due(O2N_CODE_AHEAD_OFF, 4 * MIB, 4 * MIB, false, 0));
    CHECK(!o2n_codeblk_ahead_due(O2N_CODE_AHEAD_HALF, 2 * MIB - 1, 4 * MIB, false, 0));
    CHECK(o2n_codeblk_ahead_due(O2N_CODE_AHEAD_HALF, 2 * MIB, 4 * MIB, false, 0));
    CHECK(o2n_codeblk_ahead_due(O2N_CODE_AHEAD_ON, 0, 4 * MIB, false, 0));
    CHECK(o2n_codeblk_ahead_due(O2N_CODE_AHEAD_ON, 0, 256 * KIB, false, 0));
    CHECK(!o2n_codeblk_ahead_due(O2N_CODE_AHEAD_ON, 4 * MIB, 4 * MIB, true, 0));
    CHECK(!o2n_codeblk_ahead_due(O2N_CODE_AHEAD_ON, 0, 0, false, 0));
    CHECK(!o2n_codeblk_ahead_due(O2N_CODE_AHEAD_ON, 0, 4 * MIB, false, 3));
    CHECK(!o2n_codeblk_ahead_due(O2N_CODE_AHEAD_HALF, 4 * MIB, 4 * MIB, false, 1));
    CHECK(o2n_codeblk_ahead_skip(O2N_CODE_AHEAD_HALF) == 600 &&
          o2n_codeblk_ahead_skip(O2N_CODE_AHEAD_ON) == 60);
    puts("codeblk passed");
    return 0;
}
