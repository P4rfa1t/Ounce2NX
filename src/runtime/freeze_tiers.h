#pragma once

#include <stdint.h>

/* A progress change starts a fresh observation window.  The caller supplies
   monotonic milliseconds and emits every crossed tier, even after a delay. */
typedef struct {
    uint64_t progress;
    uint64_t since_ms;
    unsigned next;
    unsigned armed;
} O2nFreezeTiers;

static inline unsigned o2n_freeze_tier(O2nFreezeTiers *s, uint64_t now_ms,
                                       uint64_t progress)
{
    static const unsigned tiers[] = {300, 500, 1000, 2000, 5000, 10000};
    if (!s->armed || progress != s->progress || now_ms < s->since_ms) {
        s->armed = 1;
        s->progress = progress;
        s->since_ms = now_ms;
        s->next = 0;
        return 0;
    }
    if (s->next < sizeof(tiers) / sizeof(tiers[0]) &&
        now_ms - s->since_ms >= tiers[s->next]) {
        return tiers[s->next++];
    }
    return 0;
}

/* Select the most recent threshold after a scheduling gap. */
static inline unsigned o2n_freeze_due(O2nFreezeTiers *s, uint64_t now, uint64_t frame,
                                      unsigned *skipped)
{
    unsigned due = 0, tier;
    *skipped = 0;
    while ((tier = o2n_freeze_tier(s, now, frame))) {
        *skipped += due != 0;
        due = tier;
    }
    return due;
}
