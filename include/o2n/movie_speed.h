#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    bool fast;
    unsigned cheap;
} O2nMovieSpeed;

static inline void o2n_movie_speed_reset(O2nMovieSpeed *s)
{
    *s = (O2nMovieSpeed){0};
}

/* One slow packet enables reduced filtering. Require a sustained margin
   before restoring it, so alternating I/P/B costs do not toggle it. */
static inline void o2n_movie_sample(O2nMovieSpeed *s, uint64_t ns)
{
    if (ns > 20000000) {
        s->fast = true;
    }
    if (s->fast && ns < 18000000) {
        if (++s->cheap >= 60) {
            s->fast = false;
            s->cheap = 0;
        }
    } else {
        s->cheap = 0;
    }
}
