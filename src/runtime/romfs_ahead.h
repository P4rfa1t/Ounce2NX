#pragma once

#include <stdbool.h>
#include <stdint.h>

#define O2N_RA_PAGES 16u
#define O2N_ROMFS_AHEAD_CAP (O2N_RA_PAGES * O2N_ROMFS_AHEAD_SMALL)
#define O2N_ROMFS_AHEAD_SMALL (64u * 1024u)

typedef enum {
    O2N_RA_HIT, O2N_RA_REFILL, O2N_RA_LARGE, O2N_RA_BUSY, O2N_RA_SHORT, O2N_RA_BUFFER,
    O2N_RA_LOOSE, O2N_RA_OVERLAY, O2N_RA_COUNT
} O2nAheadReason;

typedef struct {
    uint64_t ticks, size, offset;
    uint32_t chunk;
    O2nAheadReason reason;
} O2nAheadPeak;

void o2n_romfs_ahead_take(O2nAheadPeak *peak);
void o2n_romfs_ahead_log(void);
const char *o2n_romfs_ahead_reason(O2nAheadReason reason);

typedef struct {
    uint64_t start, stamp;
    uint32_t chunk;
} O2nAheadPage;

typedef struct {
    O2nAheadPage pages[O2N_RA_PAGES];
    uint64_t clock;
} O2nRomfsAhead;

typedef struct {
    uint64_t size;
    uint32_t refill, skip, slot;
    bool hit;
    O2nAheadReason reason;
} O2nRomfsReadPlan;

/* The caller holds the try-lock through copy. Stamp zero invalidates a victim
   before speculative I/O. Only a complete refill may publish it again. */
static inline O2nRomfsReadPlan o2n_romfs_ahead_plan(O2nRomfsAhead *a, uint32_t chunk,
                                                    uint64_t off, uint64_t left, uint64_t size)
{
    O2nRomfsReadPlan p = {.size = size < left ? size : left, .reason = O2N_RA_LARGE};
    if (!p.size || size > O2N_ROMFS_AHEAD_SMALL) {
        return p;
    }
    p.skip = off % O2N_ROMFS_AHEAD_SMALL;
    uint32_t room = O2N_ROMFS_AHEAD_SMALL - p.skip;
    if (p.size > room) {
        p.size = room;
    }
    for (uint32_t i = 0; i < O2N_RA_PAGES; i++) {
        O2nAheadPage *e = &a->pages[i];
        if (e->stamp && e->chunk == chunk && e->start == off - p.skip) {
            e->stamp = ++a->clock;
            p.slot = i;
            p.hit = true;
            p.reason = O2N_RA_HIT;
            return p;
        }
        if (e->stamp < a->pages[p.slot].stamp) {
            p.slot = i;
        }
    }
    a->pages[p.slot] = (O2nAheadPage){.chunk = chunk, .start = off - p.skip};
    p.refill = left < room ? (uint32_t)left + p.skip : O2N_ROMFS_AHEAD_SMALL;
    p.reason = O2N_RA_REFILL;
    return p;
}
