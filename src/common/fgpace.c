/* Frame generation's pace: see o2n/fgpace.h. */
#include "o2n/fgpace.h"
#include "o2n/fgsched.h"

#include "o2n/fgdisplay.h" /* O2N_FGD_PERIOD_NS */

#include <string.h>

/* The game's frame time follows each frame by 1/8, its deviation by 1/16;
   the display time a frame gets follows the lead's error by 1/4. */
#define FGP_FRAME_DIV 8
#define FGP_DEV_DIV 16
#define FGP_LEAD_DIV 4
/* The deviation before any is known. */
#define FGP_DEV_NS 3000000
/* The most a picture's place moves at a present to fall on the game's own
   frames again (o2n_fgp_plan): 1.5 ms of a 50 ms frame. */
#define FGP_NUDGE (O2N_FGP_ONE * 3 / 100)

static int64_t fgp_clamp(int64_t v, int64_t lo, int64_t hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

static uint32_t fgp_gcd(uint32_t a, uint32_t b)
{
    while (b) {
        uint32_t t = a % b;
        a = b;
        b = t;
    }
    return a;
}

void o2n_fgp_start(O2nFgPace *p, uint64_t now)
{
    p->last = now;
    p->place = 0;
    p->phase45 = 0;
    p->lead = 0;
    p->lead_age = O2N_FGP_LEAD_OLD;
}

int64_t o2n_fgp_want(const O2nFgPace *p)
{
    int64_t reserve = fgp_clamp(O2N_FGP_RESERVE_NS + 2 * p->dev, O2N_FGP_RESERVE_NS,
                                O2N_FGP_RESERVE_MAX_NS);
    return p->frame * 9 / 10 + reserve;
}

void o2n_fgp_margin(O2nFgPace *p, int64_t margin, int32_t place)
{
    if (!p->frame) {
        return;
    }
    p->lead = margin + (O2N_FGP_ONE - (int64_t)place) * p->frame / O2N_FGP_ONE;
    p->lead_age = 0;
    O2nFgPaceStats *s = &p->st;
    s->lead_min = s->leads && s->lead_min < p->lead ? s->lead_min : p->lead;
    s->lead_max = s->leads && s->lead_max > p->lead ? s->lead_max : p->lead;
    s->lead_sum += p->lead;
    s->want_sum += o2n_fgp_want(p);
    s->leads++;
}

/* The display time the next game frame gets. */
static int64_t fgp_given(const O2nFgPace *p, bool fractional)
{
    const int64_t base = (int64_t)(p->k * O2N_FGD_PERIOD_NS);
    int64_t g = p->frame;
    if (p->lead_age < O2N_FGP_LEAD_OLD) {
        g += (o2n_fgp_want(p) - p->lead) / FGP_LEAD_DIV;
    } else {
        g += O2N_FGP_BLIND_NS;
    }
    /* Five successive fractional holds span at least six refreshes.
       Keep room for every made picture, even when slot 0 is not used. */
    const uint32_t refreshes = fractional ? (O2N_FGP_SLOTS - 1u) * 4u / 3u
                                          : p->hold * (O2N_FGP_SLOTS - 1u);
    const int64_t most = (int64_t)(refreshes * O2N_FGD_PERIOD_NS);
    return fgp_clamp(g, base, most > base ? most : base);
}

static uint32_t fgp_plan(O2nFgPace *p, uint64_t now, uint32_t k, uint32_t hold,
                         int32_t place[O2N_FGP_SLOTS], uint8_t *holds)
{
    k = k ? k : 1u;
    hold = hold ? hold : 1u;
    const int64_t base = (int64_t)(k * O2N_FGD_PERIOD_NS);
    if (p->k != k || !p->frame) {
        /* The first, or the game changed its present interval: its new
           frame time is not known yet. */
        p->frame = base;
        p->dev = p->dev ? p->dev : FGP_DEV_NS;
    } else if (p->last && now > p->last) {
        int64_t f = (int64_t)(now - p->last);
        if (f > 2 * p->frame) {
            f = 2 * p->frame; /* one long frame does not set the pace */
        }
        const int64_t d = f > p->frame ? f - p->frame : p->frame - f;
        p->dev += (d - p->dev) / FGP_DEV_DIV;
        p->frame += (f - p->frame) / FGP_FRAME_DIV;
    }
    p->k = k;
    p->hold = hold;
    p->last = now;
    if (p->lead_age < O2N_FGP_LEAD_OLD) {
        p->lead_age++;
    }

    const int64_t given = fgp_given(p, holds != NULL);
    int32_t step = (int32_t)((int64_t)(hold * O2N_FGD_PERIOD_NS) * O2N_FGP_ONE / given);
    if (given == base) {
        /* The interval's own pattern, of the fewest made frames when its
           pictures fall on the game's own: moved there little by little. */
        step = (int32_t)((uint64_t)hold * O2N_FGP_ONE / k);
        const int32_t g = (int32_t)((uint64_t)fgp_gcd(hold, k) * O2N_FGP_ONE / k);
        int32_t off = p->place % g;
        if (off < 0) {
            off += g;
        }
        const int32_t to = off > g / 2 ? g - off : -off;
        p->place += (int32_t)fgp_clamp(to, -FGP_NUDGE, FGP_NUDGE);
        p->st.base++;
    }

    uint32_t slots = 0, made = 0;
    int32_t at = p->place;
    memset(place, 0, O2N_FGP_SLOTS * sizeof(place[0]));
    if (holds) {
        memset(holds, 0, O2N_FGP_SLOTS * sizeof(holds[0]));
    }
    while (at < O2N_FGP_ONE - O2N_FGP_SNAP && made + 1u < O2N_FGP_SLOTS) {
        uint32_t slot = 0;
        if (at < O2N_FGP_SNAP) {
            slots |= 1u;
            p->st.copies++;
        } else {
            made++;
            slot = made;
            slots |= 1u << made;
            place[made] = at;
            p->st.made++;
        }
        if (holds) {
            uint8_t h = o2n_fgs_hold45(&p->phase45);
            holds[slot] = h;
            /* Round the rational step once per picture, including at base. */
            at += (int32_t)((h * O2N_FGD_PERIOD_NS * O2N_FGP_ONE + given / 2) / given);
        } else {
            at += step;
        }
    }
    /* At most O2N_FGP_ONE on: pictures there was no slot for are left out. */
    p->place = at - O2N_FGP_ONE;
    if (p->place < -O2N_FGP_SNAP) {
        p->place = -O2N_FGP_SNAP;
    }

    O2nFgPaceStats *s = &p->st;
    s->given_min = s->frames && s->given_min < (uint64_t)given ? s->given_min : (uint64_t)given;
    s->given_max = s->frames && s->given_max > (uint64_t)given ? s->given_max : (uint64_t)given;
    s->given += (uint64_t)given;
    s->frames++;
    return slots;
}

uint32_t o2n_fgp_plan(O2nFgPace *p, uint64_t now, uint32_t k, uint32_t hold,
                      int32_t place[O2N_FGP_SLOTS])
{
    return fgp_plan(p, now, k, hold, place, NULL);
}

uint32_t o2n_fgp_plan45(O2nFgPace *p, uint64_t now, uint32_t k,
                        int32_t place[O2N_FGP_SLOTS], uint8_t holds[O2N_FGP_SLOTS])
{
    return fgp_plan(p, now, k, 1u, place, holds);
}

void o2n_fgp_take(O2nFgPace *p, O2nFgPaceStats *out)
{
    *out = p->st;
    memset(&p->st, 0, sizeof(p->st));
}
