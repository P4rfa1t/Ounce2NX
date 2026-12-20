#pragma once

#include <stdint.h>

typedef struct {
    unsigned level;
    unsigned cheap;
    unsigned slow;
} O2nMovieSpeed;

enum {
    O2N_MV_SPEED_NORMAL = 0,
    O2N_MV_SPEED_FAST = 1,
    O2N_MV_SPEED_TURBO = 2
};

static inline void o2n_movie_speed_reset(O2nMovieSpeed *s)
{
    *s = (O2nMovieSpeed){0};
}

/* Escalate immediately for a very slow packet, or after three moderately
   slow packets. Recovery needs a sustained margin to avoid oscillation. */
static inline void o2n_movie_sample(O2nMovieSpeed *s, uint64_t ns)
{
    if (ns > 26000000) {
        s->level = O2N_MV_SPEED_TURBO;
        s->slow = 0;
    } else if (ns > 22000000) {
        if (s->level < O2N_MV_SPEED_FAST) {
            s->level = O2N_MV_SPEED_FAST;
        }
        if (s->level == O2N_MV_SPEED_TURBO || ++s->slow >= 3) {
            s->level = O2N_MV_SPEED_TURBO;
            s->slow = 0;
        }
    } else {
        s->slow = 0;
        if (ns > 18000000 && s->level < O2N_MV_SPEED_FAST) {
            s->level = O2N_MV_SPEED_FAST;
        }
    }

    if (s->level == O2N_MV_SPEED_TURBO && ns < 16000000) {
        if (++s->cheap >= 60) {
            s->level = O2N_MV_SPEED_FAST;
            s->cheap = 0;
        }
    } else if (s->level == O2N_MV_SPEED_FAST && ns < 14000000) {
        if (++s->cheap >= 60) {
            s->level = O2N_MV_SPEED_NORMAL;
            s->cheap = 0;
        }
    } else if (s->level == O2N_MV_SPEED_NORMAL || ns >= 16000000) {
        s->cheap = 0;
    }
}
