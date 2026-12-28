#include <assert.h>
#include <stdio.h>
#include "o2n/reclaim_sched.h"
#include "o2n/giveback.h"

#define MIB (1ull << 20)
#define ALL ((1u << O2N_SCHED_COUNT) - 1)
#define REGULAR (ALL & ~O2N_SCHED_BIT(O2N_SCHED_RESCUE))

static void hot_guard(void)
{
    assert(o2n_refault_age(1999) == O2N_AGE_LT2);
    assert(o2n_refault_age(2000) == O2N_AGE_LT5);
    assert(o2n_refault_age(4999) == O2N_AGE_LT5);
    assert(o2n_refault_age(5000) == O2N_AGE_LT8);
    assert(o2n_refault_age(8000) == O2N_AGE_LT30);
    assert(o2n_refault_age(29999) == O2N_AGE_LT30);
    assert(o2n_refault_age(30000) == O2N_AGE_30PLUS);
    for (unsigned age = O2N_AGE_LT2; age <= O2N_AGE_LT8; age++) {
        /* A high watermark or falling tier alone cannot break the guard. */
        assert(o2n_reclaim_sched_tier(320 * MIB, true, false, false) == O2N_SCHED_URGENT);
        assert(o2n_refault_guard(age, 59999, 320 * MIB, false) == O2N_HOT_HOLD);
        assert(o2n_refault_guard(age, 1999, 16 * MIB, false) == O2N_HOT_HOLD);
        assert(o2n_refault_guard(age, 2000, 16 * MIB, false) == O2N_HOT_BYPASS);
        assert(o2n_refault_guard(age, 60000, 0, true) == O2N_HOT_ALLOW);
    }
    O2nRefaultAge hot = o2n_refault_age(7999);
    assert(o2n_refault_guard(hot, 59999, 64 * MIB, false) == O2N_HOT_HOLD);
    assert(o2n_refault_guard(hot, 60000, 64 * MIB, false) == O2N_HOT_ALLOW);
    assert(o2n_refault_guard(hot, 1999, 0, true) == O2N_HOT_HOLD);
    assert(o2n_refault_guard(hot, 2000, 64 * MIB - 1, false) == O2N_HOT_BYPASS);
    assert(o2n_refault_guard(hot, 2000, 512 * MIB, true) == O2N_HOT_BYPASS);
    assert(o2n_refault_guard(o2n_refault_age(8000), 0, 0, false) == O2N_HOT_ALLOW);
}

static void pause_rollback(void)
{
    uint32_t state = 0;
    for (unsigned i = 0; i < 4; i++) {
        assert(o2n_reclaim_pause_publish(&state, i));
    }
    uint32_t prefix = state;
    assert(o2n_reclaim_pause_cancel(&state, &prefix));
    assert(prefix == 4 && (state & O2N_PAUSE_COUNT_MASK) == 4);
    /* The fifth SVC returned after the supervisor rolled back four peers. */
    assert(!o2n_reclaim_pause_publish(&state, prefix));
    assert(!o2n_reclaim_pause_publish(&state, state));
    state |= O2N_PAUSE_CLEANED | O2N_PAUSE_DONE;
    assert((state & O2N_PAUSE_COUNT_MASK) == 4);
    /* Both races: completion wins or the next paused handle wins. */
    state = O2N_PAUSE_DONE | 5;
    prefix = 5;
    assert(!o2n_reclaim_pause_cancel(&state, &prefix) && prefix == state);
    state = 5;
    prefix = 4;
    assert(!o2n_reclaim_pause_cancel(&state, &prefix) && prefix == 5);
    assert(o2n_reclaim_pause_cancel(&state, &prefix));
    assert((state & O2N_PAUSE_COUNT_MASK) == 5);
}

