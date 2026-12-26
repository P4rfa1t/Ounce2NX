/*
 * Frame generation for a game that presents at interval 1, at whatever
 * rate it reaches: how many refreshes a present fills with pictures
 * (nvn_fg.c o2n_fg_fill).
 *
 * Such a present does not say how long the game's frames take. The count
 * has a base: 1 (the game's frame alone, no frames made), 2 (a made frame
 * and the game's own: 30 frames a second shown at 60) or 3 (two made
 * frames, 20 at 60).
 *
 * Base 1 becomes 2 when a window of presents is slower than O2N_FGF_SLOW_NS
 * a frame. From then on the display says what is needed: the margin of a
 * present's first made frame, from its end on the GPU to the refresh it
 * was due at. When it is short, the display is about to show a picture
 * again, and a present at base 2 gets a third one. When O2N_FGF_UP
 * presents of a window need that the base becomes 3: a steady 20 looks
 * smoother than a mix.
 *
 * Going back: the display holds a game that is faster than its pictures,
 * so neither the margins nor the time between presents say how fast it
 * could be. The base below is tried after enough presents that could do
 * with fewer pictures: at base 3 those with a long margin, at base 2 those
 * without a short one while the game's part on the CPU, which the display
 * does not hold, is under O2N_FGF_FAST_NS. When a try does not last the
 * next one takes twice as many, up to O2N_FGF_TRY_MAX times.
 *
 * Portable: it builds on the PC as is. Service thread only.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#define O2N_FGF_MOST 3u
/* Presents looked at together. */
#define O2N_FGF_WINDOW 20u
/* Base 1: a frame longer than this on average (48 a second). */
#define O2N_FGF_SLOW_NS 20833333ull
/* 45 fps target: avoid promoting a game already reaching the target. */
#define O2N_FGF_SLOW_45_NS 22222223ull
/* The most one frame counts for in that average (15 a second). */
#define O2N_FGF_FRAME_MAX_NS 66666667ull
/* A margin under SHORT is short, one over LONG long. */
#define O2N_FGF_SHORT_NS 6000000ll
#define O2N_FGF_LONG_NS  10000000ll
#define O2N_FGF_FAST_NS  17500000ull
#define O2N_FGF_UP       7u
/* Such presents before base 1 or 2 is tried from the one above (any other
   takes an eighth of them off), and the most times that. A try lasts when
   the base stays KEPT presents. */
#define O2N_FGF_TRY_1   600u
#define O2N_FGF_TRY_2   60u
#define O2N_FGF_TRY_MAX 16u
#define O2N_FGF_KEPT    200u

typedef struct {
    uint32_t base; /* 1 to 3; 0 before the first present */
    int64_t margin;
    bool known;  /* margin is new since the present before */
    bool more;   /* the present before had a picture more than its base */
    bool tried;  /* the base was tried from the one above */
    uint32_t n;  /* presents of this window, */
    uint32_t extra; /* of them with a picture more, */
    uint64_t took;  /* and what their frames took (ns) */
    uint64_t last;  /* time of the present before */
    uint64_t cpu;   /* a frame's CPU part on average (ns; 0: not known) */
    uint32_t calm;  /* presents that could do with fewer pictures */
    uint32_t since; /* presents at this base, to O2N_FGF_KEPT */
    uint32_t rarer[O2N_FGF_MOST + 1u]; /* by base: a try takes this many times more */
    /* For the frame pacing report, which clears them: presents by pictures
       (0: a picture more), and changes of the base up and down. */
    uint32_t w_n[O2N_FGF_MOST + 1u], w_up, w_down;
} O2nFgFill;

/* The margin of a present's first made frame (ns, below 0: late). */
void o2n_fgf_margin(O2nFgFill *f, int64_t margin);

/* The refreshes the present at time now (ns) fills, 1 to O2N_FGF_MOST; 1:
   no frames made. cpu: the CPU part of the game's last frame (ns; 0: not
   known). f->base is the count without a short margin. */
uint32_t o2n_fgf_next(O2nFgFill *f, uint64_t now, uint64_t cpu);
uint32_t o2n_fgf_next_target(O2nFgFill *f, uint64_t now, uint64_t cpu, uint32_t target);
