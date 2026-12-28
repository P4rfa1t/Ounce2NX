#include "o2n/mem_ledger.h"

_Static_assert(sizeof(O2nLedgerSpan) <= 48, "ledger entry budget");
_Static_assert(sizeof(O2nLedgerStream) <= 96 * 1024, "ledger stream budget");

O2nLedgerQuery o2n_ledger_query(uint64_t total, uint64_t used, uint32_t rc)
{
    bool valid = !rc && total && used <= total;
    return (O2nLedgerQuery){total, used, valid ? total - used : UINT64_MAX, rc, valid};
}

static bool same(O2nLedgerRoot a, O2nLedgerRoot b)
{
    return a.boot == b.boot && a.source == b.source && a.serial == b.serial;
}

static bool fits(uint64_t offset, uint64_t bytes, uint64_t size)
{
    return bytes && offset < size && bytes <= size - offset;
}

static bool lost(O2nLedgerBatch *b)
{
    b->incomplete = true;
    return false;
}

bool o2n_ledger_append(O2nLedgerBatch *b, O2nLedgerSpan s)
{
    if (b->count >= O2N_LEDGER_CAP) {
        if (b->dropped != UINT32_MAX) {
            b->dropped++;
        }
        return lost(b);
    }
    if (!s.root.boot || !s.root.source || !s.root.serial || !fits(s.offset, s.bytes, UINT64_MAX)) {
        return lost(b);
    }
    b->spans[b->count++] = s;
    return true;
}

O2nLedgerBatch *o2n_ledger_flip(O2nLedgerStream *s)
{
    O2nLedgerBatch *out = &s->bank[s->active];
    s->active ^= 1;
    O2nLedgerBatch *next = &s->bank[s->active];
    next->count = next->dropped = 0;
    next->incomplete = false;
    return out;
}

static bool intersect(O2nLedgerBatch *b, const O2nLedgerBacking *r, uint64_t lo, uint64_t hi)
{
    if (!r->size || (r->count && !r->resident)) {
        return lost(b);
    }
    for (size_t i = 0; i < r->count; i++) {
        O2nLedgerSpan s = r->resident[i];
        if (!same(s.root, r->root) || !fits(s.offset, s.bytes, r->size)) {
            return lost(b);
        }
        uint64_t a = s.offset > lo ? s.offset : lo;
        uint64_t z = s.offset + s.bytes;
        if (hi < z) {
            z = hi;
        }
        if (a < z && !o2n_ledger_append(b, (O2nLedgerSpan){r->root, a, z - a})) {
            return false;
        }
    }
    return true;
}

bool o2n_ledger_backing(O2nLedgerBatch *b, const O2nLedgerBacking *r)
{
    return intersect(b, r, 0, r->size);
}

bool o2n_ledger_use(O2nLedgerBatch *b, const O2nLedgerBacking *roots, size_t nr,
                    const O2nLedgerMapping *maps, size_t nm, O2nLedgerUse u)
{
    uint32_t prior = b->count;
    if (!u.serial || !fits(u.start, u.bytes, UINT64_MAX)) {
        return lost(b);
    }
    uint64_t end = u.start + u.bytes;
    for (uint64_t at = u.start; at < end;) {
        const O2nLedgerMapping *m = NULL;
        uint64_t next = end;
        for (size_t i = 0; i < nm; i++) {
            const O2nLedgerMapping *v = &maps[i];
            if (v->slot != u.slot || v->serial != u.serial || v->revision != u.revision ||
                v->kind != u.kind) {
                continue;
            }
            if (!fits(v->start, v->bytes, UINT64_MAX)) {
                goto unknown;
            }
            if (v->start > at) {
                if (v->start < next) {
                    next = v->start;
                }
            } else if (at < v->start + v->bytes) {
                if (m) {
                    goto unknown;
                }
                m = v;
                if (v->start + v->bytes < next) {
                    next = v->start + v->bytes;
                }
            }
        }
        if (!m || m->pending || !m->resolved || !m->backing_serial ||
            m->backing_serial != m->current_serial) {
            goto unknown;
        }
        const O2nLedgerBacking *r = NULL;
        for (size_t i = 0; i < nr; i++) {
            if (same(roots[i].root, m->root)) {
                if (r) {
                    goto unknown;
                }
                r = &roots[i];
            }
        }
        if (!r || !fits(m->offset, m->bytes, r->size)) {
            goto unknown;
        }
        uint64_t lo = m->offset + (at - m->start);
        if (!intersect(b, r, lo, lo + (next - at))) {
            goto unknown;
        }
        at = next;
    }
    return true;
unknown:
    b->count = prior;
    return lost(b);
}

static bool before(O2nLedgerSpan a, O2nLedgerSpan b)
{
    if (a.root.boot != b.root.boot) {
        return a.root.boot < b.root.boot;
    }
    if (a.root.source != b.root.source) {
        return a.root.source < b.root.source;
    }
    if (a.root.serial != b.root.serial) {
        return a.root.serial < b.root.serial;
    }
    return a.offset < b.offset;
}

O2nLedgerResult o2n_ledger_reconcile(O2nLedgerBatch *b, O2nLedgerQuery q)
{
    /* Typical runtime snapshots have fewer than ten, already ordered roots. */
    for (uint32_t i = 1; i < b->count; i++) {
        O2nLedgerSpan s = b->spans[i];
        uint32_t j = i;
        while (j && before(s, b->spans[j - 1])) {
            b->spans[j] = b->spans[j - 1];
            j--;
        }
        b->spans[j] = s;
    }
    uint32_t n = 0;
    for (uint32_t i = 0; i < b->count; i++) {
        O2nLedgerSpan s = b->spans[i];
        if (n && same(b->spans[n - 1].root, s.root)) {
            O2nLedgerSpan *p = &b->spans[n - 1];
            if (s.offset <= p->offset + p->bytes) {
                uint64_t bytes = s.offset + s.bytes - p->offset;
                if (bytes > p->bytes) {
                    p->bytes = bytes;
                }
                continue;
            }
        }
        b->spans[n++] = s;
    }
    b->count = n;
    uint64_t sum = 0;
    for (uint32_t i = 0; i < n; i++) {
        if (b->spans[i].bytes > INT64_MAX - sum) {
            b->incomplete = true;
            return (O2nLedgerResult){.incomplete = true};
        }
        sum += b->spans[i].bytes;
    }
    bool valid = q.valid && q.used <= INT64_MAX;
    return (O2nLedgerResult){sum, valid ? (int64_t)q.used - (int64_t)sum : 0,
                             valid, b->incomplete || !valid};
}
