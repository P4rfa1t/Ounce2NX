/* The frame bench's request and results: see o2n/framebench.h. */
#include "o2n/framebench.h"

#include <stdio.h>
#include <string.h>

#include "o2n/passtime.h"

typedef struct {
    const char *p, *end;
} Span;

static bool is_space(char c)
{
    return c == ' ' || c == '\t' || c == '\r';
}

/* The next word of s (up to a space), empty at the end. */
static Span word(Span *s)
{
    while (s->p < s->end && is_space(*s->p)) {
        s->p++;
    }
    Span w = {s->p, s->p};
    while (w.end < s->end && !is_space(*w.end)) {
        w.end++;
    }
    s->p = w.end;
    return w;
}

/* The part of s up to sep, which is taken off with it. */
static Span part(Span *s, char sep)
{
    Span w = {s->p, s->p};
    while (w.end < s->end && *w.end != sep) {
        w.end++;
    }
    s->p = w.end < s->end ? w.end + 1 : s->end;
    return w;
}

static bool is(Span w, const char *text)
{
    size_t n = strlen(text);
    return (size_t)(w.end - w.p) == n && memcmp(w.p, text, n) == 0;
}

/* w starts with text: the rest of it goes to *rest. */
static bool starts(Span w, const char *text, Span *rest)
{
    size_t n = strlen(text);
    if ((size_t)(w.end - w.p) < n || memcmp(w.p, text, n) != 0) {
        return false;
    }
    *rest = (Span){w.p + n, w.end};
    return true;
}

/* All of w as a number of base 10 or 16, at most max. */
static bool number(Span w, uint32_t base, uint64_t max, uint64_t *out)
{
    uint64_t v = 0;
    if (w.p == w.end || w.end - w.p > 16) {
        return false;
    }
    for (const char *c = w.p; c < w.end; c++) {
        uint32_t d = *c >= '0' && *c <= '9'                 ? (uint32_t)(*c - '0')
                     : base == 16 && *c >= 'a' && *c <= 'f' ? (uint32_t)(*c - 'a') + 10u
                     : base == 16 && *c >= 'A' && *c <= 'F' ? (uint32_t)(*c - 'A') + 10u
                                                            : 99u;
        if (d >= base) {
            return false;
        }
        v = v * base + d;
    }
    *out = v;
    return v <= max;
}

static bool number32(Span w, uint32_t base, uint64_t min, uint64_t max, uint32_t *out)
{
    uint64_t v = 0;
    if (!number(w, base, max, &v) || v < min) {
        return false;
    }
    *out = (uint32_t)v;
    return true;
}

static bool keys(Span s, uint64_t *key, uint8_t *n)
{
    while (s.p < s.end) {
        Span k = part(&s, ',');
        if (*n == O2N_FB_KEYS || k.end - k.p != 16 || !number(k, 16, UINT64_MAX, &key[*n])) {
            return false;
        }
        (*n)++;
    }
    return *n != 0;
}

/* One kind of records: a word, or ubo, tex with a stage and a slot. */
static bool drop(Span s, O2nFbVariant *v)
{
    static const struct {
        const char *name;
        uint32_t bit;
    } k_word[] = {{"barrier", O2N_FB_DROP_BARRIER},
                  {"clear", O2N_FB_DROP_CLEAR},
                  {"vbuf", O2N_FB_DROP_VBUF},
                  {"vattr", O2N_FB_DROP_VATTR},
                  {"state", O2N_FB_DROP_STATE}};
    for (uint32_t i = 0; i < sizeof(k_word) / sizeof(k_word[0]); i++) {
        if (is(s, k_word[i].name)) {
            v->drop |= k_word[i].bit;
            return true;
        }
    }
    const Span kind = part(&s, '.'), stage = part(&s, '.');
    uint32_t *slots = is(kind, "ubo") ? v->ubo : is(kind, "tex") ? v->tex : NULL;
    uint32_t mask = UINT32_MAX;
    if (s.p < s.end) {
        uint32_t slot = 0;
        if (!number32(s, 10, 0, 31, &slot)) {
            return false;
        }
        mask = 1u << slot;
    }
    static const char *const k_stage[O2N_FB_STAGES] = {"v", "f", "g"};
    bool any = false;
    for (uint32_t i = 0; slots && i < O2N_FB_STAGES; i++) {
        if (stage.p == stage.end || is(stage, k_stage[i])) {
            slots[i] |= mask;
            any = true;
        }
    }
    return any;
}

