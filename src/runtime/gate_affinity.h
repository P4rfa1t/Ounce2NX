#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "o2n/gate.h"

/* Switch 2 cores 3 and above fold onto the three Switch 1 application cores.
   A high-priority thread folded onto the main core moves to the spare cores. */
#define O2N_APP_CORES UINT64_C(0x7)

typedef struct {
    int32_t core;
    uint64_t mask;
} O2nGateAffinity;

static inline bool o2n_gate_affinity_needs_current(bool switch2, O2nGateAffinity affinity)
{
    return switch2 && affinity.core == -1 && affinity.mask == 0;
}

static inline uint64_t o2n_gate_spare_cores(int32_t main_core)
{
    uint64_t mask = O2N_APP_CORES & ~(UINT64_C(1) << main_core);
    return mask ? mask : O2N_APP_CORES;
}

static inline int32_t o2n_gate_fold_core(int32_t core, int32_t prio, int32_t main_core,
                                        int32_t main_prio)
{
    if (core < 3) {
        return core;
    }
    int32_t folded = core % 3;
    if (folded == main_core && prio >= 0 && prio <= main_prio) {
        uint64_t mask = o2n_gate_spare_cores(main_core);
        uint32_t k = (uint32_t)(core / 3 - 1) % (uint32_t)__builtin_popcountll(mask);
        for (int32_t i = 0; i < 3; i++) {
            if (((mask >> i) & 1) && k-- == 0) {
                return i;
            }
        }
    }
    return folded;
}

static inline O2nGateAffinity o2n_gate_adapt_affinity(O2nGateAffinity affinity, bool switch2,
                                                    uint64_t current_mask, int32_t prio,
                                                    int32_t main_core, int32_t main_prio)
{
    if (o2n_gate_affinity_needs_current(switch2, affinity)) {
        affinity.mask = current_mask & O2N_APP_CORES;
    } else if (affinity.core >= 3 || (affinity.mask >> 3) != 0) {
        uint64_t low = affinity.mask & O2N_APP_CORES, high = 0;
        for (unsigned i = 3; i < 64; i++) {
            if ((affinity.mask >> i) & 1) {
                high |= UINT64_C(1) << (i % 3);
            }
        }
        uint64_t main_bit = UINT64_C(1) << main_core;
        if ((high & main_bit) && !(low & main_bit) && prio >= 0 && prio <= main_prio) {
            high = (high & ~main_bit) | o2n_gate_spare_cores(main_core);
        }
        affinity.core = o2n_gate_fold_core(affinity.core, prio, main_core, main_prio);
        affinity.mask = low | high;
        if (affinity.core >= 0) {
            affinity.mask |= UINT64_C(1) << affinity.core;
        }
    }
    return affinity;
}

/* Publish the thread ID and its logical core together. The low six bits
   are the core (zero means use the physical core); zero in the whole slot
   means free. Thread IDs that cannot be represented use the physical core. */
typedef struct {
    uint64_t slots[O2N_GATE_MAX_THREADS];
} O2nGateCores;

static inline uint32_t o2n_gate_guest_core(uint64_t mask)
{
    if ((mask & ~O2N_APP_CORES) && !(mask & (mask - 1))) {
        return (uint32_t)__builtin_ctzll(mask);
    }
    return 0;
}

static inline void o2n_gate_core_add(O2nGateCores *cores, uint64_t tid, uint32_t core)
{
    if (!tid || tid > (UINT64_MAX >> 6)) {
        return;
    }
    uint64_t entry = (tid << 6) | (core >= 3 && core < 64 ? core : 0);
    for (uint32_t i = 0; i < O2N_GATE_MAX_THREADS; i++) {
        uint64_t empty = 0;
        if (__atomic_compare_exchange_n(&cores->slots[i], &empty, entry, false,
                                        __ATOMIC_RELEASE, __ATOMIC_RELAXED)) {
            return;
        }
    }
}

static inline void o2n_gate_core_update(O2nGateCores *cores, uint64_t tid, uint64_t mask,
                                       bool keep, bool remove)
{
    if (!tid || keep) {
        return;
    }
    for (uint32_t i = 0; i < O2N_GATE_MAX_THREADS; i++) {
        uint64_t *slot = &cores->slots[i];
        uint64_t old = __atomic_load_n(slot, __ATOMIC_ACQUIRE);
        while ((old >> 6) == tid) {
            uint64_t next = remove ? 0 : (tid << 6) | o2n_gate_guest_core(mask);
            if (__atomic_compare_exchange_n(slot, &old, next, false,
                                            __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
                return;
            }
        }
    }
}

static inline uint32_t o2n_gate_core_get(const O2nGateCores *cores, uint64_t tid, uint32_t physical)
{
    for (uint32_t i = 0; tid && i < O2N_GATE_MAX_THREADS; i++) {
        uint64_t entry = __atomic_load_n(&cores->slots[i], __ATOMIC_ACQUIRE);
        if ((entry >> 6) == tid) {
            uint32_t core = (uint32_t)(entry & 63);
            return core ? core : physical;
        }
    }
    return physical;
}
