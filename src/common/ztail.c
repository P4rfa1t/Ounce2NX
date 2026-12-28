/* Shared pages for the ends of compressed copies. See o2n/ztail.h. */

#include "o2n/ztail.h"

#include "o2n/util.h"

/* A search stops at the best room seen after this many pages. */
#define SEARCH_PAGES 2048u

void o2n_ztail_split(uint32_t bytes, uint32_t *pages, uint32_t *units)
{
    *pages = bytes / O2N_ZTAIL_PAGE;
    *units = (bytes % O2N_ZTAIL_PAGE + O2N_ZTAIL_UNIT - 1) / O2N_ZTAIL_UNIT;
    if (*units == O2N_ZTAIL_PER_PAGE) {
        ++*pages;
        *units = 0;
    }
}

/* The shortest run of free units (0 bits of used) that holds n: its length,
   and its first unit in *first. 0 for none. */
static uint32_t shortest(uint32_t used, uint32_t n, uint32_t *first)
{
    uint32_t best = 0;
    for (uint32_t i = 0; i < O2N_ZTAIL_PER_PAGE;) {
        uint32_t k = i;
        while (k < O2N_ZTAIL_PER_PAGE && !(used >> k & 1)) {
            k++;
        }
        if (k - i >= n && (!best || k - i < best)) {
            best = k - i;
            *first = i;
        }
        i = k + 1;
    }
    return best;
}

void o2n_ztail_init(O2nZtail *t, uint8_t *used, uint64_t *mapped, uint32_t pages)
{
    o2n_memset(t, 0, sizeof(*t));
    t->used = used;
    t->mapped = mapped;
    t->pages = pages;
    o2n_memset(used, 0xff, pages);
    o2n_memset(mapped, 0, pages / 8);
    for (uint32_t n = 1; n < O2N_ZTAIL_PER_PAGE; n++) {
        for (uint32_t m = 0; m < 256; m++) {
            uint32_t first;
            t->fit[n][m] = (uint8_t)shortest(m, n, &first);
        }
    }
}

static uint8_t bits(uint32_t first, uint32_t units)
{
    return (uint8_t)(((1u << units) - 1) << (first % O2N_ZTAIL_PER_PAGE));
}

uint32_t o2n_ztail_take(O2nZtail *t, uint32_t units)
{
    const uint8_t *fit = t->fit[units];
    uint32_t best = O2N_ZTAIL_NONE, len = O2N_ZTAIL_PER_PAGE + 1;
    for (uint32_t n = 0, p = t->at; n < t->top; n++, p++) {
        if (p >= t->top) {
            p = 0;
        }
        uint32_t f = fit[__atomic_load_n(&t->used[p], __ATOMIC_RELAXED)];
        if (f && f < len) {
            best = p;
            len = f;
            if (f == units) {
                break;
            }
        }
        if (n >= SEARCH_PAGES && best != O2N_ZTAIL_NONE) {
            break;
        }
    }
    if (best == O2N_ZTAIL_NONE) {
        return O2N_ZTAIL_NONE;
    }
    /* Only this thread takes room, so what was free still is. Units given
       back since then may have made the run longer. */
    uint32_t first = 0;
    shortest(__atomic_load_n(&t->used[best], __ATOMIC_ACQUIRE), units, &first);
    __atomic_fetch_or(&t->used[best], bits(first, units), __ATOMIC_ACQ_REL);
    t->at = best;
    return best * O2N_ZTAIL_PER_PAGE + first;
}

uint32_t o2n_ztail_unmapped(const O2nZtail *t)
{
    for (uint32_t w = 0; w < t->pages / 64; w++) {
        if (~t->mapped[w]) {
            return w * 64 + (uint32_t)__builtin_ctzll(~t->mapped[w]);
        }
    }
    return O2N_ZTAIL_NONE;
}

