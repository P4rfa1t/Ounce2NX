/* The pack store's file as a log (o2n/cardlog.h): the head hands out free slots one after
   the other, goes to empty segments first and wraps, takes the holes of the emptiest
   segment when none is empty, refuses when the file is full, and never hands out a slot
   twice. Built by tests/test_cardlog.py. */

#include "o2n/cardlog.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c)                                                                                   \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            printf("failed at line %d: %s\n", __LINE__, #c);                                       \
            return 1;                                                                              \
        }                                                                                          \
    } while (0)

#define MAXSLOTS 4096u
static uint64_t g_bits[MAXSLOTS / 64];
static uint8_t g_seg[MAXSLOTS / O2N_CARDLOG_SEG + 1];
static uint8_t g_mine[MAXSLOTS]; /* the model: who has a slot (0: nobody) */

static int consistent(const O2nCardLog *l)
{
    uint32_t taken = 0;
    for (uint32_t g = 0; g < l->nsegs; g++) {
        uint32_t n = 0;
        for (uint32_t i = g * O2N_CARDLOG_SEG; i < l->nslots && i < (g + 1) * O2N_CARDLOG_SEG; i++) {
            CHECK(o2n_cardlog_is_taken(l, i) == (g_mine[i] != 0));
            n += o2n_cardlog_is_taken(l, i);
        }
        CHECK(n == l->seg_used[g]);
        taken += n;
    }
    CHECK(taken == l->taken);
    uint32_t pairs = 0;
    for (uint32_t i = 0; i + 1 < l->nslots; i += 2) {
        pairs += !g_mine[i] && !g_mine[i + 1];
    }
    CHECK(pairs == l->free_pairs);
    return 0;
}

/* Takes want slots in runs; each run is free slots one after the other in one segment. */
static int take(O2nCardLog *l, uint32_t want, uint8_t who, uint32_t *got, uint32_t *first)
{
    *got = 0;
    while (*got < want) {
        uint32_t f = 0;
        const uint32_t n = o2n_cardlog_take(l, want - *got, &f);
        if (!n) {
            break;
        }
        if (!*got) {
            *first = f;
        }
        CHECK(f + n <= l->nslots && f / O2N_CARDLOG_SEG == (f + n - 1) / O2N_CARDLOG_SEG);
        for (uint32_t i = f; i < f + n; i++) {
            CHECK(!g_mine[i]);
            g_mine[i] = who;
        }
        *got += n;
    }
    return 0;
}

static void give(O2nCardLog *l, uint32_t first, uint32_t n)
{
    o2n_cardlog_free(l, first, n);
    memset(g_mine + first, 0, n);
}

