#include "o2n/mem_wait.h"
#include <assert.h>
#include <stdio.h>

int main(void)
{
    assert(!o2n_pool_margin(1024));
    assert(o2n_pool_margin(0x780000) == (15ull << 20));
    assert(o2n_pool_margin(UINT64_MAX) == (64ull << 20));
    uint32_t pending = 0;
    for (unsigned i = 0; i < 64; ++i) {
        for (unsigned j = 1; j <= 32; j *= 2) {
            if (i & j) {
                o2n_wait_post(&pending, j);
            }
        }
        uint32_t got = o2n_wait_take(&pending);
        assert(got == i && !pending);
        o2n_wait_post(&pending, O2N_WAIT_THREADS);
        assert(o2n_wait_yield_to_card(got, true) == !(i & 17u));
        assert(!o2n_wait_yield_to_card(got, false));
        assert(o2n_wait_take(&pending) == O2N_WAIT_THREADS);
        o2n_wait_post(&pending, O2N_WAIT_CARD | O2N_WAIT_RESTORE);
        got = o2n_wait_take(&pending);
        assert(o2n_wait_yield_to_card(got, true) && !pending);
        o2n_wait_post(&pending, O2N_WAIT_GPU | O2N_WAIT_CARD);
        assert(!o2n_wait_yield_to_card(o2n_wait_take(&pending), true));
    }
    O2nOwnerWatch w = {0};
    assert(!o2n_wait_stuck(&w, 3, 0, 9, 4));
    assert(!o2n_wait_stuck(&w, 3, 0, 12, 4));
    assert(o2n_wait_stuck(&w, 3, 0, 13, 4));
    assert(!o2n_wait_stuck(&w, 3, 1, 14, 4));
    assert(!o2n_wait_stuck(&w, 4, 1, 20, 4));
    assert(!o2n_wait_stuck(&w, 0, 1, 30, 4));
    puts("memory wake masks, concurrent repost and owner progress passed");
}
