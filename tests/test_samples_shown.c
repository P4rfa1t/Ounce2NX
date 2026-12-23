/* o2n_samples_shown_next (o2n/samples_shown.h): the counts written for a
   samples-passed report with emulator_compat on. Every one is above the one
   before by more than a 1080p frame's pixels, and neither a count nor the
   count between two of them reads 0, in 64 or in 32 bits.

   gcc -std=c11 -Wall -Wextra -Werror -Iinclude tests/test_samples_shown.c \
       -o /tmp/t && /tmp/t */

#include <assert.h>
#include <stdint.h>

#include "o2n/samples_shown.h"

int main(void)
{
    uint64_t seq = 0, prev = 0;

    /* The first count is already above 0. */
    prev = o2n_samples_shown_next(&seq);
    assert(prev >= 1920u * 1080u);
    assert((uint32_t)prev != 0);

    /* Past the first wrap of the low 32 bits (about every 1024 counts). */
    for (int i = 0; i < 5000; i++) {
        uint64_t v = o2n_samples_shown_next(&seq);
        assert(v > prev);
        assert(v - prev >= 1920u * 1080u);
        assert((uint32_t)v != 0);
        assert((uint32_t)(v - prev) >= 1920u * 1080u);
        prev = v;
    }
    return 0;
}
