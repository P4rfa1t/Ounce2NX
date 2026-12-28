#include "o2n/movie_core.h"

#include <string.h>

void o2n_mv_init(O2nMvCore *c, uint32_t in_cap, int nout)
{
    memset(c, 0, sizeof(*c));
    c->in_cap = in_cap;
    c->nout = nout > 0 && nout <= O2N_MV_NOUT ? nout : O2N_MV_NOUT;
    c->decode_mask = (1u << c->nout) - 1;
    for (int i = 0; i < O2N_MV_NIN; i++) {
        c->infree[i] = i;
    }
    c->ninfree = O2N_MV_NIN;
}

void o2n_mv_start(O2nMvCore *c)
{
    c->started = true;
}

static void remove_at(int32_t *a, int32_t *n, int32_t k)
{
    memmove(a + k, a + k + 1, (size_t)(*n - k - 1) * sizeof(*a));
    (*n)--;
}

uint32_t o2n_mv_acquire_input(O2nMvCore *c, uint64_t now, int32_t *idx, int32_t *left,
                              uint64_t *wake)
{
    *idx = -1;
    *left = 0;
    *wake = 0;
    /* None after Stop, and none after an end-of-stream packet until Flush
       or Stop (ACodec keeps the input buffers once its input port saw it). */
    if (!c->started || c->in_eos) {
        return O2N_MV_NO_INPUT;
    }
    for (int32_t j = 0; j < c->ninfree; j++) {
        int32_t x = c->infree[j];
        if (!c->instale[x] || now - c->instale[x] >= O2N_MV_STALE_NS) {
            remove_at(c->infree, &c->ninfree, j);
            c->inown[x] = true;
            c->instale[x] = 0;
            *idx = x;
            *left = c->ninfree;
            return 0;
        }
    }
    /* Only withheld inputs are free: announce input when the first of them
       comes back. */
    uint64_t w = 0;
    for (int32_t j = 0; j < c->ninfree; j++) {
        uint64_t t = c->instale[c->infree[j]] + O2N_MV_STALE_NS;
        if (!w || t < w) {
            w = t;
        }
    }
    *wake = w;
    return O2N_MV_NO_INPUT;
}

uint32_t o2n_mv_send(O2nMvCore *c, int32_t i, int32_t off, int32_t size, int64_t pts,
                     uint32_t flags, uint32_t *what)
{
    *what = 0;
    if (i < 0 || i >= O2N_MV_NIN || off < 0 || size < 0 ||
        (uint64_t)(uint32_t)off + (uint32_t)size > c->in_cap) {
        return O2N_MV_BAD_ARG;
    }
    for (int32_t k = 0; k < c->npend; k++) {
        if (c->pend[k].in == i) {
            return O2N_MV_BAD_ARG; /* sent twice */
        }
    }
    /* After end of stream: inputs the client held may still arrive; each is
       taken back once, without a decode or a signal. */
    if (c->in_eos) {
        if (!c->inown[i] && !c->instale[i]) {
            return O2N_MV_BAD_ARG;
        }
        if (c->inown[i]) {
            c->infree[c->ninfree++] = i; /* a stale one went back at the flush */
        }
        c->inown[i] = false;
        c->instale[i] = 0;
        return 0;
    }
    if (c->npend == O2N_MV_NIN) {
        return O2N_MV_BAD_ARG;
    }
    /* An index acquired before a flush and sent after it: the flush put it
       back in the free list, so it is claimed from there. */
    for (int32_t k = 0; k < c->ninfree; k++) {
        if (c->infree[k] == i) {
            remove_at(c->infree, &c->ninfree, k);
            break;
        }
    }
    c->inown[i] = false;
    c->instale[i] = 0;
    O2nMvPacket *p = &c->pend[c->npend++];
    p->in = i;
    p->off = off;
    p->size = size;
    p->pts = pts;
    p->flags = flags;
    if (flags & O2N_MV_FLAG_EOS) {
        c->in_eos = true;
    }
    *what = O2N_MV_SENT_QUEUED;
    return 0;
}