int main(void)
{
    O2nCardLog l;
    uint32_t got = 0, first = 0;
    o2n_cardlog_init(&l, 256, NULL, g_seg);
    CHECK(!o2n_cardlog_take(&l, 1, &first));
    CHECK(!o2n_cardlog_is_taken(&l, 0));
    o2n_cardlog_init(&l, 256, g_bits, g_seg);
    l.seg_used = NULL;
    CHECK(!o2n_cardlog_take(&l, 1, &first));
    CHECK(o2n_cardlog_next_seg(&l, 0) == O2N_CARDLOG_NONE);
    CHECK(!o2n_cardlog_empty_segs(&l));
    o2n_cardlog_free(&l, 0, 1);

    /* A new file: one run after the other, from slot 0 on, each where the one before ended. */
    memset(g_mine, 0, sizeof(g_mine));
    o2n_cardlog_init(&l, 256, g_bits, g_seg); /* 8 segments */
    for (uint32_t k = 0; k < 16; k++) {
        CHECK(!take(&l, 8, 1, &got, &first) && got == 8 && first == k * 8);
    }
    CHECK(l.taken == 128 && l.seq == l.runs && !l.holes && l.fresh == 128 && !l.wraps);
    CHECK(o2n_cardlog_empty_segs(&l) == 4 && !consistent(&l));

    /* Freed slots behind the head are left alone while the file has empty segments ahead. */
    give(&l, 0, 64);
    CHECK(!take(&l, 128, 2, &got, &first) && got == 128 && first == 128);
    CHECK(l.head == 256 && !consistent(&l));

    /* Wrap-around: the head comes back to the segments freed at the start, in order. */
    CHECK(!take(&l, 40, 3, &got, &first) && got == 40 && first == 0 && l.wraps == 1);
    CHECK(!take(&l, 24, 3, &got, &first) && got == 24 && first == 40);
    CHECK(l.taken == 256 && !consistent(&l));

    /* A full file refuses, and takes again once a slot is free. */
    CHECK(!take(&l, 1, 4, &got, &first) && got == 0);
    give(&l, 100, 1);
    CHECK(!take(&l, 4, 4, &got, &first) && got == 1 && first == 100);
    CHECK(!consistent(&l));

    /* No empty segment: the one with the most free slots, its holes in order. */
    give(&l, 33, 2);  /* segment 1: 2 free */
    give(&l, 70, 1);  /* segment 2: 1 free */
    give(&l, 74, 1);
    give(&l, 79, 3);  /* segment 2: 5 free */
    give(&l, 200, 1); /* segment 6: 1 free */
    CHECK(o2n_cardlog_empty_segs(&l) == 0);
    const uint64_t holes = l.holes;
    CHECK(!take(&l, 3, 5, &got, &first) && got == 3 && first == 70);
    CHECK(g_mine[70] == 5 && g_mine[74] == 5 && g_mine[79] == 5 && !g_mine[80]);
    CHECK(l.holes == holes + 3 && !consistent(&l));
    /* The rest of segment 2, then segment 1 (2 free) before segment 6 (1). */
    CHECK(!take(&l, 3, 6, &got, &first) && got == 3 && first == 80 && g_mine[33] == 6);
    CHECK(!take(&l, 3, 7, &got, &first) && got == 2 && first == 34 && g_mine[200] == 7);
    CHECK(l.taken == 256 && !consistent(&l));

    /* Crossing a segment boundary prefers an empty segment over holes in
       the immediately following segment, including one with space at its start. */
    memset(g_mine, 0, sizeof(g_mine));
    o2n_cardlog_init(&l, 128, g_bits, g_seg);
    CHECK(!take(&l, 128, 1, &got, &first) && got == 128);
    give(&l, 0, 32);
    give(&l, 32, 4);
    give(&l, 64, 32);
    CHECK(!take(&l, 32, 2, &got, &first) && got == 32 && first == 0);
    CHECK(!take(&l, 1, 2, &got, &first) && got == 1 && first == 64);
    CHECK(!consistent(&l));

    /* Invalid arguments and a clamped free cannot wrap or touch other slots. */
    CHECK(!o2n_cardlog_take(NULL, 1, &first) && !o2n_cardlog_take(&l, 1, NULL));
    CHECK(!o2n_cardlog_take(&l, 0, &first) && !o2n_cardlog_is_taken(&l, UINT32_MAX));
    o2n_cardlog_free(&l, UINT32_MAX, UINT32_MAX);
    o2n_cardlog_free(&l, 127, UINT32_MAX);
    g_mine[127] = 0;
    CHECK(!consistent(&l));
    o2n_cardlog_init(&l, 32, NULL, g_seg);
    CHECK(!l.nslots && !o2n_cardlog_take(&l, 1, &first) && !o2n_cardlog_empty_segs(&l));

    /* A file that does not end on a segment's end. */
    memset(g_mine, 0, sizeof(g_mine));
    o2n_cardlog_init(&l, 100, g_bits, g_seg);
    CHECK(l.nsegs == 4);
    CHECK(!take(&l, 100, 1, &got, &first) && got == 100 && first == 0);
    CHECK(!take(&l, 1, 1, &got, &first) && got == 0);
    give(&l, 96, 4);
    CHECK(!take(&l, 9, 2, &got, &first) && got == 4 && first == 96);
    CHECK(!consistent(&l));

    /* Many takes and frees against the model: no slot twice, the counts hold, and with the
       file never more than half full nearly every slot goes where the head was. */
    memset(g_mine, 0, sizeof(g_mine));
    o2n_cardlog_init(&l, MAXSLOTS, g_bits, g_seg);
    srand(220);
    static struct {
        uint32_t first, n;
    } owned[1024];
    memset(owned, 0, sizeof(owned));
    for (uint32_t step = 0; step < 300000; step++) {
        const uint32_t i = (uint32_t)rand() % 1024;
        if (owned[i].n) {
            give(&l, owned[i].first, owned[i].n);
            owned[i].n = 0;
        } else if (l.taken < MAXSLOTS / 2) {
            uint32_t f = 0;
            const uint32_t n = o2n_cardlog_take(&l, 1 + (uint32_t)rand() % 4, &f);
            CHECK(n);
            for (uint32_t j = f; j < f + n; j++) {
                CHECK(!g_mine[j]);
                g_mine[j] = 1;
            }
            owned[i].first = f;
            owned[i].n = n;
        }
        if (step % 10000 == 0 && consistent(&l)) {
            return 1;
        }
    }
    CHECK(!consistent(&l) && l.wraps > 10 && l.seq * 10 > l.runs * 6);
    printf("random: %lu runs, %lu where the one before ended, %lu slots in empty segments, %lu in "
           "holes, %lu wraps\n",
           (unsigned long)l.runs, (unsigned long)l.seq, (unsigned long)l.fresh,
           (unsigned long)l.holes, (unsigned long)l.wraps);

    /* Full and emptied again: everything free, the head starts over at an empty segment. */
    for (uint32_t i = 0; i < 1024; i++) {
        if (owned[i].n) {
            give(&l, owned[i].first, owned[i].n);
        }
    }
    CHECK(!l.taken && o2n_cardlog_empty_segs(&l) == l.nsegs && !consistent(&l));
    for (uint32_t k = 0; k < MAXSLOTS; k += got) {
        CHECK(!take(&l, MAXSLOTS, 1, &got, &first) && got);
    }
    CHECK(l.taken == MAXSLOTS && !take(&l, 1, 1, &got, &first) && !got && !consistent(&l));
    printf("cardlog passed\n");
    return 0;
}
