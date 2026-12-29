#pragma once

#include <stdint.h>

/* Legacy helper counters, retained for the runtime memory report. */
typedef struct {
    uint64_t faults;    /* handled by a helper */
    uint64_t refused;   /* outside the lazy heap, or no helper: the crash path */
    uint64_t gave_up;   /* the helper did not answer, or the map failed: the same */
    uint64_t longest_ns;
    uint64_t last_far;
} O2nPinStat;
extern O2nPinStat g_o2n_pin_stat;
