#include "o2n/dynctl.h"

#include <string.h>

#define DC_TOP O2N_DYNCTL_TOP
#define DC_WAIT 8u       /* frames before a change shows in the measure */
#define DC_CALM 30u      /* frames with room to spare before a step up */
#define DC_CALM_MAX 300u
#define DC_OVER 32.3f    /* ms */
#define DC_FAR 34.5f     /* too long at once; between the two: DC_LATE frames of it */
#define DC_LATE 10u
#define DC_FIT 31.5f
#define DC_ROOM 30.7f
#define DC_FIXED 11.5f   /* the part of a frame that does not depend on the size */
#define DC_FAR_STEPS 3u   /* it would still fit this many steps larger, */
#define DC_FAR_ROOM 29.0f /* in this time, ms */
#define DC_FAR_NEED 12u   /* frames of it before a step up */
#define DC_FAR_NEED_MAX 96u

#define DC_SLOW 33.8f      /* frames this long come late, ms */
#define DC_REST 1.8f       /* the limits above leave this much for what the GPU does not run */
#define DC_REST_MAX 9.0f   /* more than this: not a frame the GPU holds up */
#define DC_REST_FLOOR 27u  /* no smaller than this for that part's sake */
#define DC_TRIAL 26u       /* frames after a step before its gain is known */
#define DC_OFF 600u
#define DC_OFF_MAX 4800u
#define DC_FADE 400u       /* frames for 1/e of it */
#define DC_FADE_MAX 3200u

static float median(const float *from, uint32_t n)
{
    float v[O2N_DYNCTL_LAST];
    memcpy(v, from, n * sizeof(v[0]));
    for (uint32_t i = 1; i < n; i++) {
        for (uint32_t j = i; j && v[j] < v[j - 1]; j--) {
            const float t = v[j];
            v[j] = v[j - 1];
            v[j - 1] = t;
        }
    }
    return v[n / 2];
}

/* The GPU's work at size to, from its work m at size from. */
static float at(float m, uint32_t from, uint32_t to)
{
    const float fixed = DC_FIXED < 0.6f * m ? DC_FIXED : 0.6f * m;
    const float r = (float)to / (float)from;
    return fixed + (m - fixed) * r * r;
}

void o2n_dynctl_gpu(O2nDynCtl *c, float gpu_ms)
{
    c->raw[c->n++ % 5u] = gpu_ms;
}

void o2n_dynctl_frame(O2nDynCtl *c, float took_ms, float gpu_ms)
{
    const uint32_t i = c->frames++ % O2N_DYNCTL_LAST;
    c->took[i] = took_ms;
    c->rest[i] = took_ms > gpu_ms ? took_ms - gpu_ms : 0.0f;
    c->learned_ago++;
    if (c->frames < O2N_DYNCTL_LAST) {
        return;
    }
    c->took_m = median(c->took, O2N_DYNCTL_LAST);
    c->rest_m = median(c->rest, O2N_DYNCTL_LAST);
    if (!c->slow) {
        c->slow = DC_FADE;
    }
    if (c->off) {
        c->off--;
        c->extra = 0.0f;
        return;
    }
    if (c->took_m > DC_SLOW && c->rest_m > DC_REST && c->rest_m < DC_REST_MAX) {
        const float want = c->rest_m - DC_REST;
        if (want > c->extra + 0.5f) {
            /* It had faded and frames came late again: let it stay longer. */
            if (c->learned_ago > 60u) {
                c->slow = c->extra > 0.2f && c->learned_ago < 4u * c->slow
                              ? (c->slow * 2u < DC_FADE_MAX ? c->slow * 2u : DC_FADE_MAX)
                              : DC_FADE;
            }
            c->learned_ago = 0;
        }
        c->extra += (want - c->extra) / 8.0f;
    } else {
        c->extra -= c->extra / (float)c->slow;
    }
}

/* Whether the last step down made for that part brought anything: what the GPU
   works less, a frame must take less, else the rest of it has grown as much. */
