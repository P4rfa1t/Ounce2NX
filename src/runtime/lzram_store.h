#pragma once

#include "lzram_review.h"
#include "o2n/ztail.h"

/* Keep the last 256 KiB outside the compressed store for direct restores. */
#define ZRAM_RESERVE_PAGES 64u

typedef struct {
    uint64_t store, *pages, store_pages, quarantined;
    uint32_t npages, cursor;
    O2nZtail tails;
    uint32_t sweep, pending, live, units;
    uint64_t opened, reused, reclaimed, debt;
} O2nLzStore;

static inline bool page_used(const O2nLzStore *s, uint32_t p)
{
    return (__atomic_load_n(&s->pages[p / 64], __ATOMIC_ACQUIRE) >> (p % 64)) & 1;
}

/* n free pages in a row from the cursor on (supervisor only: others only
   free pages). UINT32_MAX if there are none. */
static inline uint32_t store_alloc(O2nLzStore *s, uint32_t n)
{
    const uint32_t top = s->npages - ZRAM_RESERVE_PAGES;
    if (!n || n > top) {
        return UINT32_MAX;
    }
    if (s->cursor >= top) {
        s->cursor = 0;
    }
    for (uint32_t tried = 0, p = s->cursor; tried < top;) {
        if (p + n > top) {
            tried += top - p;
            p = 0;
            continue;
        }
        uint32_t k = 0;
        while (k < n && !page_used(s, p + k)) {
            k++;
        }
        if (k == n) {
            for (k = 0; k < n; k++) {
                __atomic_fetch_or(&s->pages[(p + k) / 64], 1ull << ((p + k) % 64),
                                  __ATOMIC_ACQ_REL);
            }
            s->cursor = p + n;
            return p;
        }
        /* A nearly full store used to probe every occupied page separately.
           Skip the occupied suffix in one acquire load, never across a word. */
        uint32_t at = p + k;
        uint64_t used = __atomic_load_n(&s->pages[at / 64], __ATOMIC_ACQUIRE);
        uint64_t holes = ~used >> (at % 64);
        uint32_t skip = holes ? (uint32_t)__builtin_ctzll(holes) : 64 - at % 64;
        /* A concurrent restore may already have freed the page we saw. */
        tried += k + (skip ? skip : 1);
        p += k + (skip ? skip : 1);
    }
    return UINT32_MAX;
}

static inline void pages_clear(O2nLzStore *s, uint32_t p, uint32_t n)
{
    for (uint32_t k = 0; k < n; k++) {
        __atomic_fetch_and(&s->pages[(p + k) / 64], ~(1ull << ((p + k) % 64)), __ATOMIC_ACQ_REL);
    }
}

static inline bool store_release(O2nLzStore *s, uint32_t p, uint32_t n)
{
    return o2n_store_release(s->pages, &s->store_pages, &s->quarantined, s->store,
                             s->npages - ZRAM_RESERVE_PAGES, p, n);
}

/* One SVC maps the private run and, if necessary, its new final page.
   A reused tail is returned on either failure. No zero-length map or claim. */
static inline uint32_t o2n_lzstore_put(O2nLzStore *s, const uint8_t *src, uint32_t bytes,
                                      bool share, bool *map_failed)
{
    O2nZcopy v = {.bytes = bytes, .first = O2N_ZTAIL_NONE};
    *map_failed = false;
    if (share && s->tails.used) {
        o2n_ztail_split(bytes, &v.pages, &v.units);
        if (v.units) {
            v.first = o2n_ztail_take(&s->tails, v.units);
            v.opened = v.first == O2N_ZTAIL_NONE;
        }
    } else {
        v.pages = (bytes + O2N_ZTAIL_PAGE - 1) / O2N_ZTAIL_PAGE;
    }
    uint32_t n = v.pages + v.opened;
    if (n) {
        uint32_t p = store_alloc(s, n);
        if (p == UINT32_MAX || o2n_commit_svc_map(s->store + (uint64_t)p * O2N_ZTAIL_PAGE,
                                                  (uint64_t)n * O2N_ZTAIL_PAGE)) {
            if (p != UINT32_MAX) {
                pages_clear(s, p, n);
                *map_failed = true;
            }
            if (v.units && !v.opened) {
                o2n_ztail_give(&s->tails, v.first, v.units);
                __atomic_store_n(&s->pending, 1, __ATOMIC_RELEASE);
            }
            return 0;
        }
        __atomic_add_fetch(&s->store_pages, n, __ATOMIC_RELAXED);
        if (v.pages) {
            v.head = p + 1;
        }
        if (v.opened) {
            v.first = o2n_ztail_open(&s->tails, p + v.pages, v.units);
            s->opened++;
        }
    }
    o2n_zcopy_write(&v, (uint8_t *)(uintptr_t)s->store, src);
    if (!v.units) {
        return v.head;
    }
    __atomic_add_fetch(&s->live, 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&s->units, v.units, __ATOMIC_RELAXED);
    s->reused += !v.opened;
    return o2n_ztail_encode(v.head, v.first, v.opened);
}

