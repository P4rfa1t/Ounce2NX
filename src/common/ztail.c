/* Shared pages for the ends of compressed copies. See o2n/ztail.h. */

#include "o2n/ztail.h"

#include <string.h>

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
    memset(t, 0, sizeof(*t));
    t->used = used;
    t->mapped = mapped;
    t->pages = pages;
    memset(used, 0xff, pages);
    memset(mapped, 0, pages / 8);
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
