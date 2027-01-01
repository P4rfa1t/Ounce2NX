#pragma once

/*
 * The live scene size: dynamic resolution run by the runtime, for a game
 * without a resolution controller of its own. Each frame the runtime picks
 * the scene size, and the profile's code reads it from runtime memory
 * (scene_size live.lo / live.hi, o2n/config.h), so it can change between
 * frames, which the words a profile builds at boot cannot.
 *
 * The size moves in size_step steps between the render size and the floor,
 * from the scene GPU time figure (nvn_dk.c sgt_note: the load of a shown
 * frame, its GPU time plus the part of a frame the GPU does not run, on a
 * 60 Hz refresh at the rate aimed for, so a frame that fills its budget
 * reads as one refresh). A few frames in a row over the budget step down
 * to the first size predicted to fit. Two settled sizes separate fixed work
 * from work proportional to pixel count. Sustained spare time restores one
 * step at a time.
 * After a step, the figures of frames presented before the next one are of
 * the old size and wait out. With dynamic resolution off the size stays the
 * render size.
 *
 * Pure and host-tested; the game thread that presents calls it (nvn.c).
 */

#include <stdbool.h>
#include <stdint.h>

#include "o2n/pgate.h"

/* Percent of budget. At 30 Hz the rise threshold is 29.67 ms, the
   downward aim 30.33 ms and the overload threshold 31.67 ms. */
#define O2N_LIVE_OVER 95u
#define O2N_LIVE_UNDER 89u
#define O2N_LIVE_AIM 91u
#define O2N_LIVE_OVER_N 3u
#define O2N_LIVE_UNDER_N 8u

/* The caller removes present waits and limiter sleep from work_us.
   Ignore isolated late frames. Even sustained CPU stalls can contribute
   at most 1/8 of the budget. Halve the estimate on each timely frame. */
typedef struct {
    uint64_t us;
    bool late;
} O2nLiveRest;

static inline uint64_t o2n_live_rest(O2nLiveRest *r, uint64_t budget, uint64_t gpu,
                                     uint64_t work)
{
    bool late = work > budget && work - budget > budget / 16;
    if (late && r->late) {
        uint64_t sample = work > gpu ? work - gpu : 0;
        if (sample > budget / 8) {
            sample = budget / 8;
        }
        r->us = (3 * r->us + sample) / 4;
    } else {
        r->us /= 2;
    }
    r->late = late;
    return r->us;
}

/* The controller and the game hook share a 60 Hz scale. load_us includes
   the estimate of non-GPU work. A full budget always maps to one refresh. */
static inline uint64_t o2n_live_normalize(uint64_t load_us, uint32_t fps, uint32_t aim)
{
    if (!aim) {
        return 0;
    }
    /* Preserve both rounding points even on extreme input. */
    __uint128_t ns = (__uint128_t)load_us * 1000u * fps / 60u * 100u / aim;
    return ns > UINT64_MAX ? UINT64_MAX : (uint64_t)ns;
}

/* Owned by the graphics service thread. One GPU sample per game frame,
   one deadline sample per timed picture. No dependency on overlay reads. */
typedef struct {
    uint32_t gpu_us;
    uint32_t late_q10; /* recent fraction of missed deadlines, 1024 = all */
    bool bypassed;     /* the game is presenting on its own */
} O2nLiveFg;

void o2n_live_fg_gpu(O2nLiveFg *f, uint32_t us);
void o2n_live_fg_present(O2nLiveFg *f, bool repeated, bool gpu_late);
uint64_t o2n_live_fg_reserve(const O2nLiveFg *f, uint64_t budget_us, bool enabled,
                             bool active, bool paused, uint64_t recovery_us);
uint64_t o2n_live_reserve(uint64_t budget_us, uint64_t rest_us, uint64_t fg_us);

typedef struct {
    uint32_t rw, rh;    /* the render size: the largest */
    uint32_t sw, sh;    /* one step */
    uint32_t steps;     /* steps from the render size down to the floor (0: fixed) */
    uint32_t at;        /* steps below the render size now */
    O2nSgtCount count;  /* frames over or under in a row (o2n/pgate.h) */
    uint64_t last_of;   /* the present the last figure looked at timed */
    uint64_t hold_to;   /* figures of presents before this one are of an older size */
    uint64_t downs, ups;
    uint64_t last_up;    /* detect a quick reversal, ignoring stale samples */
    bool retry_up;       /* require one longer light streak after a reversal */
    bool model;          /* false keeps the original pixel-only controller */
    bool severe;         /* previous clean frame reached 112% */
    uint32_t clean;      /* current size: 0, 1, or settled (2) */
    uint32_t prev_at;
    uint64_t settled_ns, prev_ns;
    uint64_t fixed_ns, pixel_full_ns;
    uint32_t confidence; /* 2 after fitting, 0 after two consecutive misses */
    uint64_t fast_downs, fixed_stops;
} O2nLiveSize;

/* Render size rw x rh, floor fw x fh (the render size or larger: fixed),
   steps of sw x sh (0: fixed). The floor is a whole number of steps below
   the render size, the same across and down (o2n_scene_choice). */
void o2n_live_init(O2nLiveSize *l, uint32_t rw, uint32_t rh, uint32_t fw, uint32_t fh,
                   uint32_t sw, uint32_t sh);
/* The scene size now: width in the low 32 bits, height in the high. */
uint64_t o2n_live_size(const O2nLiveSize *l);

#ifdef __SWITCH__
/* The floor of the runtime's live controller, set at boot with its size. */
uint64_t o2n_live_runtime_floor(void);
/* Whether admission is bypassing FG while live resolution keeps its reserve. */
bool o2n_fg_bypass_recovery(void);
#endif
/* A present. ns: the scene GPU time figure (0: none yet); budget_ns: the
   figure of a frame that fills its budget; of: the present it timed; hold:
   the first present that can show a frame made at a size changed now.
   True when the size changed. */
bool o2n_live_note(O2nLiveSize *l, uint64_t ns, uint64_t budget_ns, uint64_t of, uint64_t hold);
