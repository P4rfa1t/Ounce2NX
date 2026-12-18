#include <assert.h>
#include <stdio.h>

#include "o2n/reclaim.h"

static void probe_fixup(void)
{
    const uint64_t tls = 0x20000, pc = 0x10000, far = 0x40008;
    const uint32_t translation = (0x24u << 26) | 0x06, permission = (0x24u << 26) | 0x4d;
    const O2nReclaimProbe armed = {tls, pc, far}, disarmed = {0, pc, far};
    assert(o2n_reclaim_probe_matches(&armed, tls, pc, far, translation));
    assert(o2n_reclaim_probe_matches(&armed, tls, pc, far, permission));
    assert(!o2n_reclaim_probe_matches(&disarmed, 0, pc, far, translation));
    assert(!o2n_reclaim_probe_matches(&armed, tls + 0x1000, pc, far, permission));
    assert(!o2n_reclaim_probe_matches(&armed, tls, pc + 4, far, translation));
    assert(!o2n_reclaim_probe_matches(&armed, tls, pc, far + 8, translation));
    assert(!o2n_reclaim_probe_matches(&armed, tls, pc, far, translation | (1u << 10)));
    assert(!o2n_reclaim_probe_matches(&armed, tls, pc, far, (0x20u << 26) | 0x06));
}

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
    assert(o2n_reclaim_slice_ns(true, false, 128 * mib) == 16000000);
    assert(!o2n_reclaim_slice_ns(true, false, 128 * mib - 1));
    assert(!o2n_reclaim_slice_ns(true, true, 256 * mib));
    assert(!o2n_reclaim_slice_ns(false, false, 256 * mib));
    probe_fixup();
    puts("reclaim: failed-map top-up and scoped boot probe fixup passed");
    return 0;
}
