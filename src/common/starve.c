/* Starvation on a console core that two game cores share (o2n/starve.h). */

#include "o2n/starve.h"

#include <string.h>

void o2n_starve_init(O2nStarve *s)
{
    memset(s, 0, sizeof(*s));
    s->backoff = O2N_STARVE_BACKOFF_LOOKS;
}

/* The relief ends; a new test needs O2N_STARVE_HOLD_LOOKS looks of keeping
   a core again. */
static void relief_end(O2nStarve *s)
{
    s->on = false;
    s->nhog = s->ncand = s->nvictim = 0;
    s->run = s->idle = 0;
    s->wait = 0;
    for (uint32_t i = 0; i < s->n; i++) {
        s->held[i] = 0;
    }
}

static uint32_t place(const O2nStarve *s, uint64_t key, uint32_t hint)
{
    if (hint < s->n && s->key[hint] == key) {
        return hint;
    }
    for (uint32_t i = 0; i < s->n; i++) {
        if (s->key[i] == key) {
            return i;
        }
    }
    return O2N_STARVE_MAX;
}

uint32_t o2n_starve_look(O2nStarve *s, const O2nStarveThread *t, uint32_t n, uint64_t span,
                         uint64_t paused)
{
    if (n > O2N_STARVE_MAX) {
        n = O2N_STARVE_MAX;
    }
    /* The time the threads could run: a thread the relief paused kept its
       core if it ran three quarters of the rest. */
    const uint64_t time = span > paused ? span - paused : 0;
    uint32_t held[O2N_STARVE_MAX];
    bool low[O2N_STARVE_MAX];
    bool hog_kept = false, long_held = false;
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t k = place(s, t[i].key, i);
        const bool known = time && k < O2N_STARVE_MAX && t[i].cpu != UINT64_MAX &&
                           s->cpu[k] != UINT64_MAX && t[i].cpu >= s->cpu[k];
        const uint64_t d = known ? t[i].cpu - s->cpu[k] : 0;
        held[i] = known && d * 4 >= time * 3 ? s->held[k] + 1 : 0;
        low[i] = known && d * 32 < time;
        long_held |= held[i] >= O2N_STARVE_HOLD_LOOKS;
        for (uint32_t j = 0; s->on && held[i] && j < s->nhog; j++) {
            hog_kept |= s->hog[j] == t[i].key;
        }
    }
    for (uint32_t i = 0; i < n; i++) {
        s->key[i] = t[i].key;
        s->cpu[i] = t[i].cpu;
        s->held[i] = held[i];
        s->low[i] = low[i];
    }
    s->n = n;
    if (s->on) {
        if (!time || hog_kept) {
            return O2N_STARVE_NONE;
        }
        relief_end(s);
        return O2N_STARVE_FREED;
    }
    if (s->wait) {
        s->wait--;
        return O2N_STARVE_NONE;
    }
    return long_held ? O2N_STARVE_DECIDE : O2N_STARVE_NONE;
}

uint32_t o2n_starve_decide(O2nStarve *s, const O2nStarveThread *t, uint32_t n)
{
    if (n > s->n) {
        n = s->n;
    }
    s->nhog = s->ncand = s->nvictim = 0;
    s->cores = 0;
    /* The game cores on each console core: those of the threads pinned to
       one game core. */
    uint64_t games[64] = {0};
    for (uint32_t i = 0; i < n; i++) {
        if (t[i].game >= 0 && t[i].game < 64) {
            for (uint64_t m = t[i].mask; m; m &= m - 1) {
                games[__builtin_ctzll(m)] |= 1ull << t[i].game;
            }
        }
    }
    uint64_t shared = 0;
    for (uint32_t c = 0; c < 64; c++) {
        if (games[c] & (games[c] - 1)) {
            shared |= 1ull << c;
        }
    }
    uint32_t hog_at[O2N_STARVE_MAX];
    for (uint32_t i = 0; i < n; i++) {
        if (s->key[i] == t[i].key && s->held[i] >= O2N_STARVE_HOLD_LOOKS &&
            (t[i].mask & shared)) {
            hog_at[s->nhog] = i;
            s->hog[s->nhog++] = t[i].key;
            s->cores |= t[i].mask & shared;
        }
    }
    /* A thread that may be starved there: one that ran almost nothing, may
       run on such a core, and asked for another game core than a thread
       that kept it (any core counts as another). */
    for (uint32_t i = 0; s->nhog && i < n; i++) {
        if (s->key[i] != t[i].key || !s->low[i] || !(t[i].mask & s->cores)) {
            continue;
        }
        bool other = false;
        for (uint32_t j = 0; j < s->nhog && !other; j++) {
            const O2nStarveThread *h = &t[hog_at[j]];
            other = (h->mask & t[i].mask & shared) &&
                    (h->game < 0 || t[i].game < 0 || h->game != t[i].game);
        }
        if (other) {
            s->cand[s->ncand++] = t[i].key;
        }
    }
    if (!s->ncand) {
        /* Nothing to test: look again once a thread could have kept a
           shared core as long again. */
        s->nhog = 0;
        s->wait = O2N_STARVE_HOLD_LOOKS;
        return O2N_STARVE_NONE;
    }
    return O2N_STARVE_TEST;
}

bool o2n_starve_tested(O2nStarve *s, const uint64_t *gain, uint64_t pause)
{
    /* Each that ran an eighth of the pause or more, if together they ran
       half of it: a thread that only woke for a moment then does not count. */
    uint64_t used = 0;
    s->nvictim = 0;
    for (uint32_t i = 0; i < s->ncand; i++) {
        if (gain[i] != UINT64_MAX && gain[i] * 8 >= pause) {
            s->victim[s->nvictim++] = s->cand[i];
            used += gain[i];
        }
    }
    s->ncand = 0;
    if (pause && s->nvictim && used * 2 >= pause) {
        s->on = true;
        s->run = s->idle = 0;
        s->backoff = O2N_STARVE_BACKOFF_LOOKS;
        return true;
    }
    s->nhog = s->nvictim = 0;
    s->wait = s->backoff;
    s->backoff = s->backoff * 2 <= O2N_STARVE_BACKOFF_MAX ? s->backoff * 2 : O2N_STARVE_BACKOFF_MAX;
    return false;
}

uint64_t o2n_starve_pause(const O2nStarve *s, uint64_t base, uint64_t max)
{
    const uint32_t grow = s->run / O2N_STARVE_GROW_AFTER;
    const uint64_t p = grow < 3 ? base << grow : max;
    return p < max ? p : max;
}

uint32_t o2n_starve_paused(O2nStarve *s, uint64_t used, uint64_t pause)
{
    if (!s->on) {
        return O2N_STARVE_NONE;
    }
    if (used * 4 < pause) {
        if (++s->idle >= O2N_STARVE_IDLE_PAUSES) {
            relief_end(s);
            return O2N_STARVE_UNUSED;
        }
        return O2N_STARVE_NONE;
    }
    s->idle = 0;
    s->run++;
    return O2N_STARVE_NONE;
}
