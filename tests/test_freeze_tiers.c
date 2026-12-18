#include <assert.h>
#include <stdint.h>

#include "../src/runtime/freeze_tiers.h"

int main(void)
{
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