static bool useless(O2nDynCtl *c)
{
    if (!c->trial || ++c->trial <= DC_TRIAL) {
        return false;
    }
    c->trial = 0;
    const float grown = c->rest_m - c->trial_rest;
    if (c->took_m <= DC_SLOW || grown < 1.0f || grown < 0.7f * c->trial_gain) {
        c->off_len = DC_OFF;
        return false;
    }
    c->off_len = c->off_len ? c->off_len : DC_OFF;
    c->off = c->off_len;
    c->off_len = c->off_len * 2u < DC_OFF_MAX ? c->off_len * 2u : DC_OFF_MAX;
    c->extra = 0.0f;
    c->useless++;
    return true;
}

uint32_t o2n_dynctl_step(O2nDynCtl *c, uint32_t bottom)
{
    if (!c->k) {
        c->k = 34;
        c->need = DC_CALM;
        c->far_need = DC_FAR_NEED;
    }
    bottom = bottom < DC_TOP ? bottom : DC_TOP;
    const float m = c->m = median(c->raw, 5);
    const float x = c->extra;
    c->since++;
    c->up_ago++;
    /* Late by a little, and for that part's sake: no use waiting for more. */
    const bool late = x > 0.3f && c->took_m > DC_SLOW;
    uint32_t k = c->k;
    if (useless(c)) {
        k = c->trial_k > k ? c->trial_k : k;
    } else if (c->n >= 5 && c->since >= DC_WAIT && m > 6.0f && m < 500.0f) {
        if (m + x > (late ? DC_FIT + 0.2f : DC_OVER)) {
            /* For the GPU's own work alone as far down as it takes; for the rest
               of the frame's sake down to DC_REST_FLOOR. */
            const bool own = m > DC_OVER;
            const uint32_t low = own || bottom > DC_REST_FLOOR ? bottom : DC_REST_FLOOR;
            if (++c->over >= DC_LATE || m + x > DC_FAR) {
                while (k > low && (k == c->k || at(m, c->k, k) + x > DC_FIT) &&
                       (k > DC_REST_FLOOR || k == c->k || at(m, c->k, k) > DC_FIT)) {
                    k--;
                }
                if (k < c->k && c->up_ago < 150u) {
                    c->need = c->need * 2 < DC_CALM_MAX ? c->need * 2 : DC_CALM_MAX;
                    c->far_need = c->far_need * 2 < DC_FAR_NEED_MAX ? c->far_need * 2
                                                                    : DC_FAR_NEED_MAX;
                }
                if (k < c->k && !own) {
                    if (!c->trial) {
                        c->trial_k = c->k;
                        c->trial_rest = c->rest_m;
                        c->trial_gain = 0.0f;
                    }
                    c->steps++;
                    c->trial = 1;
                    c->trial_gain += m - at(m, c->k, k);
                }
            }
            c->calm = 0;
            c->worst = 0;
            c->far = 0;
            c->far_worst = 0;
        } else {
            c->over -= c->over != 0;
            c->worst = m > c->worst ? m : c->worst;
            if (c->up_ago > 600u) {
                c->far_need = DC_FAR_NEED;
            }
            /* Much room for a moment already: a slow clock (the charger plugged
               in or out) or a heavy scene is over. Up now, whatever need says
               and whichever frame was long before. */
            if (k + DC_FAR_STEPS > DC_TOP || at(m, k, k + DC_FAR_STEPS) + x > DC_FAR_ROOM) {
                c->far = 0;
                c->far_worst = 0;
            } else {
                c->far_worst = m > c->far_worst ? m : c->far_worst;
                if (++c->far >= c->far_need) {
                    c->worst = c->far_worst;
                    c->need = DC_CALM;
                    c->calm = DC_CALM;
                    c->far = 0;
                    c->far_worst = 0;
                }
            }
            if (++c->calm >= c->need) {
                while (k < DC_TOP && at(c->worst, c->k, k + 1) + x <= DC_ROOM) {
                    k++;
                }
                if (c->up_ago > 600u && c->need > DC_CALM) {
                    c->need = c->need / 2 > DC_CALM ? c->need / 2 : DC_CALM;
                }
                c->up_ago = k > c->k ? 0 : c->up_ago;
                c->calm = 0;
                c->worst = 0;
            }
        }
    }
    if (k != c->k) {
        c->k = k;
        c->since = 0;
        c->over = 0;
        c->changes++;
    }
    c->k = c->k > bottom ? c->k : bottom;
    return c->k;
}
