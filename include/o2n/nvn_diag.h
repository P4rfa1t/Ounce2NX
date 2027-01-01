#pragma once

#include <stdbool.h>
#include <stdint.h>

#define O2N_NVN_FINISH_WAIT_NS 5000000u
#define O2N_NVN_FINISH_SITES 32u

/* No eviction: a noisy call site is logged at most once per run. */
static inline bool o2n_nvn_finish_site(uint64_t sites[O2N_NVN_FINISH_SITES],
                                       uint64_t pc, uint64_t wait_ns)
{
    if (!pc || wait_ns <= O2N_NVN_FINISH_WAIT_NS) {
        return false;
    }
    unsigned start = (pc >> 2) % O2N_NVN_FINISH_SITES;
    for (unsigned i = 0; i < O2N_NVN_FINISH_SITES; i++) {
        unsigned slot = (start + i) % O2N_NVN_FINISH_SITES;
        uint64_t seen = __atomic_load_n(&sites[slot], __ATOMIC_RELAXED);
        if (!seen && __atomic_compare_exchange_n(&sites[slot], &seen, pc, false,
                                                 __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
            return true;
        }
        if (seen == pc) {
            return false;
        }
    }
    return false;
}

enum {
    O2N_NV_PIN_E2, O2N_NV_PIN_A1, O2N_NV_PIN_21, O2N_NV_PIN_OTHER, O2N_NV_PIN_CLASSES
};

typedef struct {
    uint64_t bytes[O2N_NV_PIN_CLASSES];
} O2nNvnPinned;

static inline void o2n_nvn_pinned_add(O2nNvnPinned *p, uint32_t flags, uint64_t bytes)
{
    unsigned cls = flags == 0xe2u ? O2N_NV_PIN_E2 : flags == 0xa1u ? O2N_NV_PIN_A1
                                 : flags == 0x21u ? O2N_NV_PIN_21 : O2N_NV_PIN_OTHER;
    p->bytes[cls] += bytes;
}

static inline uint64_t o2n_nvn_pinned_total(const O2nNvnPinned *p)
{
    uint64_t bytes = 0;
    for (unsigned i = 0; i < O2N_NV_PIN_CLASSES; i++) {
        bytes += p->bytes[i];
    }
    return bytes;
}
