#pragma once

/*
 * Shared pages for the ends of compressed copies (RAM compression,
 * src/runtime/zram.c). A copy's size is seldom a whole number of pages, and
 * with pages of its own half of the last one lies idle on average, 2 KiB a
 * copy. So a copy has only its whole pages for itself. What is left, its
 * tail, lies in a page with other copies' tails, in units of 512 bytes.
 *
 * One thread (the supervisor) takes room and maps and unmaps the shared
 * pages. Any thread gives room back, after its last read of it.
 */

#include <stdbool.h>
#include <stdint.h>

#define O2N_ZTAIL_PAGE 0x1000u
#define O2N_ZTAIL_UNIT 0x200u
#define O2N_ZTAIL_PER_PAGE (O2N_ZTAIL_PAGE / O2N_ZTAIL_UNIT)
#define O2N_ZTAIL_NONE 0xffffffffu

typedef struct {
    uint8_t *used;    /* per page, a bit for each unit in use (all for a page not mapped) */
    uint64_t *mapped; /* a bit per page */
    uint32_t pages;   /* a multiple of 64 */
    uint32_t top;     /* no page from here on is mapped */
    uint32_t at;      /* the page the next search starts at */
    uint32_t nmapped;
    uint8_t fit[O2N_ZTAIL_PER_PAGE][256]; /* by units wanted and a page's used byte: the shortest
                                             free run that holds them, 0 for none */
} O2nZtail;

/* Where a copy of `bytes` bytes goes: whole pages, then 0 to 7 units of a
   shared page. */
void o2n_ztail_split(uint32_t bytes, uint32_t *pages, uint32_t *units);

/* used: `pages` bytes, mapped: a bit for each. No page is mapped. */
void o2n_ztail_init(O2nZtail *t, uint8_t *used, uint64_t *mapped, uint32_t pages);

/* Takes `units` (1 to 7) in a row in a mapped page, where they leave the
   least room. The first one's number (page * O2N_ZTAIL_PER_PAGE + unit), or
   O2N_ZTAIL_NONE. */
uint32_t o2n_ztail_take(O2nZtail *t, uint32_t units);
/* The lowest page not mapped, for the caller to map, or O2N_ZTAIL_NONE. */
uint32_t o2n_ztail_unmapped(const O2nZtail *t);
/* The caller has mapped `page`: takes its first units, and gives their
   number. */
uint32_t o2n_ztail_open(O2nZtail *t, uint32_t page, uint32_t units);
/* Gives units back (any thread). */
void o2n_ztail_give(O2nZtail *t, uint32_t first, uint32_t units);
/* The next page from *from on that is mapped and has nothing in it: it now
   counts as not mapped, and the caller unmaps it. O2N_ZTAIL_NONE when there
   is none. */
uint32_t o2n_ztail_idle(O2nZtail *t, uint32_t *from);

/* A RAM record fits the existing 32-bit fault entry. The low 14 bits hold
   the first private page + 1 (zero for tail only). An existing page needs
   a 17-bit unit index. A newly mapped page always starts at unit zero, so
   its 14-bit page index leaves room for a separate accounting tag. The
   last 64 pages are reserved, keeping BUSY and PROBE out of either range. */
#define O2N_ZTAIL_MAX_PAGES ((1u << 14) - 64u)
#define O2N_ZTAIL_NEW 0x20000000u
#define O2N_ZTAIL_REUSE 0x80000000u

static inline bool o2n_ztail_record(uint32_t rec)
{
    return (rec >> 28) == 2 || rec - O2N_ZTAIL_REUSE < (O2N_ZTAIL_MAX_PAGES << 17);
}

static inline uint32_t o2n_ztail_encode(uint32_t head, uint32_t first, bool opened)
{
    return head | (opened ? O2N_ZTAIL_NEW | ((first / O2N_ZTAIL_PER_PAGE) << 14)
                          : O2N_ZTAIL_REUSE | (first << 14));
}

typedef struct {
    uint32_t head, pages, first, units, bytes;
    bool opened;
} O2nZcopy;

/* The caller owns the unpublished or BUSY record through the last read. */
bool o2n_zcopy_view(O2nZcopy *v, const uint8_t *store, uint32_t limit, uint32_t rec);
void o2n_zcopy_read(const O2nZcopy *v, const uint8_t *store, uint8_t *dst);
void o2n_zcopy_write(const O2nZcopy *v, uint8_t *store, const uint8_t *src);
