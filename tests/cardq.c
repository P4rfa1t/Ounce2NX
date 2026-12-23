/* The SD card's reads against the pack store's writes (o2n/cardq.h): a writer
 * that waits only for reads in flight and within its limits, and reads that tell
 * whether a write was in flight. Built by tests/test_cardq.py. */
#include <stdio.h>
#include <stdlib.h>

#include "o2n/cardq.h"

#define CHECK(x)                                                                                   \
    do {                                                                                           \
        if (!(x)) {                                                                                \
            printf("%s:%d: %s\n", __FILE__, __LINE__, #x);                                         \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)

O2nCardQ g_o2n_cardq;

static void pieces(void)
{
    CHECK(O2N_CARDQ_PIECE_KIB == 128u);
    CHECK(o2n_cardq_piece(0x200000, O2N_CARDQ_PIECE_KIB << 10) == 0x20000);
    CHECK(o2n_cardq_piece(0x200000, 0x80000) == 0x80000);
    CHECK(o2n_cardq_piece(0x80000, 0x80000) == 0x80000);
    CHECK(o2n_cardq_piece(0x10000, 0x80000) == 0x10000);
    CHECK(o2n_cardq_piece(0x200000, 0) == 0x200000); /* off: the whole run */
}

static void pauses(void)
{
    /* No reader, or urgent: write now. */
    CHECK(o2n_cardq_pause(0, false, 0, 0) == 0);
    CHECK(o2n_cardq_pause(3, true, 0, 0) == 0);
    /* Readers: look again a step later, up to the pause's and the run's limits. */
    CHECK(o2n_cardq_pause(1, false, 0, 0) == O2N_CARDQ_STEP_NS);
    CHECK(o2n_cardq_pause(1, false, O2N_CARDQ_PAUSE_NS - 1, 0) == 1);
    CHECK(o2n_cardq_pause(1, false, O2N_CARDQ_PAUSE_NS, 0) == 0);
    CHECK(o2n_cardq_pause(1, false, 0, O2N_CARDQ_RUN_PAUSE_NS) == 0);
    CHECK(o2n_cardq_pause(1, false, 0, O2N_CARDQ_RUN_PAUSE_NS - 1) == 1);
    uint64_t run = 0;
    for (int p = 0; p < 64; p++) {
        uint64_t waited = 0;
        while (o2n_cardq_pause(1, false, waited, run + waited)) {
            waited += O2N_CARDQ_STEP_NS;
        }
        CHECK(p || waited == O2N_CARDQ_PAUSE_NS);
        run += waited;
    }
    CHECK(run == O2N_CARDQ_RUN_PAUSE_NS);
}

static void reads(void)
{
    O2nCardQ q = {0};
    uint32_t b = o2n_cardq_begin(&q, 1000);
    CHECK(!b && q.readers == 1);
    q.writing = 1;
    uint32_t b2 = o2n_cardq_begin(&q, 1000);
    CHECK(b2 == O2N_CARDQ_IN_STORE && q.readers == 2);
    o2n_cardq_end(&q, O2N_CARDQ_SHADER, b, 100);
    o2n_cardq_end(&q, O2N_CARDQ_PACK, b2, 700);
    CHECK(!q.readers);
    CHECK(q.reads[O2N_CARDQ_SHADER] == 1 && q.read_ticks[O2N_CARDQ_SHADER] == 100);
    CHECK(!q.behind[O2N_CARDQ_SHADER] && !q.behind_ticks[O2N_CARDQ_SHADER]);
    CHECK(q.behind[O2N_CARDQ_PACK] == 1 && q.behind_ticks[O2N_CARDQ_PACK] == 700);
    CHECK(q.behind_max == 700);
    b = o2n_cardq_begin(&q, 1000);
    o2n_cardq_end(&q, O2N_CARDQ_ROMFS, b, 300);
    CHECK(q.behind_max == 700 && q.behind[O2N_CARDQ_ROMFS] == 1);
    b = o2n_cardq_begin(&q, 1000);
    o2n_cardq_end(&q, O2N_CARDQ_KINDS, b, 9); /* an unknown kind: counted out only */
    CHECK(!q.readers && q.behind_max == 700);
    /* By class: the store piece in flight, then the reads not behind one. */
    CHECK(q.near_reads[O2N_CARDQ_NEAR_STORE] == 2 && q.near_max[O2N_CARDQ_NEAR_STORE] == 700);
    CHECK(q.near_reads[O2N_CARDQ_NEAR_CLEAR] == 1 && q.near_ticks[O2N_CARDQ_NEAR_CLEAR] == 100);
}

/* Reads against the log's writes and against the writes that ended just before. */
static void nears(void)
{
    O2nCardQ q = {0};
    const uint64_t t = 50 * O2N_CARDQ_TICK_HZ;
    o2n_cardq_file_begin(&q);
    uint32_t b = o2n_cardq_begin(&q, t);
    CHECK(b == O2N_CARDQ_IN_FILE && o2n_cardq_near(b) == O2N_CARDQ_NEAR_FILE);
    o2n_cardq_end(&q, O2N_CARDQ_SHADER, b, 900);
    CHECK(!q.behind[O2N_CARDQ_SHADER] && !q.behind_max); /* not behind a store write */
    o2n_cardq_file_end(&q, t + 10);
    CHECK(!q.file_writing && q.file_end == t + 10);
    /* Within the second after it, then later. */
    b = o2n_cardq_begin(&q, t + 10 + O2N_CARDQ_AFTER_TICKS - 1);
    CHECK(b == O2N_CARDQ_AFTER_FILE);
    o2n_cardq_end(&q, O2N_CARDQ_PACK, b, 400);
    b = o2n_cardq_begin(&q, t + 10 + O2N_CARDQ_AFTER_TICKS);
    CHECK(!b);
    o2n_cardq_end(&q, O2N_CARDQ_PACK, b, 5);
    /* A store piece that ended just before goes first, a piece in flight before all. */
    q.store_end = t + 20;
    q.file_end = t + 30;
    b = o2n_cardq_begin(&q, t + 40);
    CHECK(b == (O2N_CARDQ_AFTER_STORE | O2N_CARDQ_AFTER_FILE));
    CHECK(o2n_cardq_near(b) == O2N_CARDQ_NEAR_AFTER_STORE);
    o2n_cardq_end(&q, O2N_CARDQ_ROMFS, b, 30);
    q.writing = 1;
    o2n_cardq_file_begin(&q);
    b = o2n_cardq_begin(&q, t + 40);
    CHECK(o2n_cardq_near(b) == O2N_CARDQ_NEAR_STORE);
    o2n_cardq_end(&q, O2N_CARDQ_ROMFS, b, 60);
    /* A clock behind the last write's end (another core's tick): not "after". */
    q.writing = 0;
    q.file_writing = 0;
    b = o2n_cardq_begin(&q, t);
    CHECK(!b);
    o2n_cardq_end(&q, O2N_CARDQ_ROMFS, b, 1);
    CHECK(!q.readers);
    CHECK(q.near_reads[O2N_CARDQ_NEAR_FILE] == 1 && q.near_max[O2N_CARDQ_NEAR_FILE] == 900);
    CHECK(q.near_reads[O2N_CARDQ_NEAR_AFTER_FILE] == 1 &&
          q.near_max[O2N_CARDQ_NEAR_AFTER_FILE] == 400);
    CHECK(q.near_reads[O2N_CARDQ_NEAR_AFTER_STORE] == 1 &&
          q.near_ticks[O2N_CARDQ_NEAR_AFTER_STORE] == 30);
    CHECK(q.near_reads[O2N_CARDQ_NEAR_STORE] == 1 && q.near_max[O2N_CARDQ_NEAR_STORE] == 60);
    CHECK(q.near_reads[O2N_CARDQ_NEAR_CLEAR] == 2 && q.near_max[O2N_CARDQ_NEAR_CLEAR] == 5);
    CHECK(q.behind[O2N_CARDQ_ROMFS] == 1 && q.behind_max == 60);
}

static void overlapping_writes(void)
{
    O2nCardQ q = {0};
    o2n_cardq_file_begin(&q);
    o2n_cardq_file_begin(&q);
    CHECK(q.file_writing == 2);
    /* The earlier completion can publish its timestamp second. */
    o2n_cardq_file_end(&q, 200);
    uint32_t b = o2n_cardq_begin(&q, 210);
    CHECK(q.file_writing == 1 && o2n_cardq_near(b) == O2N_CARDQ_NEAR_FILE);
    o2n_cardq_end(&q, O2N_CARDQ_PACK, b, 1);
    o2n_cardq_file_end(&q, 190);
    CHECK(!q.file_writing && q.file_end == 200);
    b = o2n_cardq_begin(&q, 190 + O2N_CARDQ_AFTER_TICKS);
    CHECK(o2n_cardq_near(b) == O2N_CARDQ_NEAR_AFTER_FILE);
    o2n_cardq_end(&q, O2N_CARDQ_PACK, b, 1);
}

int main(void)
{
    pieces();
    pauses();
    reads();
    nears();
    overlapping_writes();
    printf("cardq: ok\n");
    return 0;
}
