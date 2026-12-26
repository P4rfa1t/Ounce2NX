/*
 * Frame generation's pace (frame_generation_pace, o2n/config.h): the
 * pictures of a game present when they follow the game's real frame time
 * (nvn_fg.c o2n_fg_plan, nvn_dk.c present_fg).
 *
 * The slots of o2n/fgsched.h give each game frame the display time its
 * present interval asks for: 3 refreshes at 20 frames a second. A game
 * frame that took longer leaves the display without a new picture, and the
 * one before is shown again: one refresh for every 16.7 ms the game falls
 * behind. Here a game frame gets the display time it took, on average, and
 * the pictures divide it evenly, so each one is a little less further on
 * in the game's motion and none is shown again.
 *
 * Places. A present has the game's frame before and its new one. The place
 * of a picture is where it stands between the two: 0 the frame before,
 * O2N_FGP_ONE the new one, which is place 0 of the next present. Pictures
 * stand one step apart, across presents:
 *     step = hold / refreshes a game frame gets
 * (hold: a picture's swap interval, cycling 1, 1, 2 at 45 fps). At 20
 * frames a second and hold 2 that
 * is 2/3: places 0 and 2/3, then 1/3, two made frames for two of the
 * game's. A picture close to place 0 is the game's frame before itself,
 * copied, in slot 0; the others are made frames, in slots 1 and up.
 *
 * The display time of a game frame is the game's frame time, smoothed,
 * never less than its present interval, and corrected by the lead: how long
 * before a picture at place 0 is due the new frame is ready for it. A made
 * frame at place p is due p of a game frame later, so
 *     lead = margin + (1 - p) * frame time
 * with its margin the time from its work done to its due refresh. The lead
 * is steered to most of a game frame and a reserve for the game's uneven
 * frames (O2N_FGP_RESERVE_NS and twice their mean deviation): with less,
 * a game frame gets more display time, and with more, less. A game that
 * waits for the display has a large lead and gets its present interval.
 *
 * Portable: it builds on the PC as is. Service thread only. Times are
 * nanoseconds.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

/* A game frame, in places. */
#define O2N_FGP_ONE 65536
/* Slot 0 (the game's frame before) and the made frames of one present. A
   game frame gets at most hold * (O2N_FGP_SLOTS - 1) refreshes, or six
   for the fractional target. */
#define O2N_FGP_SLOTS 6u
/* A picture this close to a game frame is that frame. */
#define O2N_FGP_SNAP (O2N_FGP_ONE / 16)

/* The lead's reserve: its least and its most. */
#define O2N_FGP_RESERVE_NS 8000000
#define O2N_FGP_RESERVE_MAX_NS 33000000
/* While no lead is known, a game frame gets this much more display time, so
   that pictures queue up until the display's refresh times are seen. */
#define O2N_FGP_BLIND_NS 4000000
/* A lead not renewed for this many presents is not known any more. */
#define O2N_FGP_LEAD_OLD 8u

/* Since the last take, for the frame pacing summary. */
typedef struct {
    uint64_t frames;       /* presents planned */
    uint64_t copies, made; /* their pictures: the game's own, made frames */
    uint64_t base;         /* presents given their interval's display time */
    uint64_t given;        /* the display time given (ns), its least and most */
    uint64_t given_min, given_max;
    uint64_t leads;        /* leads reported, their sum, least and most (ns) */
    int64_t lead_sum, lead_min, lead_max;
    int64_t want_sum;      /* the leads wanted at those reports (ns) */
} O2nFgPaceStats;

typedef struct {
    uint32_t k, hold;  /* the last present's interval and swap interval; 0: none yet */
    uint64_t last;     /* its time; 0: none since a start */
    int64_t frame;     /* the game's frame time, smoothed */
    int64_t dev;       /* its mean deviation, smoothed */
    int64_t lead;      /* the last lead reported */
    uint32_t lead_age; /* presents planned since it; O2N_FGP_LEAD_OLD: not known */
    uint32_t phase45; /* next picture in the 1, 1, 2 hold cycle */
    int32_t place;     /* the next picture's place in the next present */
    O2nFgPaceStats st;
} O2nFgPace;

/* The generator starts (again) with a game frame at time now, shown alone:
   the next present begins with a copy of it. The frame time is kept. */
void o2n_fgp_start(O2nFgPace *p, uint64_t now);

/* The pictures of the present at time now, of present interval k (1 or
   more), each up hold refreshes (1 or more): the slots that show one (bit
   j: slot j) and their places (0 to O2N_FGP_ONE, growing with the slot). */
uint32_t o2n_fgp_plan(O2nFgPace *p, uint64_t now, uint32_t k, uint32_t hold,
                      int32_t place[O2N_FGP_SLOTS]);

/* The fractional 45 fps target, with each selected slot's hold (1 or 2).
   The picture phase is carried across plans and reset by o2n_fgp_start. */
uint32_t o2n_fgp_plan45(O2nFgPace *p, uint64_t now, uint32_t k,
                        int32_t place[O2N_FGP_SLOTS], uint8_t holds[O2N_FGP_SLOTS]);

/* The first made frame of a present, at this place, was done margin ns
   before the refresh it was due at (below 0: after it). */
void o2n_fgp_margin(O2nFgPace *p, int64_t margin, int32_t place);

/* The lead wanted now. */
int64_t o2n_fgp_want(const O2nFgPace *p);

/* The figures since the last take, then cleared. */
void o2n_fgp_take(O2nFgPace *p, O2nFgPaceStats *out);
