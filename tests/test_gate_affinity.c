#include <assert.h>

#include "../src/runtime/gate_affinity.h"

static void check(bool switch2, int32_t core, uint64_t mask, uint64_t current, int32_t prio,
                  int32_t expected_core, uint64_t expected_mask)
{
    O2nGateAffinity in = {core, mask};
    O2nGateAffinity out = o2n_gate_adapt_affinity(in, switch2, current, prio, 0, 44);
    assert(out.core == expected_core);
    assert(out.mask == expected_mask);
}

int main(void)
{
    assert(o2n_gate_affinity_needs_current(true, (O2nGateAffinity){-1, 0}));
    assert(!o2n_gate_affinity_needs_current(true, (O2nGateAffinity){-1, 1}));
    assert(!o2n_gate_affinity_needs_current(false, (O2nGateAffinity){-1, 0}));
    check(true, -1, 0, 7, 47, -1, 7);
    check(true, -1, 0, 0x22, 47, -1, 2);
    check(true, -1, 0, 0x20, 47, -1, 0);
    check(true, -1, 0, 0, 47, -1, 0);
    check(false, -1, 0, 7, 47, -1, 0);
    check(true, -1, 1, 7, 47, -1, 1);
    check(true, -3, 2, 7, 47, -3, 2);
    check(true, -3, 0, 7, 47, -3, 0);

    /* Lower-priority folded workers can run wherever a core goes idle. */
    check(true, -3, 0x8, 0, 47, -3, 0x7);
    check(true, -3, 0x10, 0, 45, -3, 0x7);
    check(true, -1, 0x20, 0, 47, -1, 0x7);
    check(true, 5, 0x20, 0, 47, 2, 0x7);
    check(true, 4, 0, 0, 45, 1, 0x7);

    /* Equal, higher and unknown priorities use the spare cores when folded. */
    check(true, -3, 0x8, 0, 44, -3, 0x6);
    check(true, -3, 0x10, 0, 44, -3, 0x6);
    check(true, -1, 0x20, 0, 28, -1, 0x6);
    check(true, 3, 0x8, 0, 28, 1, 0x6);
    check(true, -3, 0x10, 0, -1, -3, 0x6);
    check(true, 3, 0x8, 0, -1, 1, 0x6);
    check(true, -3, 0x11, 0, -1, -3, 0x7);
    assert(o2n_gate_fold_mask(44, 1, 44) == 0x5);

    /* Native core masks stay pinned, including the leader on core 1. */
    check(true, -3, 0x1, 0, 44, -3, 0x1);
    check(true, -3, 0x2, 0, 45, -3, 0x2);
    check(true, -3, 0x4, 0, 45, -3, 0x4);

    /* EVT64 logical core tracking for folded pinned threads. */
    O2nGateCores cores = {0};
    o2n_gate_core_add(&cores, 100, 4);
    o2n_gate_core_add(&cores, 101, 2);
    assert(o2n_gate_core_get(&cores, 100, 1) == 4);
    assert(o2n_gate_core_get(&cores, 101, 2) == 2);
    assert(o2n_gate_core_get(&cores, 999, 0) == 0);

    /* keep=true preserves the logical core when SetThreadCoreMask(-1, 0) keeps mask. */
    o2n_gate_core_update(&cores, 100, 0, true, false);
    assert(o2n_gate_core_get(&cores, 100, 1) == 4);

    /* Pinning to a single folded core updates; multi-core or low-core clears logical core. */
    o2n_gate_core_update(&cores, 101, 0x10, false, false);
    assert(o2n_gate_core_get(&cores, 101, 0) == 4);
    assert(o2n_gate_core_get(&cores, 101, 2) == 4);
    o2n_gate_core_update(&cores, 100, UINT64_C(1) << 5, false, false);
    assert(o2n_gate_core_get(&cores, 100, 2) == 5);
    o2n_gate_core_update(&cores, 100, (UINT64_C(1) << 4) | (UINT64_C(1) << 5), false, false);
    assert(o2n_gate_core_get(&cores, 100, 1) == 1);
    o2n_gate_core_update(&cores, 101, UINT64_C(1) << 3, false, false);
    assert(o2n_gate_core_get(&cores, 101, 0) == 3);

    /* Exit / CloseHandle reclaims the slot cleanly. */
    o2n_gate_core_update(&cores, 100, 0, false, true);
    o2n_gate_core_update(&cores, 101, 0, false, true);
    assert(o2n_gate_core_get(&cores, 100, 1) == 1);
    assert(o2n_gate_core_get(&cores, 101, 2) == 2);
    for (uint32_t i = 0; i < O2N_GATE_MAX_THREADS; i++) {
        assert(cores.slots[i] == 0);
    }
    return 0;
}
