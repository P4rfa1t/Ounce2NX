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

static void fgs_tier(O2nFgAdmission *a, O2nFgTier tier)
{
    a->tier = tier;
    a->healthy = a->healthy60 = 0;
    a->over_fg = 0;
    a->generation++;
    o2n_fgs_grace(a);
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

static uint64_t fgs_load(const O2nFgAdmission *a, O2nFgTier tier)
{
    return (uint64_t)a->gpu_us + o2n_fgs_cost_us(a, tier);
}

void o2n_fgs_sample(O2nFgAdmission *a, O2nFgTier requested, bool automatic,
                    uint32_t generation, uint32_t gpu_us)
{
    if (generation != a->generation) {
        return;
    }
    if (!gpu_us) {
        a->healthy = a->healthy60 = a->over_native = a->over_fg = 0;
        return;
    }
    /* Require another sample to establish sustained load at startup. Bound
       the influence of a hitch on recovery even when it trips the fast path. */
    uint32_t max_sample = a->gpu_us ? 45000u : O2N_FGS_BUDGET_US;
    a->gpu_us = fgs_cost_update(a->gpu_us, gpu_us > max_sample ? max_sample : gpu_us);
    if (gpu_us <= 34500u) {
        a->over_native = 0;
    } else if (a->over_native < 2u) {
        a->over_native++;
    }
    O2nFgTier tier = a->tier == O2N_FGS_DEFAULT ? requested : a->tier;
    bool overload = gpu_us > 45000u || a->over_native >= 2u || a->gpu_us > O2N_FGS_BUDGET_US;
    if (overload) {
        if (tier != O2N_FGS_BYPASS) {
            fgs_tier(a, O2N_FGS_BYPASS);
        } else {
            a->healthy = a->healthy60 = 0;
        }
        return;
    }

    if (automatic && tier != O2N_FGS_BYPASS) {
        uint64_t low = fgs_load(a, O2N_FGS_45);
        /* A persistent FG deficit can warrant bypass even when native fits. */
        a->over_fg = low > O2N_FGS_BUDGET_US ? a->over_fg + 1u : 0;
        if (a->over_fg >= 3u) {
            fgs_tier(a, O2N_FGS_BYPASS);
            return;
        }
        if (tier == O2N_FGS_60 && fgs_load(a, tier) > 32500u && low <= O2N_FGS_BUDGET_US) {
            fgs_tier(a, O2N_FGS_45);
            return;
        }
    }

    O2nFgTier next = automatic && tier == O2N_FGS_BYPASS ? O2N_FGS_45 : requested;
    a->healthy = tier != next && fgs_load(a, next) + O2N_FGS_GUARD_US <= O2N_FGS_BUDGET_US
                     ? a->healthy + 1u : 0;
    a->healthy60 = automatic && tier == O2N_FGS_BYPASS &&
                           fgs_load(a, O2N_FGS_60) + O2N_FGS_GUARD_US <= O2N_FGS_BUDGET_US
                       ? a->healthy60 + 1u : 0;
    if (a->healthy60 >= O2N_FGS_HEALTHY_FRAMES) {
        fgs_tier(a, O2N_FGS_60);
    } else if (a->healthy >= O2N_FGS_HEALTHY_FRAMES) {
        /* If 60 already fits, let that streak finish before choosing 45. */
        if (!a->healthy60) {
            fgs_tier(a, next);
        } else {
            a->healthy = O2N_FGS_HEALTHY_FRAMES;
        }
    }
}

void o2n_fgs_grace(O2nFgAdmission *a)
{
    a->grace = O2N_FGS_GRACE_PAIRS;
    a->eligible_pairs = 0;
    a->miss_pair = 0;
}

uint32_t o2n_fgs_pair(O2nFgAdmission *a)
{
    if (++a->pair == 0) {
        a->pair++;
        a->miss_pair = 0;
        a->eligible_pairs = 0;
    }
    if (a->grace) {
        a->grace--;
        return 0;
    }
    if (a->eligible_pairs < 4u) {
        a->eligible_pairs++;
    }
    return a->pair;
}

bool o2n_fgs_gpu_miss(uint64_t due, uint64_t sent, uint64_t game, uint64_t start, uint64_t done)
{
    return game && game <= start && start <= done && sent <= due && done > due &&
           (game > due || done - start > due - game);
}

void o2n_fgs_first_miss(O2nFgAdmission *a, uint32_t pair)
{
    if (!pair || a->tier == O2N_FGS_BYPASS || a->pair - pair >= a->eligible_pairs ||
        pair == a->miss_pair) {
        return;
    }
    if (a->miss_pair && a->pair - a->miss_pair < 4u) {
        fgs_tier(a, O2N_FGS_BYPASS);
    } else {
        a->miss_pair = pair;
    }
}
