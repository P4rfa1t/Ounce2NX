/* Repeated clears: see o2n/clearskip.h. */
#include "o2n/clearskip.h"

#include <string.h>

void o2n_cs_reset(O2nClearSkip *s)
{
    s->armed = false;
}

void o2n_cs_bind(O2nClearSkip *s, const void *targets, uint32_t size)
{
    if (s->armed &&
        (size != s->targets_size || memcmp(targets, s->targets, size) != 0)) {
        s->armed = false;
    }
}

/* Whether the GPU's scissor is the rectangle these numbers say. */
static bool edges_fit(uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    return (uint64_t)x + w <= O2N_CS_EDGE_MAX && (uint64_t)y + h <= O2N_CS_EDGE_MAX;
}

/* Whether this clear writes only what the armed one wrote. */
static bool repeats(const O2nClearSkip *s, const void *targets, uint32_t targets_size,
                    const void *values, uint32_t values_size, uint32_t x, uint32_t y, uint32_t w,
                    uint32_t h)
{
    uint64_t x0 = x, y0 = y, x1 = (uint64_t)x + w, y1 = (uint64_t)y + h;
    return s->armed && targets_size == s->targets_size && values_size == s->values_size &&
           memcmp(targets, s->targets, targets_size) == 0 &&
           memcmp(values, s->values, values_size) == 0 && x0 >= s->x0 && y0 >= s->y0 &&
           x1 <= s->x1 && y1 <= s->y1 && edges_fit(x, y, w, h);
}

/* Armed with this clear, or with none when its sizes or scissor do not fit. */
static void arm(O2nClearSkip *s, const void *targets, uint32_t targets_size, const void *values,
                uint32_t values_size, uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    s->armed = false;
    if (targets_size > O2N_CS_TARGETS_MAX || values_size > O2N_CS_VALUES_MAX ||
        !edges_fit(x, y, w, h)) {
        return;
    }
    memcpy(s->targets, targets, targets_size);
    memcpy(s->values, values, values_size);
    s->targets_size = targets_size;
    s->values_size = values_size;
    s->x0 = x;
    s->y0 = y;
    s->x1 = (uint64_t)x + w;
    s->y1 = (uint64_t)y + h;
    s->armed = true;
}

bool o2n_cs_clear(O2nClearSkip *s, const void *targets, uint32_t targets_size,
                  const void *values, uint32_t values_size, bool have_scissor, uint32_t x,
                  uint32_t y, uint32_t w, uint32_t h)
{
    if (!have_scissor) {
        s->armed = false;
        return false;
    }
    if (repeats(s, targets, targets_size, values, values_size, x, y, w, h)) {
        return true;
    }
    arm(s, targets, targets_size, values, values_size, x, y, w, h);
    return false;
}

void o2n_ck_reset(O2nClearKeep *k)
{
    for (uint32_t i = 0; i < O2N_CK_MAX; i++) {
        k->e[i].tex = 0;
    }
    k->n = k->next = 0;
}

static O2nClearKept *kept(O2nClearKeep *k, uint32_t tex)
{
    for (uint32_t i = 0; i < O2N_CK_MAX && k->n && tex; i++) {
        if (k->e[i].tex == tex) {
            return &k->e[i];
        }
    }
    return NULL;
}

void o2n_ck_wrote(O2nClearKeep *k, uint32_t tex)
{
    O2nClearKept *e = kept(k, tex);
    if (e) {
        e->tex = 0;
        k->n--;
    }
}

void o2n_ck_pool(O2nClearKeep *k, uint32_t pool)
{
    for (uint32_t i = 0; i < O2N_CK_MAX && k->n; i++) {
        if (k->e[i].tex && k->e[i].pool == pool) {
            k->e[i].tex = 0;
            k->n--;
        }
    }
}

bool o2n_ck_covers(const O2nClearKeep *k, uint32_t tex, const void *view, uint32_t view_size,
                   const void *values, uint32_t values_size, uint32_t x, uint32_t y, uint32_t w,
                   uint32_t h)
{
    for (uint32_t i = 0; i < O2N_CK_MAX && k->n && tex; i++) {
        if (k->e[i].tex == tex) {
            return repeats(&k->e[i].c, view, view_size, values, values_size, x, y, w, h);
        }
    }
    return false;
}

void o2n_ck_sent(O2nClearKeep *k, uint32_t tex, uint32_t pool, const void *view,
                 uint32_t view_size, const void *values, uint32_t values_size, uint32_t x,
                 uint32_t y, uint32_t w, uint32_t h)
{
    if (!tex) {
        return;
    }
    O2nClearKept *e = kept(k, tex);
    for (uint32_t i = 0; i < O2N_CK_MAX && !e; i++) {
        e = k->e[i].tex ? NULL : &k->e[i];
    }
    if (!e) {
        e = &k->e[k->next];
        k->next = (k->next + 1u) % O2N_CK_MAX;
    }
    k->n += e->tex == 0;
    e->tex = tex;
    e->pool = pool;
    arm(&e->c, view, view_size, values, values_size, x, y, w, h);
    if (!e->c.armed) {
        e->tex = 0;
        k->n--;
    }
}
