/* o2n_alias_keep_start: without lazy memory, the range at the top of the
   alias region the runtime keeps for its own physical mappings (its GPU
   arena and video memory), hidden from the game (gate.c GetInfo 3/28/29). */
#include "o2n/alias_view.h"

#include <assert.h>

int main(void)
{
    const uint64_t mib = 1ull << 20, gib = 1ull << 30, step = 8 * mib, keep = 768 * mib;
    uint64_t alias = 5 * gib, size = 64 * gib;

    /* An aligned region: the range ends at the region's end. */
    uint64_t start = o2n_alias_keep_start(alias, size, step, keep);
    assert(start == alias + size - keep);
    /* The game's view then ends at the range (o2n_alias_end with no heap
       side or arena past it) and the SDK's extra tail is clipped to it. */
    uint64_t visible = start - alias;
    assert(o2n_alias_extra(size, visible, 0) == 0);
    assert(o2n_alias_extra(size, visible, size) == visible);

    /* An end that is not a multiple of the step: rounded down to it. */
    start = o2n_alias_keep_start(alias, size + 3 * mib, step, keep);
    assert(start == alias + size - keep);
    assert(start % step == 0);

    /* The range never takes more than half the region. */
    assert(o2n_alias_keep_start(alias, 2 * keep, step, keep) == alias + keep);
    assert(o2n_alias_keep_start(alias, 2 * keep - step, step, keep) == 0);
    assert(o2n_alias_keep_start(alias, 0, step, keep) == 0);
    assert(o2n_alias_keep_start(0, 0, step, keep) == 0);
    assert(o2n_alias_keep_start(alias, size, step, 0) == 0);
    return 0;
}
