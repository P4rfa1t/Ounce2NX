#include <assert.h>
#include <stdint.h>

#include "nvn_fault.h"

int main(void)
{
    assert(o2n_nvn_fault_reserve(0, 256, 32) == 0);
    assert(o2n_nvn_fault_reserve(224, 256, 32) == 224);
    assert(o2n_nvn_fault_reserve(232, 256, 32) == 256);
    assert(o2n_nvn_fault_reserve(512, 256, 32) == 512);
    assert(o2n_nvn_fault_reserve(UINT64_C(0x1000000f8), 256, 16) ==
           UINT64_C(0x100000100));

    const uint32_t first = 24, wait = 64, later = 96;
    const uint32_t after_wait = wait | O2N_NVN_FAULT_POST;
    assert(o2n_nvn_fault_progress(wait, O2N_NVN_FAULT_FRONT, first, 0) ==
           O2N_NVN_FAULT_BEFORE);
    assert(o2n_nvn_fault_progress(wait, O2N_NVN_FAULT_FRONT, wait, 0) ==
           O2N_NVN_FAULT_INSIDE);
    assert(o2n_nvn_fault_progress(wait, O2N_NVN_FAULT_FRONT, after_wait, 0) ==
           O2N_NVN_FAULT_PASSED);
    assert(o2n_nvn_fault_progress(wait, O2N_NVN_FAULT_FRONT, later, 0) ==
           O2N_NVN_FAULT_PASSED);
    /* The frontend can be at a later wait while the earlier draw is still
       in flight. Only CROP progress retires that draw. */
    assert(o2n_nvn_fault_progress(first, O2N_NVN_FAULT_CROP, wait, 0) ==
           O2N_NVN_FAULT_INSIDE);
    assert(o2n_nvn_fault_progress(first, O2N_NVN_FAULT_CROP, wait, first) ==
           O2N_NVN_FAULT_PASSED);
    assert(o2n_nvn_fault_progress(first, O2N_NVN_FAULT_CROP, 0, first) ==
           O2N_NVN_FAULT_PASSED);
    assert(o2n_nvn_fault_progress(later, O2N_NVN_FAULT_FULL, later, first) ==
           O2N_NVN_FAULT_INSIDE);
    assert(o2n_nvn_fault_progress(later, O2N_NVN_FAULT_FULL, later | O2N_NVN_FAULT_POST,
                                  first) == O2N_NVN_FAULT_PASSED);
    return 0;
}