int main(void)
{
    hot_guard();
    pause_rollback();
    assert(!o2n_reclaim_predict(528 * MIB, 100 * MIB, 49));
    assert(!o2n_reclaim_predict(511 * MIB, 200 * MIB, 300));
    assert(o2n_reclaim_predict(528 * MIB, 160 * MIB, 100));
    assert(o2n_reclaim_predict(528 * MIB, 160 * MIB - 1, 100));
    assert(o2n_reclaim_predict(528 * MIB, 80 * MIB, 50));
    assert(o2n_reclaim_predict(528 * MIB, 80 * MIB - 1, 50));
    assert(o2n_reclaim_predict(511 * MIB, 96 * MIB, 250));
    assert(!o2n_reclaim_predict(512 * MIB, 96 * MIB, 250));
    assert(!o2n_reclaim_predict(500 * MIB, 96 * MIB, 0));
    assert(!o2n_reclaim_predict(UINT64_MAX, 96 * MIB, 50));
    assert(o2n_reclaim_predict(2176 * MIB, 831 * MIB / 20, 50));
    assert(!o2n_reclaim_predict(2500 * MIB, 831 * MIB / 20, 50));
    assert(o2n_reclaim_predict(282 * MIB, 40 * MIB, 100));
    assert(!o2n_reclaim_predict(347 * MIB, 4 * MIB, 50));
    for (unsigned free = 282; free <= 347; free++) {
        const uint64_t left = free * MIB;
        O2nReclaimTier tier = o2n_reclaim_sched_tier(left, false, false, false);
        assert(o2n_reclaim_watch_scan(tier, left, 256 * MIB, false));
        assert(!o2n_reclaim_watch_scan(tier, left, 256 * MIB, true));
        assert(!o2n_reclaim_idle_allowed(tier, left, 768 * MIB));
    }
    assert(!o2n_reclaim_watch_scan(O2N_SCHED_WATCH, 256 * MIB - 1, 256 * MIB, false));
    assert(!o2n_reclaim_watch_scan(O2N_SCHED_TIGHT, 128 * MIB, 0, false));
    assert(!o2n_reclaim_watch_scan(O2N_SCHED_URGENT, 320 * MIB, 256 * MIB, false));
    assert(!o2n_reclaim_watch_scan(O2N_SCHED_OOM, 320 * MIB, 256 * MIB, false));
    assert(!o2n_reclaim_heap_due(true, 49999999));
    assert(o2n_reclaim_heap_due(true, 50000000));
    assert(o2n_reclaim_heap_due(false, 0));
    unsigned scans = 0;
    uint64_t last = 0;
    for (uint64_t t = 0; t < 1000000000ull; t += 5000000ull) {
        if (!scans || o2n_reclaim_heap_due(true, t - last)) {
            scans++;
            last = t;
        }
    }
    assert(scans == 20);
    assert(o2n_reclaim_pack_pause_ns(O2N_SCHED_NORMAL, false) == 4000000);
    assert(o2n_reclaim_pack_pause_ns(O2N_SCHED_WATCH, false) == 4000000);
    assert(o2n_reclaim_pack_pause_ns(O2N_SCHED_TIGHT, false) == 4000000);
    assert(o2n_reclaim_pack_pause_ns(O2N_SCHED_NORMAL, true) == 8000000);
    assert(o2n_reclaim_pack_pause_ns(O2N_SCHED_URGENT, false) == 8000000);
    assert(o2n_reclaim_pack_pause_ns(O2N_SCHED_OOM, false) == 8000000);

    assert(o2n_reclaim_idle_allowed(O2N_SCHED_NORMAL, 512 * MIB, 0));
    assert(!o2n_reclaim_idle_allowed(O2N_SCHED_NORMAL, 512 * MIB - 1, 0));
    assert(!o2n_reclaim_idle_allowed(O2N_SCHED_NORMAL, 600 * MIB, 768 * MIB));
    assert(o2n_reclaim_sparse_first(O2N_SCHED_NORMAL, 600 * MIB, 768 * MIB));
    assert(o2n_reclaim_sparse_first(O2N_SCHED_NORMAL, 384 * MIB - 1, 0));
    assert(!o2n_reclaim_sparse_first(O2N_SCHED_NORMAL, 600 * MIB, 0));
    for (unsigned tier = O2N_SCHED_WATCH; tier <= O2N_SCHED_OOM; tier++) {
        assert(!o2n_reclaim_idle_allowed(tier, 800 * MIB, 0));
        assert(o2n_reclaim_sparse_first(tier, 400 * MIB, 0));
        assert(!o2n_reclaim_sparse_first(tier, 768 * MIB, 0));
    }
    assert(o2n_reclaim_sched_tier(512 * MIB, false, false, false) == O2N_SCHED_NORMAL);
    assert(o2n_reclaim_sched_tier(160 * MIB, false, false, false) == O2N_SCHED_WATCH);
    assert(o2n_reclaim_sched_tier(64 * MIB, false, false, false) == O2N_SCHED_TIGHT);
    assert(o2n_reclaim_sched_tier(64 * MIB - 1, false, false, false) == O2N_SCHED_URGENT);
    assert(o2n_reclaim_sched_tier(600 * MIB, true, false, false) == O2N_SCHED_URGENT);
    assert(o2n_reclaim_sched_tier(600 * MIB, false, true, false) == O2N_SCHED_URGENT);
    assert(o2n_reclaim_sched_tier(600 * MIB, true, true, true) == O2N_SCHED_OOM);
    assert(!o2n_reclaim_sched_due(O2N_SCHED_WATCH, true, 100000000, 2000000000));
    assert(o2n_reclaim_sched_due(O2N_SCHED_URGENT, true, 100000000, 2000000000));
    assert(!o2n_reclaim_sched_due(O2N_SCHED_URGENT, true, 49999999, 50000000));
    assert(o2n_reclaim_sched_due(O2N_SCHED_OOM, true, 0, 2000000000));
    O2nReclaimSched state = {0};
    O2nReclaimPlan p = o2n_reclaim_sched_plan(&state, O2N_SCHED_NORMAL, REGULAR, 20);
    assert(p.order[0] == O2N_SCHED_LAZY && p.order[1] == O2N_SCHED_ZERO);
    assert(p.budget[O2N_SCHED_LAZY] == 4 && p.budget[O2N_SCHED_ZERO] == 2);
    p = o2n_reclaim_sched_plan(&state, O2N_SCHED_URGENT, REGULAR, 20);
    assert(p.order[0] == O2N_SCHED_ZERO && p.order[2] == O2N_SCHED_GPU);
    assert(p.budget[O2N_SCHED_ZERO] == 16);
    p = o2n_reclaim_sched_plan(&state, O2N_SCHED_OOM, ALL, 20);
    assert(p.order[0] == O2N_SCHED_RESCUE && p.order[1] == O2N_SCHED_ZERO);
    assert(!p.budget[O2N_SCHED_SPILL] && p.budget[O2N_SCHED_RESCUE] == 1);
    for (unsigned tier = 0; tier <= O2N_SCHED_OOM; tier++) {
        for (unsigned limit = 0; limit < 1100; limit += 7) {
            p = o2n_reclaim_sched_plan(&state, tier, REGULAR, limit);
            unsigned total = 0;
            for (unsigned i = 0; i < O2N_SCHED_COUNT; i++) {
                unsigned before = p.budget[i];
                while (o2n_reclaim_sched_take(&p, i)) {
                    total++;
                    assert(before);
                    before--;
                }
                assert(!before);
            }
            assert(total <= limit && total <= p.limit && p.limit <= 1024);
        }
    }
    state = (O2nReclaimSched){0};
    unsigned served = 0;
    for (unsigned i = 0; i < 20; i++) {
        p = o2n_reclaim_sched_plan(&state, O2N_SCHED_WATCH, REGULAR, 1);
        served |= O2N_SCHED_BIT(p.order[0]);
    }
    assert(served == REGULAR);
    uint8_t empty = 0;
    for (int i = 1; i <= 6; i++) {
        empty = o2n_reclaim_sched_empty(empty, true, 0, 4096);
        assert(o2n_reclaim_sched_rescue(empty, true, 4096) == (i >= 4));
    }
    assert(!o2n_reclaim_sched_rescue(empty, false, 0));
    assert(!o2n_reclaim_sched_rescue(empty, true, O2N_GB_CHUNK));
    assert(!o2n_reclaim_sched_empty(empty, true, 1, 0));
    assert(!o2n_reclaim_sched_empty(empty, false, 0, 0));
    assert(!o2n_reclaim_sched_empty(empty, true, 0, O2N_GB_CHUNK));
    puts("reclaim scheduler passed");
}
