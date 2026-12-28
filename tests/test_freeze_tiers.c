#include <assert.h>
#include <stdint.h>

#include "../src/runtime/freeze_tiers.h"
#include "../src/runtime/freeze_capture.h"

int main(void)
{
    assert(o2n_freeze_delta(100, 2728) == 2628);
    assert(o2n_freeze_delta(7, 7) == 0);
    assert(o2n_freeze_delta(8, 7) == UINT64_MAX);
    assert(o2n_freeze_delta(UINT64_MAX, 1) == UINT64_MAX);
    assert(o2n_freeze_delta(1, UINT64_MAX) == UINT64_MAX);
    O2nFreezeTiers s = {0};
    assert(o2n_freeze_tier(&s, 0, 7) == 0);
    assert(o2n_freeze_tier(&s, 299, 7) == 0);
    assert(o2n_freeze_tier(&s, 300, 7) == 300);
    assert(o2n_freeze_tier(&s, 300, 7) == 0);
    assert(o2n_freeze_tier(&s, 10000, 7) == 500);
    assert(o2n_freeze_tier(&s, 10000, 7) == 1000);
    assert(o2n_freeze_tier(&s, 10000, 7) == 2000);
    assert(o2n_freeze_tier(&s, 10000, 7) == 5000);
    assert(o2n_freeze_tier(&s, 10000, 7) == 10000);
    assert(o2n_freeze_tier(&s, 10001, 7) == 0);
    assert(o2n_freeze_tier(&s, 10002, 8) == 0);
    assert(o2n_freeze_tier(&s, 10302, 8) == 300);
    assert(o2n_freeze_tier(&s, 1, 8) == 0);
    assert(o2n_freeze_tier(&s, 301, 8) == 300);
    unsigned skipped;
    assert(!o2n_freeze_due(&s, 400, 9, &skipped));
    assert(o2n_freeze_due(&s, 312053, 9, &skipped) == 10000 && skipped == 5);
    assert(!o2n_freeze_due(&s, 312054, 9, &skipped));
    assert(!o2n_freeze_due(&s, 312055, 10, &skipped));
    assert(o2n_freeze_due(&s, 312355, 10, &skipped) == 300 && !skipped);
    return 0;
}
