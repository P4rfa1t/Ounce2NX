/* Pool memory the large-free drop keeps: see include/o2n/freekeep.h. Game
   threads: no libnx, no newlib, no FP registers. */
#include "o2n/freekeep.h"

O2nFreeKeep g_o2n_free_keep;

void o2n_free_keep_note(O2nFreeKeep *k, uint64_t addr, uint64_t size)
{
    if (!addr || !size || size > O2N_FREE_KEEP_MAX) {
        return;
    }
    uint32_t i;
    for (i = 0; i < O2N_FREE_KEEP_SEEN; i++) {
        if (__atomic_load_n(&k->seen_addr[i], __ATOMIC_RELAXED) == addr &&
            __atomic_load_n(&k->seen_size[i], __ATOMIC_RELAXED) == size) {
            if (__atomic_load_n(&k->seen_count[i], __ATOMIC_RELAXED) < UINT32_MAX) {
                __atomic_fetch_add(&k->seen_count[i], 1, __ATOMIC_RELAXED);
            }
            break;
        }
    }
    if (i == O2N_FREE_KEEP_SEEN) {
        i = __atomic_fetch_add(&k->seen_next, 1, __ATOMIC_RELAXED) % O2N_FREE_KEEP_SEEN;
        __atomic_store_n(&k->seen_count[i], 0, __ATOMIC_RELAXED);
        __atomic_store_n(&k->seen_addr[i], addr, __ATOMIC_RELAXED);
        __atomic_store_n(&k->seen_size[i], size, __ATOMIC_RELAXED);
        __atomic_store_n(&k->seen_count[i], 1, __ATOMIC_RELAXED);
    }
    uint32_t r = __atomic_fetch_add(&k->recent_next, 1, __ATOMIC_RELAXED) % O2N_FREE_KEEP_RECENT;
    __atomic_store_n(&k->recent[r], addr, __ATOMIC_RELEASE);
}

bool o2n_free_keep_take(O2nFreeKeep *k, uint64_t addr, uint64_t size)
{
    if (!addr || size > O2N_FREE_KEEP_MAX + 2 * O2N_FREE_KEEP_LEAD) {
        return false;
    }
    uint64_t end = addr + size;
    for (uint32_t r = 0; r < O2N_FREE_KEEP_RECENT; r++) {
        uint64_t s = __atomic_load_n(&k->recent[r], __ATOMIC_ACQUIRE);
        if (s < addr || s - addr > O2N_FREE_KEEP_LEAD || s >= end ||
            !__atomic_compare_exchange_n(&k->recent[r], &s, 0, false, __ATOMIC_ACQ_REL,
                                         __ATOMIC_RELAXED)) {
            continue; /* not a storage in this block finalized just before */
        }
        for (uint32_t i = 0; i < O2N_FREE_KEEP_SEEN; i++) {
            uint64_t n = __atomic_load_n(&k->seen_size[i], __ATOMIC_RELAXED);
            if (__atomic_load_n(&k->seen_addr[i], __ATOMIC_RELAXED) == s && n <= end - s &&
                __atomic_load_n(&k->seen_count[i], __ATOMIC_RELAXED) >= 2) {
                __atomic_fetch_add(&k->kept, 1, __ATOMIC_RELAXED);
                __atomic_fetch_add(&k->kept_bytes, size, __ATOMIC_RELAXED);
                return true;
            }
        }
        return false;
    }
    return false;
}