uint32_t o2n_ztail_open(O2nZtail *t, uint32_t page, uint32_t units)
{
    t->mapped[page / 64] |= 1ull << (page % 64);
    t->nmapped++;
    if (t->top <= page) {
        t->top = page + 1;
    }
    __atomic_store_n(&t->used[page], bits(0, units), __ATOMIC_RELEASE);
    return page * O2N_ZTAIL_PER_PAGE;
}

void o2n_ztail_give(O2nZtail *t, uint32_t first, uint32_t units)
{
    __atomic_fetch_and(&t->used[first / O2N_ZTAIL_PER_PAGE], (uint8_t)~bits(first, units),
                       __ATOMIC_ACQ_REL);
}

uint32_t o2n_ztail_idle(O2nZtail *t, uint32_t *from)
{
    uint32_t p = *from;
    while (p < t->top && __atomic_load_n(&t->used[p], __ATOMIC_ACQUIRE)) {
        p++;
    }
    if (p >= t->top) {
        while (t->top && !(t->mapped[(t->top - 1) / 64] >> ((t->top - 1) % 64) & 1)) {
            t->top--;
        }
        return O2N_ZTAIL_NONE;
    }
    *from = p + 1;
    __atomic_store_n(&t->used[p], 0xff, __ATOMIC_RELAXED);
    t->mapped[p / 64] &= ~(1ull << (p % 64));
    t->nmapped--;
    return p;
}

bool o2n_zcopy_view(O2nZcopy *v, const uint8_t *store, uint32_t limit, uint32_t rec)
{
    bool shared = o2n_ztail_record(rec);
    v->opened = (rec >> 28) == 2;
    v->first = v->opened ? ((rec & ~O2N_ZTAIL_NEW) >> 14) * O2N_ZTAIL_PER_PAGE
                         : shared ? (rec & ~O2N_ZTAIL_REUSE) >> 14 : 0;
    v->head = shared ? rec & 0x3fffu : rec;
    uint32_t page = v->first / O2N_ZTAIL_PER_PAGE;
    if (!rec || v->head > limit || (shared && (limit > O2N_ZTAIL_MAX_PAGES || page >= limit))) {
        return false;
    }
    const uint8_t *b = store + (v->head ? (v->head - 1) * O2N_ZTAIL_PAGE : v->first * O2N_ZTAIL_UNIT);
    v->bytes = 2u + b[0] + ((uint32_t)b[1] << 8);
    if (v->bytes <= 2) {
        return false;
    }
    if (!shared) {
        v->pages = (v->bytes + O2N_ZTAIL_PAGE - 1) / O2N_ZTAIL_PAGE;
        v->units = 0;
    } else {
        o2n_ztail_split(v->bytes, &v->pages, &v->units);
        if (!v->units || v->first % O2N_ZTAIL_PER_PAGE + v->units > O2N_ZTAIL_PER_PAGE ||
            !!v->head != !!v->pages || (v->head && page - (v->head - 1) < v->pages)) {
            return false;
        }
    }
    return !v->head || v->pages <= limit - v->head + 1;
}

void o2n_zcopy_read(const O2nZcopy *v, const uint8_t *store, uint8_t *dst)
{
    uint32_t prefix = v->units ? v->pages * O2N_ZTAIL_PAGE : v->bytes;
    if (prefix) {
        o2n_memcpy(dst, store + (v->head - 1) * O2N_ZTAIL_PAGE, prefix);
    }
    if (v->units) {
        o2n_memcpy(dst + prefix, store + v->first * O2N_ZTAIL_UNIT, v->bytes - prefix);
    }
}

void o2n_zcopy_write(const O2nZcopy *v, uint8_t *store, const uint8_t *src)
{
    uint32_t prefix = v->units ? v->pages * O2N_ZTAIL_PAGE : v->bytes;
    if (prefix) {
        o2n_memcpy(store + (v->head - 1) * O2N_ZTAIL_PAGE, src, prefix);
    }
    if (v->units) {
        o2n_memcpy(store + v->first * O2N_ZTAIL_UNIT, src + prefix, v->bytes - prefix);
    }
}
