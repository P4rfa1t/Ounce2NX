#include <assert.h>
#include <stdio.h>

#include "o2n/reclaim.h"

int main(void)
{
    const uint64_t mib = 1ull << 20;
    const uint64_t target = 32 * mib;
    assert(o2n_reclaim_kept_needed(true, false, 0, target));
    assert(o2n_reclaim_kept_needed(true, false, 2 * mib, target));
    assert(o2n_reclaim_kept_needed(true, false, 31 * mib, target));
    assert(!o2n_reclaim_kept_needed(true, false, target, target));
    assert(!o2n_reclaim_kept_needed(true, false, 33 * mib, target));
    assert(!o2n_reclaim_kept_needed(false, false, 0, target));
    assert(!o2n_reclaim_kept_needed(true, true, 2 * mib, target));
    puts("reclaim: failed maps top up partial zero-page yields");
    return 0;
}