static bool reg(Span s, O2nFbVariant *v)
{
    if (v->nreg == O2N_FB_REGS) {
        return false;
    }
    O2nFbReg *r = &v->reg[v->nreg];
    Span at = s;
    s = part(&at, '@');
    r->at = is(at, "draw") ? O2N_FB_AT_DRAW : is(at, "start") ? O2N_FB_AT_START : O2N_FB_AT_STATE;
    if (at.p < at.end && r->at == O2N_FB_AT_STATE) {
        return false;
    }
    const Span no = part(&s, ':'), value = part(&s, ':');
    /* From 0xE00 on a method starts a macro. */
    if (!number32(no, 16, 0, 0xDFF, &r->reg) || !number32(value, 16, 0, UINT32_MAX, &r->value) ||
        !number32(s, 16, 0, UINT32_MAX, &r->back)) {
        return false;
    }
    v->nreg++;
    return true;
}

static bool item(Span w, O2nFbVariant *v)
{
    Span a;
    uint32_t n = 0;
    if (starts(w, "in=", &a)) {
        bool ok = number32(a, 10, 1, O2N_FB_PASSES, &n);
        v->in = (uint8_t)n;
        return ok;
    }
    if (starts(w, "drop=", &a)) {
        bool ok = a.p < a.end;
        while (ok && a.p < a.end) {
            ok = drop(part(&a, ','), v);
        }
        return ok;
    }
    if (starts(w, "skip=", &a)) {
        return keys(a, v->skip, &v->nskip);
    }
    if (starts(w, "only=", &a)) {
        return keys(a, v->only, &v->nonly);
    }
    if (starts(w, "compute=", &a)) {
        return keys(a, v->compute, &v->ncompute);
    }
    if (starts(w, "upto=", &a)) {
        return number32(a, 10, 1, UINT32_MAX, &v->upto);
    }
    if (starts(w, "alt=", &a)) {
        bool ok = number32(a, 10, 0, 8, &n);
        v->alt = (uint8_t)(n + 1u);
        return ok;
    }
    if (starts(w, "reg=", &a)) {
        return reg(a, v);
    }
    bool *flag = is(w, "draw=none")   ? &v->no_draw
                 : is(w, "ps=const")  ? &v->const_ps
                 : is(w, "scissor=1") ? &v->scissor
                 : is(w, "cache")     ? &v->cache
                 : is(w, "targets=free") ? &v->targets_free
                                      : NULL;
    if (flag) {
        *flag = true;
    }
    return flag != NULL;
}

/* One line; NULL, or what is wrong with it. */
static const char *line(Span s, O2nFbPlan *p, Span *bad)
{
    Span w = word(&s);
    *bad = w;
    if (w.p == w.end) {
        return NULL;
    }
    if (w.end[-1] == ':') {
        if (p->n == O2N_FB_VARIANTS) {
            return "too many variants";
        }
        O2nFbVariant *v = &p->v[p->n];
        size_t n = (size_t)(w.end - w.p) - 1u;
        if (!n || n >= O2N_FB_NAME) {
            return "a variant's name has 1 to 23 letters";
        }
        memcpy(v->name, w.p, n);
        for (w = word(&s); w.p < w.end; w = word(&s)) {
            if (!item(w, v)) {
                *bad = w;
                return "not an item of a variant";
            }
        }
        p->n++;
        return NULL;
    }
    const Span a = word(&s), b = word(&s);
    bool ok = false;
    if (is(w, "on")) {
        ok = p->sticks = is(a, "sticks");
    } else if (is(w, "after")) {
        ok = number32(a, 10, 1, UINT32_MAX, &p->after);
    } else if (is(w, "times")) {
        ok = number32(a, 10, 1, 1000, &p->times);
    } else if (is(w, "repeats")) {
        ok = number32(a, 10, 1, 64, &p->repeats);
    } else if (is(w, "seconds")) {
        ok = number32(a, 10, 1, 12, &p->seconds);
    } else if (is(w, "each") && p->neach < O2N_FB_EACH) {
        ok = number32(a, 10, 1, O2N_FB_VARIANTS, &p->each[p->neach].n) &&
             number32(b, 10, 1, O2N_FB_PASSES, &p->each[p->neach].pass);
        p->neach++;
    }
    return ok ? NULL : "not a line of a request";
}

