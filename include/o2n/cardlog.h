#pragma once

/* In-memory allocator for 64 KiB swap slots. The caller serializes allocation
   and release, including ownership of in-flight writes. Live slots stay put. */

#include <stdbool.h>
#include <stdint.h>

#define O2N_CARDLOG_SEG 32u /* slots a segment: 2 MiB */
#define O2N_CARDLOG_SLOT (64u << 10)
#define O2N_CARDLOG_NONE UINT32_MAX
#define O2N_CARDLOG_WORDS(n) ((n) / 64u + ((n) % 64u != 0))
#define O2N_CARDLOG_SEGS(n) ((n) / O2N_CARDLOG_SEG + ((n) % O2N_CARDLOG_SEG != 0))

typedef struct {
    uint32_t nslots;   /* the file's 64 KiB pages */
    uint32_t nsegs;    /* (nslots + SEG - 1) / SEG */
    uint64_t *bits;    /* taken slots: (nslots + 63) / 64 words */
    uint8_t *seg_used; /* taken slots of each segment */
    uint32_t head;     /* end of the last allocation, or zero on a fresh file */
    uint32_t taken;    /* slots taken */
    uint32_t free_pairs; /* completely free even/odd pairs for packed records */
    /* For the log: runs handed out and those that began where the one before
       ended; slots handed out in segments that were empty when the head came
       to them, and in segments that were not (their holes); times the head
       went past the file's end. */
    uint64_t runs, seq, fresh, holes, wraps;
    bool in_holes; /* the head's segment was not empty when it came there */
} O2nCardLog;

static inline bool o2n_cardlog_is_taken(const O2nCardLog *l, uint32_t i)
{
    return l && l->bits && i < l->nslots && ((l->bits[i / 64] >> (i % 64)) & 1u);
}

/* Supply O2N_CARDLOG_WORDS(nslots) words and O2N_CARDLOG_SEGS(nslots) counts. */
static inline void o2n_cardlog_init(O2nCardLog *l, uint32_t nslots, uint64_t *bits,
                                   uint8_t *seg_used)
{
    if (!l) {
        return;
    }
    if (!bits || !seg_used) {
        nslots = 0;
    }
    l->nslots = nslots;
    l->nsegs = O2N_CARDLOG_SEGS(nslots);
    l->bits = bits;
    l->seg_used = seg_used;
    for (uint32_t i = 0; i < O2N_CARDLOG_WORDS(nslots); i++) {
        bits[i] = 0;
    }
    for (uint32_t i = 0; i < l->nsegs; i++) {
        seg_used[i] = 0;
    }
    l->head = 0;
    l->taken = 0;
    l->free_pairs = nslots / 2;
    l->runs = l->seq = l->fresh = l->holes = l->wraps = 0;
    l->in_holes = false;
}

static inline uint32_t o2n_cardlog_seg_size(const O2nCardLog *l, uint32_t g)
{
    if (!l || g >= l->nsegs) {
        return 0;
    }
    const uint32_t from = g * O2N_CARDLOG_SEG;
    return l->nslots - from < O2N_CARDLOG_SEG ? l->nslots - from : O2N_CARDLOG_SEG;
}

/* The segment the head goes to next, after segment g: the first empty one
   (wrapping), else the one with the most free slots; O2N_CARDLOG_NONE when
   the file is full. */
static inline uint32_t o2n_cardlog_next_seg(const O2nCardLog *l, uint32_t g)
{
    if (!l || !l->seg_used || g >= l->nsegs) {
        return O2N_CARDLOG_NONE;
    }
    uint32_t best = O2N_CARDLOG_NONE, best_free = 0;
    for (uint32_t i = 1; i <= l->nsegs; i++) {
        const uint32_t s = (g + i) % l->nsegs;
        const uint32_t size = o2n_cardlog_seg_size(l, s);
        const uint32_t free = size - l->seg_used[s];
        if (!l->seg_used[s]) {
            return s;
        }
        if (free > best_free) {
            best = s;
            best_free = free;
        }
    }
    return best;
}

/* Up to want slots, one after the other, from the head on: how many (0: the
   file is full), from *first on. Call again for the rest. */
static inline uint32_t o2n_cardlog_take(O2nCardLog *l, uint32_t want, uint32_t *first)
{
    if (!l || !l->bits || !l->seg_used || !first || !want || l->taken >= l->nslots ||
        l->head > l->nslots || l->nsegs != O2N_CARDLOG_SEGS(l->nslots)) {
        return 0;
    }
    const uint32_t was = l->head;
    uint32_t h = l->head;
    /* At a boundary the head has just left the preceding segment. */
    uint32_t g = h ? (h - 1) / O2N_CARDLOG_SEG : 0;
    uint32_t end = g * O2N_CARDLOG_SEG + o2n_cardlog_seg_size(l, g);
    while (h < end && o2n_cardlog_is_taken(l, h)) {
        h++;
    }
    if (h == end) {
        const uint32_t g0 = g;
        g = o2n_cardlog_next_seg(l, g0);
        if (g == O2N_CARDLOG_NONE) {
            return 0;
        }
        h = g * O2N_CARDLOG_SEG;
        end = h + o2n_cardlog_seg_size(l, g);
        while (h < end && o2n_cardlog_is_taken(l, h)) {
            h++;
        }
        if (h == end) {
            return 0;
        }
        l->wraps += g <= g0;
        l->in_holes = l->seg_used[g] != 0;
    }
    uint32_t n = 0;
    while (n < want && h + n < end && !o2n_cardlog_is_taken(l, h + n)) {
        uint32_t mate = (h + n) ^ 1u;
        l->free_pairs -= mate < l->nslots && !o2n_cardlog_is_taken(l, mate);
        l->bits[(h + n) / 64] |= 1ull << ((h + n) % 64);
        n++;
    }
    l->seg_used[g] = (uint8_t)(l->seg_used[g] + n);
    l->taken += n;
    l->runs++;
    l->seq += h == was;
    if (l->in_holes) {
        l->holes += n;
    } else {
        l->fresh += n;
    }
    *first = h;
    l->head = h + n;
    return n;
}
/* The n slots from first on hold nothing any more. */
static inline void o2n_cardlog_free(O2nCardLog *l, uint32_t first, uint32_t n)
{
    if (!l || !l->bits || !l->seg_used || first >= l->nslots) {
        return;
    }
    uint32_t left = l->nslots - first;
    uint32_t end = first + (n < left ? n : left);
    for (uint32_t i = first; i < end; i++) {
        if (o2n_cardlog_is_taken(l, i)) {
            uint32_t mate = i ^ 1u;
            l->free_pairs += mate < l->nslots && !o2n_cardlog_is_taken(l, mate);
            l->bits[i / 64] &= ~(1ull << (i % 64));
            l->seg_used[i / O2N_CARDLOG_SEG]--;
            l->taken--;
        }
    }
}

/* Segments with nothing in them. */
static inline uint32_t o2n_cardlog_empty_segs(const O2nCardLog *l)
{
    if (!l || !l->seg_used) {
        return 0;
    }
    uint32_t n = 0;
    for (uint32_t g = 0; g < l->nsegs; g++) {
        n += !l->seg_used[g];
    }
    return n;
}
