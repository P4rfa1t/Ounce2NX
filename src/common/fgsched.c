/* Frame generation's schedule: see o2n/fgsched.h. */
#include "o2n/fgsched.h"
#include "o2n/fgdisplay.h"

uint32_t o2n_fgs_step(uint32_t target)
{
    return target == 30u ? 2u : 1u;
}

uint32_t o2n_fgs_k(int32_t interval, uint32_t step)
{
    return interval >= 2 && (uint32_t)interval <= O2N_FGS_K_MAX && (uint32_t)interval > step
               ? (uint32_t)interval
               : 0u;
}

/* The phase a present starts at: r0 % step, but 0 for an interval that is
   a multiple of the step, so that its last picture is the game's own. */
static uint32_t fgs_phase(uint32_t r0, uint32_t k, uint32_t step)
{
    return k % step == 0 ? 0u : r0 % step;
}

uint32_t o2n_fgs_slots(uint32_t r0, uint32_t k, uint32_t step)
{
    if (!step) {
        step = 1;
    }
    uint32_t r = fgs_phase(r0, k, step), slots = 0;
    for (uint32_t j = 0; j < k && j < O2N_FGS_K_MAX; j++) {
        if ((r + j + 1u) % step == 0) {
            slots |= 1u << j;
        }
    }
    return slots;
}

uint8_t o2n_fgs_hold45(uint32_t *phase)
{
    uint8_t hold = *phase == 2u ? 2u : 1u;
    *phase = (*phase + 1u) % 3u;
    return hold;
}

uint32_t o2n_fgs_plan45(uint32_t *phase, uint32_t k, uint8_t holds[O2N_FGS_K_MAX])
{
    uint32_t slots = 0;
    for (uint32_t j = 0; j < O2N_FGS_K_MAX; j++) {
        holds[j] = 0;
        if (j < k) {
            uint32_t r = (*phase + j) % 4u;
            if (r != 3u) {
                slots |= 1u << j;
                holds[j] = o2n_fgs_hold45(&r);
            }
        }
    }
    *phase = (*phase + k) % 4u;
    return slots;
}

uint64_t o2n_fgs_acquire_flip(uint64_t flip, uint32_t hold, uint64_t edge)
{
    const uint64_t p = O2N_FGD_PERIOD_NS;
    if (!flip || !edge || edge < flip) {
        return flip;
    }
    /* Round away the small jitter between observed refreshes. */
    uint64_t refresh = (edge - flip + p / 2u) / p;
    return refresh < hold ? flip : flip + (refresh + 1u - hold) * p;
}

uint32_t o2n_fgs_next(uint32_t slots, uint32_t from, uint32_t k)
{
    for (uint32_t j = from; j < k && j < 32u; j++) {
        if (slots & (1u << j)) {
            return j;
        }
    }
    return k;
}

uint32_t o2n_fgs_after(uint32_t r0, uint32_t k, uint32_t step)
{
    if (!step) {
        step = 1;
    }
    return (fgs_phase(r0, k, step) + k % step) % step;
}

uint32_t o2n_fgs_step_auto(uint32_t k)
{
    return k <= 2u ? 1u : 2u;
}

uint32_t o2n_fgs_slots_auto(uint32_t r0, uint32_t k)
{
    uint32_t step = o2n_fgs_step_auto(k);
    if (step > 1u) {
        return o2n_fgs_slots(r0, k, step);
    }
    uint32_t all = k >= 32u ? UINT32_MAX : (1u << k) - 1u;
    return r0 % 2u || k < 2u ? all : all & ~1u;
}

uint32_t o2n_fgs_after_auto(uint32_t r0, uint32_t k)
{
    uint32_t step = o2n_fgs_step_auto(k);
    return step > 1u ? o2n_fgs_after(r0, k, step) : 1u;
}

uint32_t o2n_fgs_ahead(uint32_t slots, uint32_t k)
{
    if (k < 3u) {
        return 0u;
    }
    uint32_t below = k - 1u >= 32u ? UINT32_MAX : (1u << (k - 1u)) - 1u;
    return slots & below & ~1u;
}