bool o2n_mv_take(O2nMvCore *c, O2nMvPacket *pk, int32_t *slot)
{
    if (!c->npend) {
        return false;
    }
    int32_t s = -1;
    for (int32_t k = 0; k < c->nout && s < 0; k++) {
        if ((c->decode_mask & (1u << k)) && !c->out[k].used) {
            s = k;
        }
    }
    if (s < 0) {
        return false;
    }
    *pk = c->pend[0];
    memmove(c->pend, c->pend + 1, (size_t)(c->npend - 1) * sizeof(c->pend[0]));
    c->npend--;
    c->out[s].used = 1;
    /* An end-of-stream packet with time -1, or as long as the whole input
       buffer, carries no data. */
    if ((pk->flags & O2N_MV_FLAG_EOS) && (pk->pts < 0 || (uint32_t)pk->size >= c->in_cap)) {
        pk->size = 0;
    }
    *slot = s;
    return true;
}

bool o2n_mv_reuse_output(O2nMvCore *c, const uint32_t *cap, uint32_t need,
                         int32_t *slot)
{
    uint32_t mask = 0;
    int32_t donor = -1;
    for (int32_t k = 0; k < c->nout; k++) {
        if (cap[k] >= need) {
            mask |= 1u << k;
            if (k == *slot || (!c->out[k].used && donor < 0)) {
                donor = k;
            }
        }
    }
    if (mask && (mask & (mask - 1))) {
        c->decode_mask = mask;
    } else if (mask) {
        /* A texture client can retain its last picture until the next one.
           Keep an unbacked slot available so the worker can retry growth. */
        c->decode_mask = (1u << c->nout) - 1;
    }
    if (donor < 0) {
        return false;
    }
    if (donor != *slot) {
        c->out[*slot].used = 0;
        c->out[donor].used = 1;
        *slot = donor;
    }
    return true;
}

uint32_t o2n_mv_done(O2nMvCore *c, const O2nMvPacket *pk, int32_t slot, bool got)
{
    uint32_t ev = 0;
    if (pk->in >= 0 && pk->in < O2N_MV_NIN && c->ninfree < O2N_MV_NIN) {
        c->infree[c->ninfree++] = pk->in;
    }
    bool eos = (pk->flags & O2N_MV_FLAG_EOS) != 0;
    O2nMvOut *o = &c->out[slot];
    /* An end-of-stream packet without a picture still gives an output, to
       carry the flag back. */
    if (got || eos) {
        o->pic = got;
        o->pts = pk->pts;
        o->flags = pk->flags;
        o->cli = 0;
        o->rnd = 0;
        c->outq[c->noutq++] = slot;
        if (!c->out_signaled) {
            c->out_signaled = true;
            ev |= 1u << O2N_MV_EV_OUTPUT;
        }
    } else {
        o->used = 0;
    }
    if (!c->in_eos) {
        ev |= 1u << O2N_MV_EV_INPUT; /* none after an end-of-stream packet */
    }
    return ev;
}

uint32_t o2n_mv_acquire_output(O2nMvCore *c, int32_t *idx, int64_t *pts, uint32_t *flags,
                               int32_t *left, bool *next)
{
    *idx = -1;
    *left = 0;
    *next = false;
    if (!c->noutq || !c->started) {
        return O2N_MV_NO_OUTPUT;
    }
    int32_t s = c->outq[0];
    remove_at(c->outq, &c->noutq, 0);
    *idx = s;
    *pts = c->out[s].pts;
    *flags = c->out[s].flags;
    *left = c->noutq;
    c->out[s].cli = 1;
    if (++c->held > c->held_max) {
        c->held_max = c->held;
    }
    /* This acquisition consumed the notification in flight: announce the
       next picture now, so a client that pre-decodes every slot gets one
       event per picture. */
    c->out_signaled = c->noutq > 0;
    *next = c->noutq > 0;
    return 0;
}

