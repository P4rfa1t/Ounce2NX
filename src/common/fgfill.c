/* Pictures for a game at whatever frame rate it reaches (o2n/fgfill.h). */
#include "o2n/fgfill.h"

void o2n_fgf_margin(O2nFgFill *f, int64_t margin)
{
    f->margin = margin;
    f->known = true;
}

static void fgf_window(O2nFgFill *f)
{
    f->n = 0;
    f->extra = 0;
    f->took = 0;
}

static void fgf_base(O2nFgFill *f, uint32_t base)
{
    if (base > f->base) {
        /* What the base above needs before it tries this one again. */
        uint32_t *r = &f->rarer[base];
        const bool failed = f->tried && f->since < O2N_FGF_KEPT;
        *r = failed ? (*r < O2N_FGF_TRY_MAX ? *r * 2u : O2N_FGF_TRY_MAX) : 1u;
        f->w_up++;
        f->tried = false;
    } else {
        f->w_down++;
        f->tried = true;
    }
    f->base = base;
    f->since = 0;
    f->calm = 0;
    f->more = false;
    fgf_window(f);
}

uint32_t o2n_fgf_next_target(O2nFgFill *f, uint64_t now, uint64_t cpu, uint32_t target)
{
    if (!f->base) {
        f->base = 1u;
        for (uint32_t i = 0; i <= O2N_FGF_MOST; i++) {
            f->rarer[i] = 1u;
        }
    }
    uint64_t took = f->last && now > f->last ? now - f->last : 0;
    f->last = now;
    f->took += took < O2N_FGF_FRAME_MAX_NS ? took : O2N_FGF_FRAME_MAX_NS;
    f->n++;
    f->since += f->since < O2N_FGF_KEPT;
    if (cpu) {
        cpu = cpu < O2N_FGF_FRAME_MAX_NS ? cpu : O2N_FGF_FRAME_MAX_NS;
        f->cpu = f->cpu ? f->cpu - f->cpu / 8u + cpu / 8u : cpu;
    }
    /* Each margin counts once. */
    const bool known = f->known;
    f->known = false;
    /* The present after one with a picture more gets none: the margins do
       not show that picture yet. */
    bool more = f->base == 2u && known && !f->more && f->margin < O2N_FGF_SHORT_NS;
    f->extra += more;
    const uint32_t need = (f->base == 2u ? O2N_FGF_TRY_1 : O2N_FGF_TRY_2) * f->rarer[f->base];
    const uint64_t slow = target == 45u ? O2N_FGF_SLOW_45_NS : O2N_FGF_SLOW_NS;
    const uint64_t fast = target == 45u ? O2N_FGF_SLOW_45_NS : O2N_FGF_FAST_NS;
    const bool fewer = f->base == 2u
                           ? f->margin >= O2N_FGF_SHORT_NS && f->cpu < fast
                           : f->margin > O2N_FGF_LONG_NS;
    if (known && fewer) {
        f->calm++;
    } else if (known) {
        f->calm -= f->calm > need / 8u ? need / 8u : f->calm;
    }
    if (f->base > 1u && f->calm >= need) {
        fgf_base(f, f->base - 1u);
        more = false;
    } else if (f->n >= O2N_FGF_WINDOW) {
        if ((f->base == 1u && f->took > slow * f->n) ||
            (f->base == 2u && f->extra >= O2N_FGF_UP)) {
            fgf_base(f, f->base + 1u);
            more = false;
        } else {
            fgf_window(f);
        }
    }
    f->more = more;
    f->w_n[more ? 0u : f->base]++;
    return f->base + more;
}

uint32_t o2n_fgf_next(O2nFgFill *f, uint64_t now, uint64_t cpu)
{
    return o2n_fgf_next_target(f, now, cpu, 60u);
}
