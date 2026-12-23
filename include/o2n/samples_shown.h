/* emulator_compat: what the NVN replay (nvn_dk.c, OP_COUNTER) writes for a
 * samples-passed report instead of the GPU's count.
 *
 * Eden on Qualcomm, ARM and Turnip drivers does not resolve these counts on
 * the GPU: it writes each one from the host after a later fence, and drops
 * it when anything else writes there first. A game that reads its
 * occlusion results then reads counts from another frame or another
 * object, and hides objects that are in view for a frame: walls and floors
 * flash.
 *
 * With emulator_compat on, every samples-passed report writes the next
 * count of this sequence through the inline-to-memory engine. Each count is
 * above the one before by more than a 1080p frame's pixels, so the count
 * between any two reports, and each report alone, says "in view", and no
 * object is culled by an occlusion query. The step is odd, so the low 32
 * bits of a count are never 0 either (for 2^32 counts), for a game that
 * reads only those.
 *
 * Portable: it builds on the PC as is. Service thread only.
 */
#pragma once

#include <stdint.h>

#define O2N_SAMPLES_SHOWN_STEP ((UINT64_C(1) << 22) + 1u)

/* The next count. *seq starts at 0 and is the last count written. */
static inline uint64_t o2n_samples_shown_next(uint64_t *seq)
{
    *seq += O2N_SAMPLES_SHOWN_STEP;
    return *seq;
}
