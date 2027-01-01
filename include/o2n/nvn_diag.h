#pragma once

#include <stdbool.h>
#include <stdint.h>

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