/* Caller supplies a private scratch buffer. Only split copies need gathering. */
static inline const uint8_t *o2n_lzstore_read(const O2nLzStore *s, uint32_t rec, uint8_t *scratch,
                                             uint32_t max_bytes, uint32_t *charged)
{
    const uint8_t *store = (const uint8_t *)(uintptr_t)s->store;
    O2nZcopy v;
    uint32_t limit = s->npages - (o2n_ztail_record(rec) ? ZRAM_RESERVE_PAGES : 0);
    if (!o2n_zcopy_view(&v, store, limit, rec) || v.bytes > max_bytes) {
        return NULL;
    }
    if (charged) {
        *charged = (v.pages + v.opened) * O2N_ZTAIL_PAGE;
    }
    if (!v.head) {
        return store + v.first * O2N_ZTAIL_UNIT;
    }
    if (!v.units) {
        return store + (v.head - 1) * O2N_ZTAIL_PAGE;
    }
    o2n_zcopy_read(&v, store, scratch);
    return scratch;
}

/* All readers have finished. Only private pages count as released here. */
static inline uint64_t o2n_lzstore_free(O2nLzStore *s, uint32_t rec, bool rollback)
{
    O2nZcopy v;
    uint32_t limit = s->npages - (o2n_ztail_record(rec) ? ZRAM_RESERVE_PAGES : 0);
    if (!o2n_zcopy_view(&v, (const uint8_t *)(uintptr_t)s->store, limit, rec)) {
        return 0;
    }
    if (v.units) {
        __atomic_sub_fetch(&s->live, 1, __ATOMIC_RELAXED);
        __atomic_sub_fetch(&s->units, v.units, __ATOMIC_RELAXED);
        o2n_ztail_give(&s->tails, v.first, v.units);
        __atomic_store_n(&s->pending, 1, __ATOMIC_RELEASE);
    }
    uint32_t freed = v.pages && store_release(s, v.head - 1, v.pages) ? v.pages : 0;
    if (rollback) {
        /* Supervisor only. An unpublished copy can leave a new shared page
           awaiting sweep or private pages in quarantine. Charge both once. */
        s->debt += (v.pages + v.opened - freed) * O2N_ZTAIL_PAGE;
    }
    return freed * O2N_ZTAIL_PAGE;
}

/* Only the supervisor closes pages. A concurrent give requests another scan.
   Even after a failed unmap the main occupancy bitmap keeps the page fenced. */
static inline uint64_t o2n_lzstore_sweep(O2nLzStore *s, uint32_t budget)
{
    if (!s->sweep && !__atomic_exchange_n(&s->pending, 0, __ATOMIC_ACQ_REL)) {
        return 0;
    }
    uint64_t freed = 0;
    while (budget--) {
        uint32_t p = o2n_ztail_idle(&s->tails, &s->sweep);
        if (p == O2N_ZTAIL_NONE) {
            s->sweep = 0;
            break;
        }
        if (store_release(s, p, 1)) {
            s->reclaimed++;
            freed += O2N_ZTAIL_PAGE;
        }
    }
    return freed;
}
