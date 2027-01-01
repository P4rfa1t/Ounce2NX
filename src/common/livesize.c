/* The live scene size (o2n/livesize.h). */

#include "o2n/livesize.h"

#include <string.h>

/* Normal frames fit a 64-bit product. Widen only the intermediate for
   extreme inputs, saturating an unrepresentable extrapolation. */
static uint64_t scale(uint64_t x, uint64_t n, uint64_t d)
{
    __uint128_t product = (__uint128_t)x * n;
    if (product <= UINT64_MAX) {
        return (uint64_t)product / d;
    }
    __uint128_t result = product / d;
    return result > UINT64_MAX ? UINT64_MAX : (uint64_t)result;
}

static uint64_t smooth(uint64_t old, uint64_t value)
{
    return value >= old ? old + (value - old) / 4 : old - (old - value) / 4;
}

void o2n_live_fg_gpu(O2nLiveFg *f, uint32_t us)
{
    f->gpu_us = f->gpu_us ? (uint32_t)smooth(f->gpu_us, us) : us;
}

void o2n_live_fg_present(O2nLiveFg *f, bool repeated, bool gpu_late)
{
    /* A late submission can be CPU work. Give it half the weight of a
       GPU miss. One hitch contributes at most one sample. */
    uint32_t weight = gpu_late ? 1024u : repeated ? 512u : 0;
    f->late_q10 = (7u * f->late_q10 + weight) / 8u;
}

uint64_t o2n_live_fg_reserve(const O2nLiveFg *f, uint64_t budget_us, bool enabled,
                             bool active, bool paused, uint64_t recovery_us)
{
    if (!enabled || !active || paused) {
        return 0;
    }
    uint64_t feedback = scale(budget_us / 16, f->late_q10, 1024);
    uint64_t reserve = f->gpu_us + feedback;
    if (f->bypassed) {
        reserve = recovery_us && f->gpu_us > recovery_us ? f->gpu_us : recovery_us;
    }
    return reserve < budget_us / 4 ? reserve : budget_us / 4;
}

uint64_t o2n_live_reserve(uint64_t budget_us, uint64_t rest_us, uint64_t fg_us)
{
    /* Present delay from the FG queue may already be in rest. */
    uint64_t reserve = rest_us > fg_us ? rest_us : fg_us;
    return reserve < budget_us / 4 ? reserve : budget_us / 4;
}

#ifdef __SWITCH__
/* Switch initializes one controller before publishing g_live_on. */
static uint64_t g_live_floor;

uint64_t o2n_live_runtime_floor(void)
{
    return g_live_floor;
}
#endif

void o2n_live_init(O2nLiveSize *l, uint32_t rw, uint32_t rh, uint32_t fw, uint32_t fh,
                   uint32_t sw, uint32_t sh)
{
    memset(l, 0, sizeof(*l));
    l->model = true;
    l->rw = rw;
    l->rh = rh;
    l->sw = sw;
    l->sh = sh;
    if (sw && sh && fw < rw && fh < rh && (rw - fw) % sw == 0 && (rh - fh) % sh == 0 &&
        (rw - fw) / sw == (rh - fh) / sh) {
        l->steps = (rw - fw) / sw;
    }
#ifdef __SWITCH__
    g_live_floor = l->steps ? fw | (uint64_t)fh << 32 : 0;
#endif
}

uint64_t o2n_live_size(const O2nLiveSize *l)
{
    uint64_t w = l->rw - l->at * l->sw, h = l->rh - l->at * l->sh;
    return w | h << 32;
}

static uint64_t area(const O2nLiveSize *l, uint32_t at)
{
    uint64_t w = l->rw - at * l->sw;
    return w * w;
}

static void fit(O2nLiveSize *l, uint64_t p, uint64_t full)
{
    uint64_t prev = area(l, l->prev_at);
    uint64_t t = l->settled_ns;
    uint64_t hi = p > prev ? t : l->prev_ns;
    uint64_t lo = p > prev ? l->prev_ns : t;
    uint64_t dp = p > prev ? p - prev : prev - p;
    /* Negative slopes are noise or a scene change. Never extrapolate a
       negative intercept or mistake a large reversal for a flat slope. */
    if (!p || !dp || (lo > hi && lo - hi > hi / 4)) {
        return;
    }
    uint64_t pixel = scale(hi > lo ? hi - lo : 0, full, dp);
    uint64_t part = scale(pixel, p, full);
    if (part > t) {
        pixel = scale(t, full, p);
        part = t;
    }
    uint64_t fixed = t - part;
    if (l->confidence) {
        fixed = smooth(l->fixed_ns, fixed);
        pixel = smooth(l->pixel_full_ns, pixel);
    }
    uint64_t cap = scale(t, 85, 100);
    l->fixed_ns = fixed < cap ? fixed : cap;
    l->pixel_full_ns = pixel;
    l->confidence = 2;
}