bool o2n_fb_parse(const char *text, O2nFbPlan *out, char *err, size_t err_size)
{
    memset(out, 0, sizeof(*out));
    out->times = 4;
    out->repeats = 3;
    out->seconds = 8;
    snprintf(out->v[0].name, sizeof(out->v[0].name), "base");
    out->n = 1;
    uint32_t no = 0;
    while (*text) {
        const char *end = strchr(text, '\n');
        end = end ? end : text + strlen(text);
        Span s = {text, end}, bad;
        s = part(&s, '#');
        no++;
        const char *why = line(s, out, &bad);
        if (why) {
            snprintf(err, err_size, "line %u: %s: \"%.*s\"", no, why, (int)(bad.end - bad.p),
                     bad.p);
            return false;
        }
        text = *end ? end + 1 : end;
    }
    if (out->sticks == (out->after != 0)) {
        snprintf(err, err_size, "one of \"on sticks\" and \"after N\" has to be there");
        return false;
    }
    return true;
}

bool o2n_fb_without(O2nFbPlan *p, uint32_t pass, uint64_t vs, uint64_t ps)
{
    if (p->n == O2N_FB_VARIANTS) {
        return false;
    }
    O2nFbVariant *v = &p->v[p->n++];
    memset(v, 0, sizeof(*v));
    snprintf(v->name, sizeof(v->name), "-%08x+%08x", (unsigned)(vs >> 32), (unsigned)(ps >> 32));
    v->in = (uint8_t)pass;
    v->pair_vs = vs;
    v->pair_ps = ps;
    return true;
}

bool o2n_fb_skips(const O2nFbVariant *v, uint64_t vs, uint64_t ps, uint32_t k)
{
    if ((v->upto && k >= v->upto) ||
        ((v->pair_vs || v->pair_ps) && vs == v->pair_vs && ps == v->pair_ps)) {
        return true;
    }
    for (uint32_t i = 0; i < v->nskip; i++) {
        if (v->skip[i] == vs || v->skip[i] == ps) {
            return true;
        }
    }
    for (uint32_t i = 0; i < v->nonly; i++) {
        if (v->only[i] == vs || v->only[i] == ps) {
            return false;
        }
    }
    return v->nonly != 0;
}

bool o2n_fb_computes(const O2nFbVariant *v, uint64_t cs)
{
    for (uint32_t i = 0; i < v->ncompute; i++) {
        if (v->compute[i] == cs) {
            return true;
        }
    }
    return false;
}

void o2n_fb_add(O2nFbResult *r, const O2nFbRun *run)
{
    r->min = !r->n || run->total < r->min ? run->total : r->min;
    r->max = !r->n || run->total > r->max ? run->total : r->max;
    r->n++;
    r->sum += run->total;
    r->cpu += run->cpu;
    for (uint32_t i = 0; i < O2N_FB_PASSES; i++) {
        r->pass[i] += run->pass[i];
    }
    r->draws = run->draws;
    r->verts = run->verts;
    r->pixels = run->pixels;
}

/* GPU ticks in microseconds, for %u.%03u. */
static uint32_t us(uint64_t ticks, uint32_t n)
{
    return n ? (uint32_t)((o2n_gpu_ticks_to_ns(ticks) / n + 500u) / 1000u) : 0;
}

void o2n_fb_line(const O2nFbVariant *v, const O2nFbResult *r, const O2nFbResult *base,
                 uint32_t npass, uint64_t cpu_khz, char *out, size_t size)
{
    const uint32_t t = us(r->sum, r->n), lo = us(r->min, 1), hi = us(r->max, 1);
    const int32_t d = (int32_t)t - (int32_t)us(base->sum, base->n);
    const uint32_t ad = (uint32_t)(d < 0 ? -d : d);
    int n = snprintf(out, size, "%-23s %2u.%03u ms (%u.%03u to %u.%03u) %c%u.%03u |", v->name,
                     t / 1000u, t % 1000u, lo / 1000u, lo % 1000u, hi / 1000u, hi % 1000u,
                     d < 0 ? '-' : '+', ad / 1000u, ad % 1000u);
    for (uint32_t i = 0; i < npass && i < O2N_FB_PASSES && n > 0 && (size_t)n < size; i++) {
        const uint32_t p = us(r->pass[i], r->n);
        n += snprintf(out + n, size - (size_t)n, " %u.%03u", p / 1000u, p % 1000u);
    }
    if (n > 0 && (size_t)n < size) {
        const uint64_t cpu = r->n && cpu_khz ? r->cpu * 10u / r->n / cpu_khz : 0;
        snprintf(out + n, size - (size_t)n,
                 " | %lu draws, %lu vertices, %lu pixels; replay %lu.%lu ms",
                 (unsigned long)r->draws, (unsigned long)r->verts, (unsigned long)r->pixels,
                 (unsigned long)(cpu / 10u), (unsigned long)(cpu % 10u));
    }
}