static void free_slot(O2nMvCore *c, int32_t k)
{
    if (c->out[k].cli && c->held > 0) {
        c->held--;
    }
    c->out[k].used = 0;
    c->out[k].pic = 0;
    c->out[k].cli = 0;
    c->out[k].rnd = 0;
}

int o2n_mv_rendered(O2nMvCore *c, int32_t i)
{
    int n = 0;
    if (i < 0 || i >= c->nout) {
        return 0;
    }
    /* The SDK returns a texture-mode output inside GetOutputBuffer. A slot
       returned here at once could be decoded into and acquired again
       before the client's own release of the same index arrives; so the
       rendered slot waits, until the client's next GetOutputBuffer, or for
       its release once it has released a rendered slot itself. */
    if (!c->tex_rel) {
        for (int32_t k = 0; k < c->nout; k++) {
            if (k != i && c->out[k].rnd && c->out[k].cli) {
                free_slot(c, k);
                n++;
            }
        }
    }
    if (c->out[i].cli) {
        c->out[i].rnd = 1;
    }
    return n;
}

bool o2n_mv_release(O2nMvCore *c, int32_t i)
{
    if (i < 0 || i >= c->nout || !c->out[i].cli) {
        return false; /* released already, or returned by a flush */
    }
    if (c->out[i].rnd) {
        c->tex_rel = true; /* this client releases what it rendered */
    }
    free_slot(c, i);
    return true;
}

void o2n_mv_reset(O2nMvCore *c, uint64_t now, bool close)
{
    for (int32_t i = 0; i < O2N_MV_NIN; i++) {
        c->infree[i] = i;
        c->instale[i] = c->inown[i] ? (now ? now : 1) : 0;
        c->inown[i] = false;
    }
    c->ninfree = O2N_MV_NIN;
    c->decode_mask = (1u << c->nout) - 1;
    c->noutq = 0;
    c->npend = 0;
    c->in_eos = false;
    c->out_signaled = false;
    c->held = 0;
    /* A flush keeps each slot's last picture: a client may read an output
       it acquired before the flush right after it. */
    for (int32_t k = 0; k < O2N_MV_NOUT; k++) {
        c->out[k].used = 0;
        c->out[k].cli = 0;
        c->out[k].rnd = 0;
        if (close) {
            c->out[k].pic = 0;
        }
    }
}

bool o2n_mv_pending(const O2nMvCore *c)
{
    return c->npend > 0;
}

/* --- deferred events ---------------------------------------------------------- */

bool o2n_mv_defer_add(O2nMvDefer *d, uint32_t dec, int32_t ev, uint64_t due)
{
    if (ev != O2N_MV_EV_OUTPUT) {
        for (int32_t i = 0; i < d->n; i++) {
            if (d->q[i].dec == dec && d->q[i].ev == ev && d->q[i].due <= due) {
                return true; /* already due by then */
            }
        }
    }
    if (d->n >= O2N_MV_DEFER_MAX) {
        return false;
    }
    d->q[d->n].dec = dec;
    d->q[d->n].ev = ev;
    d->q[d->n].due = due;
    d->n++;
    return true;
}

void o2n_mv_defer_drop(O2nMvDefer *d, uint32_t dec)
{
    int32_t n = 0;
    for (int32_t i = 0; i < d->n; i++) {
        if (d->q[i].dec != dec) {
            d->q[n++] = d->q[i];
        }
    }
    d->n = n;
}

bool o2n_mv_defer_next(O2nMvDefer *d, uint64_t now, uint32_t *dec, int32_t *ev,
                       uint64_t *next)
{
    uint64_t nx = 0;
    for (int32_t i = 0; i < d->n; i++) {
        if (d->q[i].due <= now) {
            *dec = d->q[i].dec;
            *ev = d->q[i].ev;
            memmove(d->q + i, d->q + i + 1, (size_t)(d->n - i - 1) * sizeof(d->q[0]));
            d->n--;
            return true;
        }
        if (!nx || d->q[i].due < nx) {
            nx = d->q[i].due;
        }
    }
    *next = nx;
    return false;
}
