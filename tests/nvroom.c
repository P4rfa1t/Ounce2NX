/* The GPU driver memory levels and the queue of texture blocks waiting to
   go (o2n/nvroom.h). Built by tests/test_nvroom.py. */

#include "o2n/nvroom.h"

#include <stdio.h>
#include <stdlib.h>

#define CHECK(c)                                                                                   \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            printf("failed at line %d: %s\n", __LINE__, #c);                                       \
            return 1;                                                                              \
        }                                                                                          \
    } while (0)

/* A block as nvn_dk.c keeps it: its textures, queued, its latest ticket. */
typedef struct {
    unsigned refs, ticket;
    int dying, freed;
} Block;

static unsigned g_ticket;

typedef struct {
    uint64_t (*v)[2];
    unsigned n;
} GapLog;

static void gap_note(void *ctx, uint64_t lo, uint64_t hi)
{
    GapLog *g = ctx;
    if (g->n < 8) {
        g->v[g->n][0] = lo;
        g->v[g->n][1] = hi;
    }
    g->n++;
}

/* nvn_dk.c fine_unref, after the count went down. */
static int unref(O2nFineQ *q, Block *b, unsigned now)
{
    if (--b->refs || b->dying) {
        return 1;
    }
    O2nFineItem it = {b, 1, 0, now, ++g_ticket};
    if (!o2n_fineq_push(q, &it)) {
        return 0;
    }
    b->ticket = it.ticket;
    b->dying = 1;
    return 1;
}

/* nvn_dk.c fine_reap. */
static void reap(O2nFineQ *q, unsigned now, unsigned age)
{
    O2nFineItem it;
    while (o2n_fineq_pop_aged(q, now, age, &it)) {
        Block *b = it.range;
        if (!b->dying || b->ticket != it.ticket) {
            continue;
        }
        b->dying = 0;
        if (!b->refs) {
            b->freed++;
        }
    }
}

static int freshness(void)
{
    O2nNvCache c = O2N_NV_CACHE_INIT;
    bool burst;
    const int any = O2N_NV_FOR_ANY, tex = O2N_NV_FOR_TEXTURE, svc = O2N_NV_FOR_SERVICE;
    CHECK(o2n_nv_probe_due(c.sample, 0, 0, any, true, &burst) && !burst);
    CHECK(o2n_nv_probe_begin(&c));
    CHECK(!o2n_nv_probe_begin(&c));
    uint64_t sample = o2n_nv_probe_end(&c, UINT32_MAX - 7, true, 17u << 20);
    CHECK(!o2n_nv_probe_due(sample, 7, 63, any, true, &burst));
    CHECK(o2n_nv_probe_due(sample, 8, 0, any, true, &burst) && !burst);
    CHECK(o2n_nv_probe_due(sample, 0, 64, any, true, &burst) && burst);
    CHECK(o2n_nv_probe_begin(&c));
    c.maps = 3; /* Other attempts during a probe count against the new budget. */
    sample = o2n_nv_probe_end(&c, 20, true, 5u << 20);
    CHECK(c.maps == 3 && !c.reading);
    CHECK(!o2n_nv_probe_due(sample, 21, 7, tex, true, &burst));
    CHECK(o2n_nv_probe_due(sample, 21, 8, tex, true, &burst) && burst);
    CHECK(!o2n_nv_probe_due(sample, 21, 8, tex, false, &burst));
    CHECK(o2n_nv_probe_due(sample, 22, 0, any, false, &burst) && !burst);
    CHECK(o2n_nv_probe_begin(&c));
    sample = o2n_nv_probe_end(&c, 22, true, O2N_NV_TEX_FLOOR_BYTES - 1);
    CHECK(o2n_nv_cached_level(sample, tex) == O2N_NV_ROOM_REFUSE);
    CHECK(o2n_nv_cached_level(sample, any) == O2N_NV_ROOM_LOW);
    CHECK(!o2n_nv_probe_due(sample, 23, 5000, tex, true, &burst));
    CHECK(o2n_nv_probe_due(sample, 24, 0, tex, true, &burst));
    CHECK(o2n_nv_probe_begin(&c));
    sample = o2n_nv_probe_end(&c, 24, false, 0);
    CHECK(o2n_nv_cached_bytes(sample) == O2N_NV_TEX_FLOOR_BYTES - 1);
    CHECK(c.failures == 1 && o2n_nv_cached_level(sample, any) == O2N_NV_ROOM_REFUSE);
    CHECK(o2n_nv_cached_level(sample, svc) == O2N_NV_ROOM_LOW);
    CHECK(!o2n_nv_probe_due(sample, 25, 5000, any, true, &burst));
    CHECK(o2n_nv_probe_due(sample, 26, 0, any, true, &burst));
    for (int what = any; what <= svc; ++what) {
        CHECK(o2n_nv_probe_begin(&c));
        sample = o2n_nv_probe_end(&c, 28, true, (uint32_t)o2n_nv_floor(what) + 1024);
        CHECK(!o2n_nv_probe_due(sample, 28, 0, what, true, &burst));
        CHECK(o2n_nv_probe_due(sample, 28, 1, what, true, &burst) && burst);
    }
    CHECK(o2n_nv_probe_begin(&c));
    sample = o2n_nv_probe_end(&c, 29, true, 85u << 10);
    CHECK(o2n_nv_cached_level(sample, svc) == O2N_NV_ROOM_STOP);
    CHECK(o2n_nv_probe_begin(&c));
    sample = o2n_nv_probe_end(&c, 30, false, 0);
    CHECK(o2n_nv_cached_level(sample, svc) == O2N_NV_ROOM_STOP);
    CHECK(o2n_nv_probe_begin(&c));
    sample = o2n_nv_probe_end(&c, 32, true, O2N_NV_LOW_BYTES);
    CHECK(o2n_nv_cached_level(sample, tex) == O2N_NV_ROOM_OK);
    return 0;
}

