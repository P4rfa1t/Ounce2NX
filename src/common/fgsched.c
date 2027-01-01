/* Frame generation's schedule: see o2n/fgsched.h. */
#include "o2n/fgsched.h"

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

static void fgs_tier(O2nFgAdmission *a, O2nFgTier tier)
{
    a->tier = tier;
    a->healthy = 0;
    a->generation++;
    if (tier == O2N_FGS_BYPASS) {
        a->miss_pair = 0;
    }
}

static uint32_t fgs_cost_update(uint32_t old, uint32_t sample)
{
    return old ? (uint32_t)((3ull * old + sample + 2u) / 4u) : sample;
}

void o2n_fgs_cost(O2nFgAdmission *a, uint32_t push_us, uint32_t generate_us)
{
    if (push_us) {
        a->push_us = fgs_cost_update(a->push_us, push_us);
    }
    if (generate_us) {
        a->generate_us = fgs_cost_update(a->generate_us, generate_us);
    }
}

uint32_t o2n_fgs_cost_us(const O2nFgAdmission *a, O2nFgTier tier)
{
    if (tier != O2N_FGS_60 && tier != O2N_FGS_45) {
        return 0;
    }
    /* Conservative starting estimates until the running network has samples. */
    uint64_t push = a->push_us ? a->push_us : 6000u;
    uint64_t generate = a->generate_us ? a->generate_us : 8000u;
    uint64_t total = push + (tier == O2N_FGS_45 ? (generate + 1u) / 2u : generate);
    return total > UINT32_MAX ? UINT32_MAX : (uint32_t)total;
}

static bool fgs_fits(const O2nFgAdmission *a, O2nFgTier tier, uint32_t gpu_us)
{
    return gpu_us && (uint64_t)gpu_us + o2n_fgs_cost_us(a, tier) + O2N_FGS_GUARD_US <=
                         O2N_FGS_BUDGET_US;
}

void o2n_fgs_sample(O2nFgAdmission *a, O2nFgTier requested, bool automatic,
                    uint32_t generation, uint32_t gpu_us)
{
    if (gpu_us > O2N_FGS_BUDGET_US) {
        fgs_tier(a, O2N_FGS_BYPASS);
        return;
    }
    if (generation != a->generation) {
        return;
    }
    O2nFgTier tier = a->tier == O2N_FGS_DEFAULT ? requested : a->tier;
    if (automatic && gpu_us && tier != O2N_FGS_BYPASS && !fgs_fits(a, tier, gpu_us)) {
        fgs_tier(a, fgs_fits(a, O2N_FGS_45, gpu_us) ? O2N_FGS_45 : O2N_FGS_BYPASS);
        return;
    }
    O2nFgTier next = automatic && tier == O2N_FGS_BYPASS ? O2N_FGS_45 : requested;
    if (tier == next || !fgs_fits(a, next, gpu_us)) {
        a->healthy = 0;
    } else if (++a->healthy == O2N_FGS_HEALTHY_FRAMES) {
        fgs_tier(a, next);
    }
}

uint32_t o2n_fgs_pair(O2nFgAdmission *a)
{
    if (++a->pair == 0) {
        a->pair++;
        a->miss_pair = 0;
    }
    return a->pair;
}

void o2n_fgs_first_miss(O2nFgAdmission *a, uint32_t pair)
{
    if (!pair || a->tier == O2N_FGS_BYPASS || a->pair - pair >= 4u ||
        pair == a->miss_pair) {
        return;
    }
    if (a->miss_pair && a->pair - a->miss_pair < 4u) {
        fgs_tier(a, O2N_FGS_BYPASS);
    } else {
        a->miss_pair = pair;
    }
}
