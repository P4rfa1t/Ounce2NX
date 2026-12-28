#pragma once

#include <stdbool.h>
#include <stdint.h>

/* The scene's size, decided from the frames before (dyn_ctl, o2n/config.h).
   Pure: no clock and no graphics of its own, so it can be tried on a PC.

   The size moves in steps of 1/40 of the render size, and only when it has to:
   a game's own controller changes it by a few pixels nearly every frame, so
   every thin edge of a still picture is drawn elsewhere each time and shimmers,
   and it takes one long frame (a shader being read) for a slow GPU and drops to
   the floor.

   Two things decide it, both medians, so that one odd frame counts for nothing:
   - the GPU's own work of a frame (o2n_dynctl_gpu), the waits between its
     submits left out;
   - the part of a frame the GPU does not run (o2n_dynctl_frame): the replay of
     the first lists it waits for, the game's step from one frame to the next.
     A game that waits for the GPU at each frame has that part on top of the
     GPU's work, and by the GPU's work alone a frame that comes late every time
     looks as if it had room to spare. It is only known when frames are late (on
     time they wait for the display), so it is learned then and fades slowly.
   When a smaller scene did not make late frames shorter (the processor is what
   they wait for), the size goes back up and that part is left out for a while. */
#define O2N_DYNCTL_TOP 39u /* 0.975: the last pass smooths edges when it enlarges */
#define O2N_DYNCTL_LAST 9u /* frames the second median is taken over */

typedef struct {
    float raw[5], worst, m;
    uint32_t n, k, since, calm, need, up_ago, changes, over;
    /* Far below its time: frames of it, how many it takes, the longest. */
    uint32_t far, far_need;
    float far_worst;
    /* The part the GPU does not run, over what the limits below allow for. */
    float extra;
    float took[O2N_DYNCTL_LAST], rest[O2N_DYNCTL_LAST];
    uint32_t frames;
    float took_m, rest_m;
    /* A step down made for it: frames since, the size and that part before,
       the milliseconds it should bring. */
    uint32_t trial, trial_k;
    float trial_rest, trial_gain;
    uint32_t off, off_len; /* frames it is still left out, how many next time */
    uint32_t learned_ago, slow; /* frames since it last grew, how slowly it fades */
    uint32_t steps, useless; /* steps down made for it, those taken back */
} O2nDynCtl;

/* The GPU's work of one more frame, ms. */
void o2n_dynctl_gpu(O2nDynCtl *c, float gpu_ms);

/* One more frame read back: its work from present to present without the waits
   for the display (took_ms) and the GPU's part of it, ms. */
void o2n_dynctl_frame(O2nDynCtl *c, float took_ms, float gpu_ms);

/* At each present: the size to draw at, in 1/40; bottom: the least allowed. */
uint32_t o2n_dynctl_step(O2nDynCtl *c, uint32_t bottom);
