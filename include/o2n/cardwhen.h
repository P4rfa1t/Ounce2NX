#pragma once

#include <stdbool.h>
#include <stdint.h>

/* Adapted from Arthur Moebios ad295bd. No write-ahead during play.
   Both arguments are bytes. A zero threshold permits emergency spills only. */
static inline bool o2n_card_when(uint64_t left, uint64_t below, bool oom)
{
    return oom || left < below;
}
