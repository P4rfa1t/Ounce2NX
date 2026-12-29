/* Address spans for lookups from any thread, one writer (o2n/spanset.h). */

#include "o2n/spanset.h"

#include <stdlib.h>

#define LD(p) __atomic_load_n((p), __ATOMIC_RELAXED)
#define ST(p, v) __atomic_store_n((p), (v), __ATOMIC_RELAXED)

static void w_begin(O2nSpanSet *s)
{
    ST(&s->seq, LD(&s->seq) + 1);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    ST(&s->hint, 0);
}

static void w_end(O2nSpanSet *s)
{
    __atomic_store_n(&s->seq, LD(&s->seq) + 1, __ATOMIC_RELEASE);
}

static void put(O2nSpan *d, const O2nSpan *v)
{
    ST(&d->lo, v->lo);
    ST(&d->hi, v->hi);
    ST(&d->tag, v->tag);
    ST(&d->aux, v->aux);
}

/* Written whole before the set points at it, never changed after: a reader
   gets the room and the spans from one pointer. */
struct O2nSpanBig {
    uint64_t cap;
    O2nSpan e[];
};

/* The spans and their room, as a reader or the writer sees them now. */
static O2nSpan *spans(const O2nSpanSet *s, uint32_t *cap)
{
    struct O2nSpanBig *b = __atomic_load_n(&s->big, __ATOMIC_ACQUIRE);
    if (!b) {
        *cap = O2N_SPANSET_CAP;
        return (O2nSpan *)s->e0;
    }
    *cap = (uint32_t)b->cap;
    return b->e;
}

uint32_t o2n_spanset_cap(const O2nSpanSet *s)
{
    uint32_t cap;
    (void)spans(s, &cap);
    return cap;
}

/* The first span whose lo is above a, from 0 to n. */
static uint32_t upper(const O2nSpan *e, uint32_t n, uint64_t a)
{
    uint32_t lo = 0, hi = n;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (LD(&e[mid].lo) <= a) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return lo;
}

/* The writer: the spans into an array twice as large. The old array stays
   allocated (a reader may be in it; e0 is the set's own). False at
   O2N_SPANSET_MAX or when malloc fails. */
static bool grow(O2nSpanSet *s)
{
    uint32_t cap;
    O2nSpan *old = spans(s, &cap);
    if (cap >= O2N_SPANSET_MAX) {
        return false;
    }
    uint32_t ncap = cap * 2 > O2N_SPANSET_MAX ? O2N_SPANSET_MAX : cap * 2;
    struct O2nSpanBig *b = malloc(sizeof(*b) + (size_t)ncap * sizeof(O2nSpan));
    if (!b) {
        return false;
    }
    b->cap = ncap;
    uint32_t n = s->n;
    for (uint32_t i = 0; i < n; i++) {
        b->e[i] = old[i];
    }
    w_begin(s);
    __atomic_store_n(&s->big, b, __ATOMIC_RELEASE);
    s->grown++;
    w_end(s);
    return true;
}

bool o2n_spanset_add(O2nSpanSet *s, uint64_t lo, uint64_t hi, uint32_t tag, uint32_t aux)
{
    if (!s) {
        return false;
    }
    if (hi <= lo) {
        return true;
    }
    uint32_t cap;
    O2nSpan *e = spans(s, &cap);
    uint32_t n = s->n;
    if (n > cap) {
        return false;
    }
    uint32_t at = n && lo < e[n - 1].hi ? upper(e, n, lo) : n;
    bool overlap = (at > 0 && e[at - 1].hi > lo) || (at < n && e[at].lo < hi);
    if (!overlap && n >= cap && grow(s)) {
        e = spans(s, &cap);
    }
    if (overlap || n >= cap) {
        __atomic_store_n(&s->lost, 1, __ATOMIC_RELEASE);
        return false;
    }
    O2nSpan v = {lo, hi, tag, aux};
    w_begin(s);
    for (uint32_t i = n; i > at; i--) {
        put(&e[i], &e[i - 1]);
    }
    put(&e[at], &v);
    ST(&s->n, n + 1);
    if (n + 1 > s->peak) {
        ST(&s->peak, n + 1);
    }
    w_end(s);
    return true;
}

uint32_t o2n_spanset_drop(O2nSpanSet *s, uint32_t tag)
{
    if (!s) {
        return 0;
    }
    uint32_t cap;
    O2nSpan *e = spans(s, &cap);
    uint32_t n = s->n, out = 0;
    if (n > cap) {
        return 0;
    }
    while (out < n && e[out].tag != tag) {
        out++;
    }
    if (out == n) {
        return 0;
    }
    w_begin(s);
    for (uint32_t i = out + 1; i < n; i++) {
        if (e[i].tag != tag) {
            put(&e[out++], &e[i]);
        }
    }
    ST(&s->n, out);
    w_end(s);
    return n - out;
}

bool o2n_spanset_remove(O2nSpanSet *s, uint64_t lo, uint32_t tag)
{
    if (!s) {
        return false;
    }
    uint32_t cap;
    O2nSpan *e = spans(s, &cap);
    if (s->n > cap) {
        return false;
    }
    uint32_t at = upper(e, s->n, lo);
    if (!at || e[at - 1].lo != lo || e[at - 1].tag != tag) {
        return false;
    }
    w_begin(s);
    for (uint32_t i = at; i < s->n; i++) {
        put(&e[i - 1], &e[i]);
    }
    ST(&s->n, s->n - 1);
    w_end(s);
    return true;
}

void o2n_spanset_clear(O2nSpanSet *s)
{
    if (s) {
        w_begin(s);
        ST(&s->n, 0);
        ST(&s->lost, 0);
        w_end(s);
    }
}

int o2n_spanset_find_span(O2nSpanSet *s, uint64_t a, O2nSpan *out)
{
    if (!s || !out) {
        return -1;
    }
    for (int t = 0; t < 8; t++) {
        uint32_t q = __atomic_load_n(&s->seq, __ATOMIC_ACQUIRE);
        if (q & 1) {
            continue;
        }
        if (LD(&s->lost)) {
            return -1;
        }
        uint32_t cap;
        const O2nSpan *e = spans(s, &cap);
        uint32_t n = LD(&s->n);
        if (n > cap) {
            continue;
        }
        uint32_t hint = LD(&s->hint);
        uint32_t i = hint;
        if (!i || i > n || a < LD(&e[i - 1].lo) || a >= LD(&e[i - 1].hi)) {
            i = upper(e, n, a);
        }
        bool in = i > 0 && a < LD(&e[i - 1].hi);
        O2nSpan v = {0, 0, 0, 0};
        if (in) {
            v.lo = LD(&e[i - 1].lo);
            v.hi = LD(&e[i - 1].hi);
            v.tag = LD(&e[i - 1].tag);
            v.aux = LD(&e[i - 1].aux);
        }
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (LD(&s->seq) == q) {
            *out = v;
            /* A racing writer may move this index. The next reader always
               checks the actual span and sequence before accepting it. */
            if (in && i != hint) {
                ST(&s->hint, i);
            }
            return in ? 1 : 0;
        }
    }
    return -1;
}

int o2n_spanset_find(O2nSpanSet *s, uint64_t a, uint32_t *tag)
{
    if (!tag) {
        return -1;
    }
    O2nSpan v;
    int r = o2n_spanset_find_span(s, a, &v);
    if (r >= 0) {
        *tag = v.tag;
    }
    return r;
}
