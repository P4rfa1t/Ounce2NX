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