static void observe(O2nLiveSize *l, uint64_t ns)
{
    uint64_t p = area(l, l->at), full = area(l, 0);
    if (l->confidence) {
        uint64_t part = scale(l->pixel_full_ns, p, full);
        uint64_t expected = part > UINT64_MAX - l->fixed_ns ? UINT64_MAX : l->fixed_ns + part;
        uint64_t error = ns > expected ? ns - expected : expected - ns;
        if (error <= expected / 4) {
            l->confidence = 2;
        } else if (--l->confidence == 0) {
            /* Discard both endpoints so the next fit cannot cross scenes. */
            l->prev_ns = l->fixed_ns = l->pixel_full_ns = 0;
            l->clean = 0;
        }
    }
    l->settled_ns = l->clean ? smooth(l->settled_ns, ns) : ns;
    if (l->clean < 2 && ++l->clean == 2 && l->prev_ns && l->at != l->prev_at &&
        l->confidence != 1) {
        fit(l, p, full);
    }
}

static uint32_t down_step(O2nLiveSize *l, uint64_t ns, uint64_t budget)
{
    uint64_t p = area(l, l->at), aim = scale(budget, O2N_LIVE_AIM, 100);
    uint64_t fixed = l->model && l->confidence == 2 ? l->fixed_ns : 0;
    uint32_t first = l->at + 1;
    if (fixed && fixed >= aim) {
        uint64_t saving = scale(l->pixel_full_ns, p - area(l, first), area(l, 0));
        if ((__uint128_t)saving * 200 < (__uint128_t)budget * 3) {
            l->fixed_stops++;
            return l->at;
        }
        return l->steps;
    }
    /* First step satisfying (ns - fixed) * wk^2 <= (aim - fixed) * w^2.
       Binary search also bounds the work for an unusually fine grid. */
    uint32_t last = l->steps;
    uint64_t variable = ns > fixed ? ns - fixed : 0;
    while (first < last) {
        uint32_t mid = first + (last - first) / 2;
        if ((__uint128_t)variable * area(l, mid) <= (__uint128_t)(aim - fixed) * p) {
            last = mid;
        } else {
            first = mid + 1;
        }
    }
    return first;
}

bool o2n_live_note(O2nLiveSize *l, uint64_t ns, uint64_t budget_ns, uint64_t of, uint64_t hold)
{
    if (!l->steps || !ns || !budget_ns || of <= l->last_of) {
        return false; /* fixed, or nothing new */
    }
    l->last_of = of;
    if (of < l->hold_to) {
        return false; /* a frame made at the size before the last step */
    }
    bool fast = false;
    if (l->model) {
        if (ns / 3 >= budget_ns) {
            l->severe = false;
            l->count.count = 0;
            return false;
        }
        observe(l, ns);
        bool severe = (__uint128_t)ns * 100 >= (__uint128_t)budget_ns * 112;
        fast = severe && l->severe && l->count.count == -1;
        l->severe = severe;
    }
    l->count.shrunk = l->at > 0;
    uint32_t under_n = l->retry_up ? 2 * O2N_LIVE_UNDER_N : O2N_LIVE_UNDER_N;
    int side = o2n_sgt_step(&l->count, ns, scale(budget_ns, O2N_LIVE_OVER, 100),
                            scale(budget_ns, O2N_LIVE_UNDER, 100), fast ? 2 : O2N_LIVE_OVER_N,
                            under_n);
    if (side < 0 || (side == 0 && l->at >= l->steps)) {
        return false;
    }
    uint32_t was = l->at;
    if (side == 0) {
        uint32_t k = down_step(l, ns, budget_ns);
        if (k == was) {
            return false;
        }
        /* A rise followed almost immediately by overload needs stronger
           evidence of spare time. Never delay the next downward move. */
        if (l->last_up && of - l->last_up <= 2 * O2N_LIVE_UNDER_N) {
            l->retry_up = true;
        }
        l->last_up = 0;
        l->at = k;
        l->downs++;
        l->fast_downs += fast;
    } else {
        l->retry_up = false;
        l->last_up = of;
        l->at--;
        l->ups++;
    }
    if (l->model) {
        l->prev_at = was;
        l->prev_ns = l->clean == 2 ? l->settled_ns : 0;
        l->clean = 0;
        l->severe = false;
    }
    l->hold_to = hold;
    return true;
}
