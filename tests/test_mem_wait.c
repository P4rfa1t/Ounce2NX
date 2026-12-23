#include "o2n/mem_wait.h"
#include <assert.h>
#include <stdio.h>

static void check_relief(void)
{
    uint32_t restore = O2N_WAIT_MAP | O2N_WAIT_RESTORE;
    assert(o2n_wait_repost_pressure(restore | O2N_WAIT_CARD | O2N_WAIT_LOCK) == restore);
    assert(!o2n_wait_repost_pressure(O2N_WAIT_RESTORE | O2N_WAIT_CARD));
    assert(o2n_wait_repost_pressure(O2N_WAIT_GPU) == O2N_WAIT_GPU);
    assert(o2n_restore_short_poll(restore, false, 0, 4096));
    assert(o2n_restore_short_poll(restore, false, 65536, 0));
    assert(!o2n_restore_short_poll(restore, false, 0, 0));
    assert(o2n_restore_short_poll(restore, true, 0, 0));
    assert(!o2n_restore_short_poll(restore | O2N_WAIT_GPU, true, 65536, 4096));
    assert(!o2n_restore_short_poll(O2N_WAIT_MAP, true, 65536, 0));
    assert(!o2n_restore_short_poll(O2N_WAIT_RESTORE | O2N_WAIT_CARD, true, 65536, 0));
    const uint64_t threshold = 768ull << 20;
    assert(o2n_heap_topup(true, true, false, 20ull << 20));
    assert(o2n_heap_topup(true, true, false, (96ull << 20) - 1));
    assert(!o2n_heap_topup(true, true, false, 96ull << 20));
    assert(!o2n_heap_topup(true, true, false, (20ull << 20) - 1));
    assert(!o2n_heap_topup(true, true, true, 32ull << 20));
    assert(!o2n_heap_topup(true, false, false, 32ull << 20));
    assert(!o2n_heap_topup(false, true, false, 32ull << 20));
    assert(!o2n_heap_extra_due(4999999, 10000000));
    assert(o2n_heap_extra_due(5000000, 10000000));
    assert(!o2n_heap_extra_due(9999999, 9999999));
    assert(!o2n_heap_extra_due(10000000, 10000000));
    assert(o2n_heap_runway(true, threshold, threshold, false));
    assert(o2n_heap_runway(true, threshold, (1280ull << 20) - 1, false));
    assert(!o2n_heap_runway(true, threshold, 1280ull << 20, false));
    assert(!o2n_heap_runway(true, threshold, threshold - 1, false));
    assert(!o2n_heap_runway(true, threshold, threshold, true));
    assert(!o2n_heap_runway(false, threshold, threshold, false));
    assert(!o2n_heap_runway(true, 0, 0, false));
    uint64_t last = 0;
    assert(!o2n_restore_recent(last, 1));
    assert(o2n_relief_mode(0, true) == O2N_RELIEF_SKIP);
    assert(o2n_relief_mode(2, false) == O2N_RELIEF_PAUSE);
    int64_t left = 10000000;
    int64_t step = o2n_relief_slice(left, false);
    assert(step == 1000000);
    o2n_restore_mark(&last, 100);
    o2n_restore_mark(&last, 200);
    o2n_restore_mark(&last, 150); /* late publication cannot shorten the window */
    assert(last == 200 && o2n_restore_recent(last, 200));
    assert(!o2n_relief_slice(left - step, o2n_restore_recent(last, 201)));
    assert(o2n_relief_slice(500000, false) == 500000);
    assert(!o2n_relief_slice(0, false));
    assert(o2n_restore_recent(last, 199 + O2N_RESTORE_WINDOW_TICKS));
    assert(!o2n_restore_recent(last, 200 + O2N_RESTORE_WINDOW_TICKS));
    assert(o2n_relief_mode(2, true) == O2N_RELIEF_DEMOTE);
    assert(O2N_RELIEF_PRIORITY == 59);
    assert(o2n_relief_can_demote(45) && o2n_relief_can_demote(58));
    assert(!o2n_relief_can_demote(59) && !o2n_relief_can_demote(63));
    assert(!o2n_relief_can_demote(-1));
    assert(o2n_relief_can_restore(59) && !o2n_relief_can_restore(44));

    uint32_t retry = O2N_WAIT_RESTORE | O2N_WAIT_LOCK;
    assert(o2n_reclaim_yield(true, false, retry, 149, 128));
    assert(o2n_reclaim_yield(true, false, 0, 128, 128));
    assert(!o2n_reclaim_yield(true, false, 0, 127, 128));
    assert(!o2n_reclaim_yield(true, true, 0, 149, 128));
    assert(!o2n_reclaim_yield(true, false, retry | O2N_WAIT_MAP, 149, 128));
    assert(!o2n_reclaim_yield(true, false, O2N_WAIT_GPU, 149, 128));
    assert(!o2n_reclaim_yield(false, false, 0, 149, 128));
}

int main(void)
{
    const uint64_t mib = 1ull << 20;
    assert(o2n_map_lookahead(true, 768 * mib, 700 * mib, true, 0));
    assert(o2n_map_lookahead(true, 768 * mib, 700 * mib, false, o2n_pool_margin(32536 * 1024)));
    assert(!o2n_map_lookahead(true, 768 * mib, 768 * mib, true, 64 * mib));
    assert(!o2n_map_lookahead(false, 768 * mib, 700 * mib, true, 0));
    assert(!o2n_map_lookahead(true, 768 * mib, 700 * mib, false, mib));
    check_relief();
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
