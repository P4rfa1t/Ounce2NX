#pragma once

#include <stdint.h>

/* Debug only. Atomically publish valid + signed answer as one value.
   The count includes all answers for this item, not just the latest one. */
typedef struct {
    uint64_t answer;
    uint32_t calls;
} O2nQueryLog;

static inline uint32_t o2n_query_note(O2nQueryLog *log, int32_t value)
{
    uint64_t next = (1ull << 32) | (uint32_t)value;
    uint64_t prev = __atomic_exchange_n(&log->answer, next, __ATOMIC_RELAXED);
    uint32_t n = __atomic_add_fetch(&log->calls, 1, __ATOMIC_RELAXED);
    return prev != next || !(n % 4096u) ? n : 0;
}
