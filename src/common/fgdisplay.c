/* Frame generation's view of the display: see o2n/fgdisplay.h. */
#include "o2n/fgdisplay.h"

#include <string.h>

void o2n_fgd_edge(O2nFgDisplay *d, uint64_t t)
{
    if (t) {
        d->grid = t;
        d->edges++;
    }
}

void o2n_fgd_break(O2nFgDisplay *d)
{
    d->flip = 0;
    d->hold = 0;
}

/* The refresh on the grid at or after t. */
static uint64_t fgd_at_or_after(const O2nFgDisplay *d, uint64_t t)
{
    const uint64_t p = O2N_FGD_PERIOD_NS;
    if (t >= d->grid) {
        return d->grid + (t - d->grid + p - 1u) / p * p;
    }
    return d->grid - (d->grid - t) / p * p;
}

/* The refresh on the grid nearest t: a due refresh, which a new grid
   (seen with a little jitter) may put a little off the grid. */
static uint64_t fgd_nearest(const O2nFgDisplay *d, uint64_t t)
{
    return fgd_at_or_after(d, t > O2N_FGD_PERIOD_NS / 2u ? t - O2N_FGD_PERIOD_NS / 2u : 0u);
}

void o2n_fgd_input(O2nFgDisplay *d, uint64_t game, uint64_t start)
{
    d->in_game = game;
    d->in_start = start;
}

/* What held up a first picture sent at sent (at or before due) and not
   done by due (O2N_FGD_I_*). */
static uint32_t fgd_input(const O2nFgDisplay *d, uint64_t sent, uint64_t due)
{
    const uint64_t game = d->in_game, start = d->in_start, w = O2N_FGD_INPUT_NS;
    /* The game's queue stamps its frame's end before the fence the start
       waits for: a start before it is not a time to go by. */
    if (!game || !start || start < game) {
        return O2N_FGD_I_NONE;
    }
    const uint64_t last = start > sent ? start : sent;
    if (last <= due && due - last >= w) {
        return due - last >= O2N_FGD_FAR_NS ? O2N_FGD_I_FAR : O2N_FGD_I_WORK;
    }
    if (sent >= start) {
        return O2N_FGD_I_SENT;
    }
    if (game > due) {
        return O2N_FGD_I_AFTER;
    }
    return due - game < w ? O2N_FGD_I_TIGHT : O2N_FGD_I_START;
}

void o2n_fgd_picture(O2nFgDisplay *d, uint64_t sent, uint64_t done, uint32_t hold,
                     uint32_t kind)
{
    const uint64_t p = O2N_FGD_PERIOD_NS;
    if (!hold) {
        hold = 1;
    }
    d->margin_known = false;
    if (!d->grid) {
        d->blind++;
        d->flip = 0;
        d->in_game = d->in_start = 0;
        return;
    }
    const uint32_t kd = kind < O2N_FGD_KINDS ? kind : O2N_FGD_FIRST;
    uint64_t ready = done > sent ? done : sent;
    uint64_t flip = fgd_at_or_after(d, ready);
    if (d->flip) {
        uint64_t due = fgd_nearest(d, d->flip + (uint64_t)d->hold * p);
        d->margin = (int64_t)(due - ready);
        d->margin_known = true;
        if (kd == O2N_FGD_FIRST) {
            const uint64_t ms = 1000000ull, m = flip <= due ? due - ready : 0;
            d->first_margin[flip > due   ? O2N_FGD_M_LATE
                            : m < 2 * ms ? O2N_FGD_M_2
                            : m < 4 * ms ? O2N_FGD_M_4
                            : m < 8 * ms ? O2N_FGD_M_8
                            : m < p      ? O2N_FGD_M_17
                                         : O2N_FGD_M_MORE]++;
        }
        if (flip <= due) {
            flip = due;
        } else {
            uint64_t rep = (flip - due + p / 2u) / p;
            d->repeats += rep;
            if (sent > due) {
                d->sent_late += rep;
                d->by_cause[kd][O2N_FGD_C_SENT] += rep;
            } else {
                d->gpu_late += rep;
                d->by_cause[kd][O2N_FGD_C_GPU] += rep;
                if (kd == O2N_FGD_FIRST) {
                    d->first_input[fgd_input(d, sent, due)] += rep;
                }
            }
            d->by_kind[kd] += rep;
        }
    }
    d->pictures++;
    d->flip = flip;
    d->hold = hold;
    d->in_game = d->in_start = 0;
}

void o2n_fgd_take(O2nFgDisplay *d, O2nFgDisplay *out)
{
    *out = *d;
    d->edges = d->pictures = d->blind = d->repeats = d->sent_late = d->gpu_late = 0;
    memset(d->by_kind, 0, sizeof(d->by_kind));
    memset(d->by_cause, 0, sizeof(d->by_cause));
    memset(d->first_margin, 0, sizeof(d->first_margin));
    memset(d->first_input, 0, sizeof(d->first_input));
}
