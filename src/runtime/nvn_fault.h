#pragma once

#include <stdint.h>

/* Records are eight-byte aligned. If a record crosses the end, the writer
   leaves a zero opcode there and puts the whole record at the start. */
static inline uint64_t o2n_nvn_fault_reserve(uint64_t head, uint32_t capacity, uint32_t size)
{
    uint32_t remaining = capacity - (head & (capacity - 1));
    return size <= remaining ? head : head + remaining;
}

#define O2N_NVN_FAULT_POST (1u << 31)

enum {
    O2N_NVN_FAULT_FRONT = 1,
    O2N_NVN_FAULT_CROP,
    O2N_NVN_FAULT_FULL,
};

typedef enum {
    O2N_NVN_FAULT_BEFORE,
    O2N_NVN_FAULT_INSIDE,
    O2N_NVN_FAULT_PASSED,
} O2nNvnFaultProgress;

static inline O2nNvnFaultProgress o2n_nvn_fault_progress(uint32_t token, uint32_t kind,
                                                       uint32_t front, uint32_t crop)
{
    if (kind == O2N_NVN_FAULT_CROP && crop >= token) {
        return O2N_NVN_FAULT_PASSED;
    }
    uint32_t reached = front & ~O2N_NVN_FAULT_POST;
    if (reached < token) {
        return O2N_NVN_FAULT_BEFORE;
    }
    if (kind != O2N_NVN_FAULT_CROP &&
        (reached > token || (front & O2N_NVN_FAULT_POST))) {
        return O2N_NVN_FAULT_PASSED;
    }
    return O2N_NVN_FAULT_INSIDE;
}
