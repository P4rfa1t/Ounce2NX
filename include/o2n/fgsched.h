/*
 * Frame generation's schedule (frame_generation_target, o2n/config.h):
 * which refreshes of a game present get a new picture (nvn_dk.c
 * present_fg, nvn_fg.c).
 *
 * A game present of present interval k (2 to O2N_FGS_K_MAX refreshes at
 * 60 Hz: 30, 20 or 15 frames a second) spans k refreshes, its slots 0 to
 * k - 1. Slot j can show the frame at (j + 1) / k between the game's last
 * two frames; at slot k - 1 that is the game's own frame. The target sets
 * the step: the refreshes each shown picture stays up, its swap interval
 * (1 at 60 frames a second, 2 at 30). With r0 the refreshes from the
 * generator's restart to the present's first one, slot j shows a picture
 * when (r0 + j + 1) % step == 0, with r0 taken as 0 when k is a multiple
 * of the step (its last picture is then always the game's own).
 *
 * Step 1: every slot, k pictures at interval 1. Step 2: every second
 * refresh, counted across presents, so the pictures stay 2 refreshes
 * apart. At k = 3 that is slot 1 (r0 even) or slots 0 and 2 (r0 odd); at
 * k = 4 always slots 1 and 3 (after an odd count, the picture before then
 * stays up 3 refreshes once). A present of
 * interval k <= step gets no frames made (o2n_fgs_k): it is shown as it
 * is. With frame_generation_target = auto each present has the step of its
 * interval (o2n_fgs_step_auto): 60 for a game at 30, 30 for one at 20 or
 * 15.
 *
 * Target 45 selects three of every four refreshes, with holds cycling
 * 1, 1, 2. Its phase is carried across presents, even at interval 4.
 *
 * Portable: it builds on the PC as is. Service thread only.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

/* The longest present interval that gets frames made (15 frames a second). */
#define O2N_FGS_K_MAX 4u

/* Minimum hold for a target: 2 for 30, otherwise 1 (60 or 45). */
uint32_t o2n_fgs_step(uint32_t target);

static inline int64_t o2n_fg_memory_delta_kib(uint64_t before, uint64_t after)
{
    return ((int64_t)after - (int64_t)before) / 1024;
}

/* k for a present of this interval that gets frames made at this step:
   the interval when it is 2 to O2N_FGS_K_MAX and above the step, else 0. */
uint32_t o2n_fgs_k(int32_t interval, uint32_t step);

/* The slots of a present of interval k (1 to O2N_FGS_K_MAX) that show a
   picture, bit j for slot j, for its first refresh r0. Only r0 % step
   matters. A step of 0 counts as 1. */
uint32_t o2n_fgs_slots(uint32_t r0, uint32_t k, uint32_t step);

/* Immediate mode shows the new original in slot k-1, delay shows the
   previous original in slot 0. Align the two-refresh hold so it covers a
   generated slot, not an original, at steady intervals 2 and 4. */
static inline uint32_t o2n_fgs_start45(bool delay)
{
    return delay ? 0u : 1u;
}

/* Phase is the next refresh modulo 4. Phase 3 is already covered by
   the picture at phase 2. Holds are indexed by slot; omitted slots are 0. */
uint32_t o2n_fgs_plan45(uint32_t *phase, uint32_t k, uint8_t holds[O2N_FGS_K_MAX]);

/* Advance a modelled flip when the image for its successor became available
   at an observed refresh. The successor can scan out from the next refresh. */
uint64_t o2n_fgs_acquire_flip(uint64_t flip, uint32_t hold, uint64_t edge);

/* The next hold in the 1, 1, 2 picture cycle, advancing picture phase. */
uint8_t o2n_fgs_hold45(uint32_t *phase);

/* The first slot of slots at or after from and below k; k when there is
   none. */
uint32_t o2n_fgs_next(uint32_t slots, uint32_t from, uint32_t k);

/* The refresh count after a present of interval k that started at r0,
   kept below the step (only r0 % step matters), from the phase
   o2n_fgs_slots used. */
uint32_t o2n_fgs_after(uint32_t r0, uint32_t k, uint32_t step);

/* frame_generation_target = auto (O2N_FG_TARGET_AUTO, o2n/config.h): the
   step of a present of interval k: 1 (60 frames a second) for interval 2,
   a game at 30; 2 (30) for 3 and 4, a game at 20 or 15. */
uint32_t o2n_fgs_step_auto(uint32_t k);

/* With auto the step can change from one present to the next, so the
   count says what holds at either step: 1 when the next present's slot 0
   is free (the picture before is down by then), 0 when the picture before
   still shows there (a present at step 2 whose last picture runs into the
   next one). o2n_fgs_after at step 2 gives just that. The slots of a
   present of interval k at its step: at step 2 o2n_fgs_slots; at step 1
   every slot, but slot 0 when r0 is 0: its picture would go up a refresh
   late, and every later picture with it. */
uint32_t o2n_fgs_slots_auto(uint32_t r0, uint32_t k);

/* The count after such a present: at step 2 o2n_fgs_after; at step 1, 1
   (its last picture is down when the next present starts). After a start
   (a picture alone at slot 0, at interval k) it is 1 too (nvn_fg.c). */
uint32_t o2n_fgs_after_auto(uint32_t r0, uint32_t k);

/* frame_generation_ahead: the later slots of slots (a present of interval
   k) whose made frame is generated ahead, right after the present's first
   picture: those from 1 to k - 2 (slot 0 is the present's first, slot
   k - 1 the game's own). At most O2N_FGS_K_MAX - 2. */
uint32_t o2n_fgs_ahead(uint32_t slots, uint32_t k);

/* The generator's output images (nvn_fg.c, limitlessNX's
   generated_images). Each generate writes the next one, so an image is
   written again O2N_FGS_IMAGES generates later. Every stage of a present
   is sent before the next present's push (nvn_dk.c, pending presents), so
   the images still to be copied are at most those generated ahead for one
   present (o2n_fgs_ahead): two at k = 4. */
#define O2N_FGS_IMAGES 2u