int main(void)
{
    CHECK(!freshness());
    CHECK(o2n_nv_floor(O2N_NV_FOR_TEXTURE) == 4608u * 1024);
    CHECK(o2n_nv_floor(O2N_NV_FOR_ANY) == 3072u * 1024);
    CHECK(o2n_nv_floor(O2N_NV_FOR_SERVICE) == 1024u * 1024);
    /* Levels, for anything (pools, buffers) and for textures; the service's
       own blocks are refused only where the game stops. */
    for (int tex = O2N_NV_FOR_ANY; tex <= O2N_NV_FOR_TEXTURE; tex++) {
        const uint64_t floor = o2n_nv_floor(tex);
        CHECK(floor == (tex == O2N_NV_FOR_TEXTURE ? O2N_NV_TEX_FLOOR_BYTES : O2N_NV_FLOOR_BYTES));
        CHECK(o2n_nv_room_level(false, 0, tex) == O2N_NV_ROOM_OK);
        CHECK(o2n_nv_room_level(true, 24u << 20, tex) == O2N_NV_ROOM_OK);
        CHECK(o2n_nv_room_level(true, O2N_NV_LOW_BYTES, tex) == O2N_NV_ROOM_OK);
        CHECK(o2n_nv_room_level(true, O2N_NV_LOW_BYTES - 1, tex) == O2N_NV_ROOM_LOW);
        CHECK(o2n_nv_room_level(true, floor, tex) == O2N_NV_ROOM_LOW);
        CHECK(o2n_nv_room_level(true, floor - 1, tex) == O2N_NV_ROOM_REFUSE);
        CHECK(o2n_nv_room_level(true, O2N_NV_STOP_BYTES, tex) == O2N_NV_ROOM_REFUSE);
        CHECK(o2n_nv_room_level(true, O2N_NV_STOP_BYTES - 1, tex) == O2N_NV_ROOM_STOP);
        CHECK(o2n_nv_room_level(true, 0, tex) == O2N_NV_ROOM_STOP);
        /* EVT213's last reading before the failures (85 KiB) stops. */
        CHECK(o2n_nv_room_level(true, 85u << 10, tex) == O2N_NV_ROOM_STOP);
    }
    /* EVT214 refused at 3071 KiB: textures are refused from 4.5 MiB, so
       pools keep 1.5 MiB; EVT210c's lowest (4308 KiB) refuses textures
       only. */
    CHECK(o2n_nv_room_level(true, 3071u << 10, O2N_NV_FOR_ANY) == O2N_NV_ROOM_REFUSE);
    CHECK(o2n_nv_room_level(true, 4308u << 10, O2N_NV_FOR_ANY) == O2N_NV_ROOM_LOW);
    CHECK(o2n_nv_room_level(true, 4308u << 10, O2N_NV_FOR_TEXTURE) == O2N_NV_ROOM_REFUSE);
    /* A spill slice of a command ring at EVT214's 3071 KiB: made. */
    CHECK(o2n_nv_room_level(true, 3071u << 10, O2N_NV_FOR_SERVICE) == O2N_NV_ROOM_LOW);
    CHECK(o2n_nv_room_level(true, O2N_NV_STOP_BYTES, O2N_NV_FOR_SERVICE) == O2N_NV_ROOM_LOW);
    CHECK(o2n_nv_room_level(true, O2N_NV_STOP_BYTES - 1, O2N_NV_FOR_SERVICE) == O2N_NV_ROOM_STOP);
    CHECK(o2n_nv_room_level(false, 0, O2N_NV_FOR_SERVICE) == O2N_NV_ROOM_OK);
    CHECK(O2N_NV_STOP_BYTES < O2N_NV_FLOOR_BYTES && O2N_NV_FLOOR_BYTES < O2N_NV_TEX_FLOOR_BYTES &&
          O2N_NV_TEX_FLOOR_BYTES < O2N_NV_LOW_BYTES);

    /* Gaps: the parts of a block no other block covers. */
    {
        uint64_t got[8][2];
        GapLog g = {got, 0};
        const uint64_t none[1][2] = {{0, 0}};
        CHECK(o2n_span_gaps(0x10000, 0x30000, none, 0, gap_note, &g) == 1);
        CHECK(got[0][0] == 0x10000 && got[0][1] == 0x30000);
        /* A window over all of it: nothing. */
        const uint64_t win[1][2] = {{0, 0x200000}};
        g.n = 0;
        CHECK(o2n_span_gaps(0x10000, 0x30000, win, 1, gap_note, &g) == 0 && g.n == 0);
        /* Spans out of order, overlapping, one outside, one over the start
           and one over the end: [0x20000, 0x28000) and [0x50000, 0x60000)
           stay. */
        const uint64_t mix[5][2] = {{0x60000, 0x90000}, {0x28000, 0x40000}, {0x0, 0x20000},
                                    {0x30000, 0x50000}, {0x100000, 0x110000}};
        g.n = 0;
        CHECK(o2n_span_gaps(0x10000, 0x70000, mix, 5, gap_note, &g) == 2);
        CHECK(got[0][0] == 0x20000 && got[0][1] == 0x28000);
        CHECK(got[1][0] == 0x50000 && got[1][1] == 0x60000);
        /* Empty block. */
        g.n = 0;
        CHECK(o2n_span_gaps(0x10000, 0x10000, mix, 5, gap_note, &g) == 0);
    }

    O2nFineQ *q = calloc(1, sizeof(*q));
    CHECK(q);
    /* First in, first out, each after its age; the present count wraps. */
    O2nFineItem it, got;
    for (unsigned i = 0; i < 3; i++) {
        it = (O2nFineItem){NULL, i + 1, 0, 0xFFFFFFFEu + i, i};
        CHECK(o2n_fineq_push(q, &it));
    }
    CHECK(!o2n_fineq_pop_aged(q, 0xFFFFFFFEu + 7, 8, &got));
    CHECK(o2n_fineq_pop_aged(q, 0xFFFFFFFEu + 8, 8, &got) && got.slot == 1);
    CHECK(!o2n_fineq_pop_aged(q, 0xFFFFFFFEu + 8, 8, &got));
    CHECK(o2n_fineq_pop_aged(q, 0xFFFFFFFEu + 10, 8, &got) && got.slot == 2);
    CHECK(o2n_fineq_pop_aged(q, 0xFFFFFFFEu + 10, 8, &got) && got.slot == 3 && got.ticket == 2);
    CHECK(q->n == 0 && !o2n_fineq_pop_aged(q, 100, 0, &got));
    /* Full: refused, nothing lost. */
    for (unsigned i = 0; i < O2N_FINEQ_MAX; i++) {
        it = (O2nFineItem){NULL, i, 0, 5, 0};
        CHECK(o2n_fineq_push(q, &it));
    }
    it.slot = 99999;
    CHECK(!o2n_fineq_push(q, &it));
    for (unsigned i = 0; i < O2N_FINEQ_MAX; i++) {
        CHECK(o2n_fineq_pop_aged(q, 5, 0, &got) && got.slot == i);
    }
    CHECK(q->n == 0);

    /* The protocol of nvn_dk.c: a block goes only age presents after its
       last texture, never while a texture uses it, and once. */
    Block a = {2, 0, 0, 0};
    CHECK(unref(q, &a, 10) && !a.dying);  /* one texture left */
    CHECK(unref(q, &a, 11) && a.dying);   /* queued at 11 */
    reap(q, 18, 8);
    CHECK(!a.freed && a.dying);
    reap(q, 19, 8);
    CHECK(a.freed == 1 && !a.dying);

    /* Brought back by a texture while queued (range_make clears dying),
       queued again later: the first entry passes over it, the second frees
       it at its own age. */
    Block b = {1, 0, 0, 0};
    CHECK(unref(q, &b, 20) && b.dying);
    b.dying = 0; /* range_make */
    b.refs++;    /* tex_init */
    reap(q, 25, 8);
    CHECK(unref(q, &b, 26) && b.dying);
    reap(q, 28, 8); /* the entry of 20 is old enough: passed over */
    CHECK(!b.freed && b.dying && q->n == 1);
    reap(q, 33, 8);
    CHECK(!b.freed);
    reap(q, 34, 8);
    CHECK(b.freed == 1);

    /* Brought back and still in use when its entry comes up: stays. */
    Block c = {1, 0, 0, 0};
    CHECK(unref(q, &c, 40));
    c.dying = 0;
    c.refs++;
    reap(q, 60, 8);
    CHECK(!c.freed && c.refs == 1 && q->n == 0);
    free(q);
    printf("nvroom passed\n");
    return 0;
}
