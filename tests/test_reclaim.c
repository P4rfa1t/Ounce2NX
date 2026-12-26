#include <assert.h>
#include <stdio.h>

#include "o2n/reclaim.h"
#include "o2n/mem_wait.h"

#define O2N_RECLAIM_BUDGET_TEST
#include "../src/runtime/reclaim.c"

static void gpu_demand(void)
{
    const uint64_t mib = 1ull << 20, ms = 19200, pool = 15 * mib / 4;
    const uint64_t hint = o2n_pool_margin(pool);
    O2nGpuDemand d = {0};
    o2n_gpu_demand_add(&d, 49 * ms, pool);
    assert(hint == 2 * pool && !o2n_gpu_demand_margin(&d, 49 * ms));
    assert(!o2n_gpu_lookahead(&d, 49 * ms, true, 512 * mib, 384 * mib, false, hint));
    for (unsigned i = 1; i < 8; i++) {
        o2n_gpu_demand_add(&d, (49 + i * 28) * ms, pool);
    }
    assert(o2n_gpu_demand_margin(&d, 245 * ms) == 60 * mib);
    assert(o2n_gpu_lookahead(&d, 245 * ms, true, 512 * mib, 768 * mib, false, hint));
    assert(!o2n_gpu_lookahead(&d, 245 * ms, true, 512 * mib, 768 * mib + 1, false, hint));
    assert(!o2n_gpu_lookahead(&d, 245 * ms, false, 512 * mib, 384 * mib, false, hint));
    assert(o2n_gpu_demand_margin(&d, 250 * ms) == 14 * pool);
    assert(!o2n_gpu_demand_margin(&d, 496 * ms));
    o2n_gpu_demand_add(&d, 496 * ms, pool);
    o2n_gpu_demand_add(&d, 245 * ms, UINT64_MAX); /* late writer to reused slot */
    assert(!o2n_gpu_lookahead(&d, 496 * ms, true, 512 * mib, 384 * mib, false, hint));
    o2n_gpu_demand_add(&d, 497 * ms, UINT64_MAX);
    assert(o2n_gpu_demand_margin(&d, 497 * ms) == 96 * mib);
}

static void own_scan_limits(void)
{
    O2nZeroFeedback f = {0};
    uint64_t queries;
    const uint64_t bits = UINT64_C(1) << 63;
    assert(reclaim_skipped(NULL, 1, 0));
    assert(reclaim_skipped(&bits, 0, 0));
    assert(reclaim_skipped(&bits, 1, 64));
    assert(reclaim_skipped(&bits, 1, 63));
    assert(!reclaim_skipped(&bits, 1, 62));
    assert(!own_scan_budget(NULL, false, false, false, &queries));
    assert(!own_scan_budget(&f, false, false, false, NULL));
    assert(own_scan_budget(&f, false, false, false, &queries) == 16384);
    assert(queries == UINT64_MAX);

    /* Even the first pressure pass bounds fragmented mappings. */
    for (unsigned i = 0; i <= 6; i++) {
        uint32_t chunks = own_scan_budget(&f, false, true, false, &queries);
        assert(chunks == (1024u >> (i / 2)));
        assert(queries == chunks / 4);
        o2n_zero_feedback(&f, chunks * O2N_GB_CHUNK, 0);
    }
    assert(own_scan_budget(&f, false, true, true, &queries) == 16384);
    assert(queries == UINT64_MAX && !f.misses);
    o2n_zero_feedback(&f, 409ull << 20, 1ull << 20);
    o2n_zero_feedback(&f, 442ull << 20, 0);
    assert(own_scan_budget(&f, false, true, false, &queries) == 512);
    assert(queries == 128);
    o2n_zero_feedback(&f, 32ull << 20, 1ull << 20);
    assert(own_scan_budget(&f, false, true, false, &queries) == 1024);
    assert(queries == 256);
    assert(own_scan_budget(&f, true, true, false, &queries) == 512);
    assert(queries == 128);
    assert(own_scan_budget(&f, true, true, true, &queries) == 512);
    assert(queries == UINT64_MAX);
}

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
    assert(o2n_reclaim_paced(false, false, false, 48ull << 20));
    assert(!o2n_reclaim_paced(false, false, false, 32ull << 20));
    assert(!o2n_reclaim_paced(false, false, true, 96ull << 20));
    assert(!o2n_reclaim_paced(true, false, false, 96ull << 20));
    assert(!o2n_reclaim_paced(false, true, false, 96ull << 20));
    uint64_t pause_ns = 8000000, gap_ns = 2000000;
    o2n_reclaim_pace(&pause_ns, &gap_ns);
    assert(pause_ns == 4000000 && gap_ns == 16000000);
    pause_ns = 2000000;
    gap_ns = 25000000;
    o2n_reclaim_pace(&pause_ns, &gap_ns);
    assert(pause_ns == 2000000 && gap_ns == 25000000);
    assert(o2n_reclaim_pause_budget(4000000, true, false, false) == 2000000);
    assert(o2n_reclaim_pause_budget(1500000, true, false, false) == 1500000);
    assert(o2n_reclaim_pause_budget(8000000, false, false, false) == 8000000);
    assert(o2n_reclaim_pause_budget(8000000, true, true, false) == 8000000);
    assert(o2n_reclaim_pause_budget(8000000, true, false, true) == 8000000);
    assert(o2n_pack_ask_ready(4 * mib, false));
    assert(!o2n_pack_ask_ready(0, false));
    assert(!o2n_pack_ask_ready(4 * mib, true));
    assert(o2n_pack_ask_gap_ns(32 * mib) == 20000000ull);
    assert(o2n_pack_ask_gap_ns(64 * mib) == 100000000ull);
    assert(o2n_pack_ask_burst(3, true, 16 * mib, 128 * mib));
    assert(!o2n_pack_ask_burst(3, true, 128 * mib, 128 * mib));
    assert(o2n_pack_ask_burst(1, false, 32 * mib, 128 * mib));
    assert(o2n_pack_ask_burst(0, true, 32 * mib, 128 * mib));
    assert(!o2n_pack_ask_burst(0, false, 32 * mib, 128 * mib));
    probe_fixup();
    own_scan_limits();
    gpu_demand();
    puts("reclaim: failed-map top-up and scoped boot probe fixup passed");
    return 0;
}
