#include <assert.h>
#include <stdint.h>

#include "romfs_ahead.h"

#define READ 4096u

int main(void)
{
    O2nRomfsAhead state = {0};
    O2nRomfsReadPlan plan = o2n_romfs_ahead_plan(&state, 0, 0, 1u << 20, READ);
    assert(plan.size == READ && !plan.hit && !plan.refill);
    plan = o2n_romfs_ahead_plan(&state, 0, READ, (1u << 20) - READ, READ);
    assert(!plan.hit && plan.refill == O2N_ROMFS_AHEAD_CAP);
    state.start = READ;
    state.buffered = plan.refill;
    plan = o2n_romfs_ahead_plan(&state, 0, 2 * READ, (1u << 20) - 2 * READ, READ);
    assert(plan.hit && plan.skip == READ && !plan.refill);
    plan = o2n_romfs_ahead_plan(&state, 0, READ, (1u << 20) - READ, READ);
    assert(!plan.hit && !plan.refill && !state.buffered); /* seek inside the window */
    plan = o2n_romfs_ahead_plan(&state, 0, 2 * READ, 1u << 20, O2N_ROMFS_AHEAD_SMALL + 1);
    assert(!plan.hit && !plan.refill && !state.sequential);

    const uint64_t end = 1u << 21;
    plan = o2n_romfs_ahead_plan(&state, 0, end - 2 * READ - 17, 2 * READ + 17, READ);
    assert(!plan.hit && !plan.refill);
    plan = o2n_romfs_ahead_plan(&state, 0, end - READ - 17, READ + 17, READ);
    assert(plan.refill == READ + 17); /* never fetch beyond the chunk */
    state.start = end - READ - 17;
    state.buffered = plan.refill;
    plan = o2n_romfs_ahead_plan(&state, 0, end - 17, 17, READ);
    assert(plan.hit && plan.size == 17 && plan.skip == READ);
    plan = o2n_romfs_ahead_plan(&state, 1, 0, 2 * READ, READ - 17);
    assert(!plan.hit && !plan.refill && plan.size == READ - 17);
    plan = o2n_romfs_ahead_plan(&state, 1, READ - 17, READ + 17, READ);
    assert(!plan.hit && plan.refill == READ + 17);
    /* A short speculative read could only cache the bytes actually returned. */
    state.start = READ - 17;
    state.buffered = READ + 8;
    plan = o2n_romfs_ahead_plan(&state, 1, 2 * READ - 17, 17, READ);
    assert(!plan.hit && !plan.refill && plan.size == 17);
    plan = o2n_romfs_ahead_plan(&state, 1, 2 * READ, 0, READ);
    assert(!plan.hit && !plan.refill && !plan.size && !state.sequential);
    return 0;
}
