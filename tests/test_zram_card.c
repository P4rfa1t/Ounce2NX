/* Link test_zram_pool's sources and test_oom_reserve's config sources.
   Pass a temporary game.ini path as the sole argument. */
#include "o2n/cardwhen.h"
#include "o2n/config.h"
#include "o2n/zram.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

#define MIB (1ull << 20)
#define C O2N_GB_CHUNK
static O2nGameInfo game;
static O2nZram z;
static O2nZramCard card;
static O2nCardLink links[4];
static O2nZramPage pages[4];
static O2nGiveback g;
static uint64_t bits;
static uint8_t heap[5 * C], arena[O2N_ZRAM_SLAB], original[C], disk[2][O2N_ZRAM_LIMIT];

static void parse(const char *path, const char *keys, unsigned bad)
{
    FILE *f = fopen(path, "wb");
    assert(f && fprintf(f, "title_id = 1\n%s", keys) > 0 && !fclose(f));
    assert(o2n_game_info_load(&game, path) && game.resilience_bad_line == bad);
}

static void config(const char *path)
{
    parse(path, "", 0);
    assert(!game.memory_pack_card_mib);
    assert(game.memory_pack_card_piece_kib == 512 && game.shader_code_ahead == 2 &&
           game.shader_code_small && !game.queue_scratch_kib);
    assert(game.log_write_ms == 2000 && game.log_sync_ms == 5000);
    parse(path, "memory_pack_card_piece_kib = 64\nshader_code_ahead = half\n"
                "shader_code_small = off\ngpu_queue_scratch_kib = 8\n"
                "log_write_ms = 0\nlog_sync_ms = 120000\n", 0);
    assert(game.memory_pack_card_piece_kib == 64 && game.shader_code_ahead == 1 &&
           !game.shader_code_small && game.queue_scratch_kib == 8 && !game.mem_bad_line);
    assert(!game.log_write_ms && game.log_sync_ms == 120000 && !game.log_bad_line);
    parse(path, "memory_pack_card_piece_kib = 65\nlog_sync_ms = 120001\n", 0);
    assert(game.mem_bad_line == 2 && game.log_bad_line == 3);
    parse(path, "gpu_queue_scratch_kib = 7\nlog_write_ms = 30001\n", 0);
    assert(game.mem_bad_line == 2 && game.log_bad_line == 3);
    parse(path, "memory_pack_card_mib = 1024\n", 0);
    assert(game.memory_pack_card_mib == 1024 && game.memory_pack_card_below == 128);
    uint64_t below = game.memory_pack_card_below * MIB;
    assert(!o2n_card_when(129 * MIB, below, false));
    assert(!o2n_card_when(below, below, false));
    assert(o2n_card_when(below - 1, below, false));
    assert(o2n_card_when(512 * MIB, below, true));
    assert(!o2n_card_when(0, 0, false) && o2n_card_when(0, 0, true));
    parse(path, "memory_pack_card_below = 0\nmemory_pack_card_mib = 1\n", 0);
    assert(!game.memory_pack_card_below && game.memory_pack_card_mib == 1);
    parse(path, "memory_pack_card_below = 512\n", 0);
    assert(game.memory_pack_card_below == 512);
    parse(path, "memory_pack_card_mib = 1025\n", 2);
    parse(path, "memory_pack_card_below = 513\n", 2);
    parse(path, "memory_pack_card_mib = -1\n", 2);
}

static uint32_t clear(uint64_t a, uint64_t n)
{
    memset((void *)(uintptr_t)a, 0, n);
    return 0;
}

static bool plain(uint64_t a, uint64_t n)
{
    return a >= z.base && a < z.base + 4 * C && n == C;
}

static uint32_t protect(uint64_t a, uint64_t n, bool writable)
{
    (void)writable;
    return !plain(a, n);
}

static int zero(const void *data, size_t n)
{
    assert(n == C && !memcmp(data, original, n));
    return 0;
}

static void save(uint64_t a)
{
    static const O2nReclaimOps ops = {plain, protect, clear, zero};
    memcpy((void *)(uintptr_t)a, original, C);
    o2n_zram_track(&z, a, C);
    assert(o2n_zram_save(&z, &g, a, 1, &ops) == O2N_RECLAIM_DONE);
}

static uint32_t back(uint64_t a, bool fault)
{
    return o2n_zram_restore(&z, a, 2, fault);
}

static void transfer(bool corrupt)
{
    assert(card.slot < 2);
    if (card.reading) {
        memcpy(card.buffer, disk[card.slot], card.bytes);
        card.buffer[0] ^= corrupt;
    } else {
        memcpy(disk[card.slot], card.buffer, card.bytes);
    }
    o2n_zram_card_finish(&z, true, o2n_zram_card_crc(card.buffer, card.bytes));
}

#ifdef O2N_TEST_THREADS
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
static O2nZram *const test_pool = &z;
#define g_o2n_zram (*test_pool)
#define R_SUCCEEDED(x) ((x) == 0)
typedef uint64_t u64;
typedef int64_t s64;
enum { FsWriteOption_Flush = 1, FsReadOption_None = 0 };
static struct { bool open; int file; uint64_t below; } g_card = {true, 0, MIB};
static bool g_writer_live = true, g_reader_live = true, g_writer_stop, g_pack_early;
static uint32_t g_writer_busy, g_card_io;
static uint64_t g_card_start, g_card_last_ns, g_card_done;
static atomic_int blocked, resume_io, owner;
static bool card_owner(void) { return !atomic_exchange(&owner, 1); }
static void o2n_phys_released(void) { atomic_store(&owner, 0); }
static void svcSleepThread(int n) { (void)n; sched_yield(); }
#define armGetSystemTick() 1ull
#define armTicksToNs(x) (x)
#define o2n_zram_seconds() 1
static int fsFileWrite(int *f, s64 pos, void *buf, unsigned n, int opt)
{
    assert(f && !pos && opt == 1 && !atomic_load(&owner));
    atomic_store(&blocked, 1);
    while (!atomic_load(&resume_io)) sched_yield();
    memcpy(disk[0], buf, n);
    return 0;
}
static int fsFileRead(int *f, s64 pos, void *buf, unsigned n, int opt, u64 *got)
{
    assert(f && !pos && !opt);
    memcpy(buf, disk[0], n);
    *got = n;
    return 0;
}
#include "o2n/cardq.h"
O2nCardQ g_o2n_cardq;
static uint32_t g_card_piece;
static bool g_card_urgent;
static struct { uint32_t oom_want; } test_commit;
#define g_o2n_commit test_commit
#include "../src/runtime/card_writer.inc"
static void *write_thread(void *p) { card_writer(p); return NULL; }
static void slow_io(void)
{
    pthread_t thread;
    assert(!card_tick(true, 0) && g_writer_busy);
    assert(!pthread_create(&thread, NULL, write_thread, NULL));
    while (!atomic_load(&blocked)) sched_yield();
    for (int i = 0; i < 10000; i++) assert(!card_tick(true, 0));
    assert(z.payload && !card.spilled_chunks && card.free_slot == 1);
    __atomic_store_n(&card.request, 1, __ATOMIC_RELEASE);
    assert(card_tick(true, 0));
    __atomic_store_n(&card.request, 0, __ATOMIC_RELEASE);
    atomic_store(&resume_io, 1);
    while (__atomic_load_n(&g_writer_busy, __ATOMIC_ACQUIRE)) sched_yield();
    __atomic_store_n(&g_writer_stop, true, __ATOMIC_RELEASE);
    assert(!pthread_join(thread, NULL) && card.spilled_chunks == 1);
}
#endif

int main(int argc, char **argv)
{
    assert(argc == 2);
    config(argv[1]);
    assert(o2n_zram_card_crc((const uint8_t *)"123456789", 9) == 0xcbf43926);
    for (unsigned i = 0; i < C; i++) {
        original[i] = (uint8_t)(i ^ (i >> 10));
    }
    uint64_t a = ((uintptr_t)heap + C - 1) & ~(C - 1), b = a + C;
    z = (O2nZram){.base = a, .arena = (uintptr_t)arena, .pages = pages,
                  .count = 4, .map = clear, .unmap = clear};
    assert(o2n_gb_init(&g, a, 4 * C, &bits));
    static O2nZramAudit audit;
    z.audit = &audit;
    o2n_zram_card_init(&z, &card, links, 1);
    save(b);
    save(a);
    z.hot_backoff = true;
    assert(!o2n_zram_spill_ready(&z, 15, false));
    assert(o2n_zram_spill_ready(&z, 15, true));
    z.recent[1].stamp = 10;
    assert(o2n_zram_spill_ready(&z, 16, false));
    assert(card.first == 1 && card.last == 2 && links[0].next == 2 && links[1].prev == 1);
    z.recent[1].stamp = 1;
    z.recent[0].stamp = 10;
    assert(o2n_zram_spill_ready(&z, 16, false));
    assert(card.first == 2 && card.last == 1 && links[1].next == 1 && links[0].prev == 2);
    z.recent[0].stamp = 1;
    assert(!o2n_zram_card_begin(&z, false));
#ifdef O2N_TEST_THREADS
    slow_io();
#else
    assert(o2n_zram_card_begin(&z, true) && card.active == 2);
    transfer(false);
#endif
    assert(o2n_zram_card_begin(&z, true) && card.active == 1);
    transfer(false);
    assert(z.slabs == O2N_ZRAM_SLAB && z.spares == 1);
    assert(!z.payload && z.chunks == 2 && card.spilled_chunks == 2);
    assert(card.card_bytes && o2n_gb_is_out(&g, b));
    assert(back(b, true) == O2N_COMMIT_RC_LIMIT);
    assert(o2n_zram_back(&z, &g, a, C, back) == O2N_COMMIT_RC_LIMIT);
    O2nCardRead r;
    assert(card.request == 2 && o2n_card_read_begin(&z, &r, 0));
    assert(!o2n_card_read_begin(&z, &r, 0));
    memcpy(card.input, disk[r.slot], r.bytes);
    o2n_card_read_finish(&z, &r, true);
    assert(!card.request && !card.read_id);
    assert(!audit.count && !back(b, true));
    o2n_zram_before_resume(&z, b);
    O2nZramCheck check;
    assert(o2n_zram_last_check(&z, b, &check) && check.full && check.card && check.fault);
    assert(check.stage == O2N_CHECK_OK && check.before == check.resume && audit.count == 1);
    z.audit = NULL;
    assert(o2n_gb_forget(&g, b, C) == C);
    assert(!memcmp((void *)(uintptr_t)b, original, C));
    assert(z.heat_stats.card_back == 1 && z.heat_stats.card_deferred == 1);
    assert(!o2n_zram_eligible(&z, b, 61));
    assert(o2n_zram_eligible(&z, b, 62));
    assert(!o2n_zram_mature(&z, b, 62, false));
    assert(o2n_zram_mature(&z, b, 62, true));
    z.hot_backoff = false;

    /* An unmap during a write cancels publication even on same-address reuse. */
    uint64_t d = a + 2 * C;
    save(d);
    assert(o2n_zram_card_begin(&z, true) && card.slot == 0);
    o2n_zram_remove(&z, d, C);
    assert(o2n_gb_forget(&g, d, C) == C);
    save(d);
    transfer(false);
    assert(z.payload && card.spilled_chunks == 2);
    /* Pinning the oldest while I/O is in flight keeps its RAM copy and
       makes the next oldest available immediately. */
    uint64_t e = a + 3 * C;
    save(e);
    assert(o2n_zram_card_begin(&z, true) && card.active == 3);
    o2n_zram_pin(&z, d, C);
    transfer(false);
    assert(card.spilled_chunks == 2 && card.first == 4);
    assert(o2n_zram_card_begin(&z, true) && card.active == 4);
    o2n_zram_card_finish(&z, false, 0);
    assert(card.disabled && card.card_io_errors == 1 && !o2n_zram_card_begin(&z, true));
    assert(!o2n_zram_back(&z, &g, e, C, back));
    assert(!memcmp((void *)(uintptr_t)e, original, C));
    assert(!o2n_zram_back(&z, &g, d, C, back));
    assert(!memcmp((void *)(uintptr_t)d, original, C));

    /* Writes stay disabled, existing slots remain readable. Bad CRC never
       publishes a mapping or clears the out bit. */
    assert(o2n_zram_back(&z, &g, a, C, back) == O2N_COMMIT_RC_LIMIT);
    assert(o2n_zram_card_begin(&z, false));
    transfer(true);
    assert(card.card_io_errors == 2 && o2n_gb_is_out(&g, a));
    assert(o2n_zram_back(&z, &g, a, C, back) == O2N_COMMIT_RC_LIMIT);
    assert(o2n_zram_card_begin(&z, false));
    transfer(false);
    assert(!o2n_zram_back(&z, &g, a, C, back));
    assert(!memcmp((void *)(uintptr_t)a, original, C));
    assert(!card.card_bytes && !z.chunks && !g.out && card.staged_back == 2);

    /* Fresh run. Retiring the page during a read must not clear another
       pending request or publish the stale bytes for a reused address. */
    memset(&card, 0, sizeof(card));
    memset(pages, 0, sizeof(pages));
    o2n_zram_card_init(&z, &card, links, 1);
    save(a);
    save(b);
    for (unsigned i = 0; i < 2; i++) {
        assert(o2n_zram_card_begin(&z, true));
        transfer(false);
    }
    assert(o2n_zram_card_request(&z, a) && o2n_zram_card_begin(&z, true));
    assert(card.reading && card.active == 1); /* A read beats an eligible spill. */
    o2n_zram_remove(&z, a, C);
    assert(o2n_gb_forget(&g, a, C) == C && o2n_zram_card_request(&z, b));
    transfer(false);
    assert(!card.staged_back && card.request == 2);
    assert(o2n_zram_card_begin(&z, false));
    transfer(false);
    assert(!o2n_zram_back(&z, &g, b, C, back));
    assert(!card.card_bytes && !z.chunks && !g.out);
    memset(&card, 0, sizeof(card));
    memset(pages, 0, sizeof(pages));
    o2n_zram_card_init(&z, &card, links, 1);
    save(a);
    save(b);
    for (unsigned i = 0; i < 2; i++) {
        assert(o2n_zram_card_begin(&z, true));
        transfer(false);
    }
    assert(!o2n_card_read_begin(&z, &r, 5));
    assert(o2n_zram_card_request(&z, a) && o2n_card_read_begin(&z, &r, 0));
    o2n_card_read_finish(&z, &r, false);
    assert(card.card_io_errors == 1 && card.disabled && !card.staged_back && !card.request);
    assert(o2n_gb_is_out(&g, a));
    card.disabled = false; /* resume the independent speculation test */
    assert(o2n_card_read_begin(&z, &r, 1));
    assert(o2n_zram_card_request(&z, b) && o2n_zram_card_request(&z, b));
    o2n_card_read_finish(&z, &r, true);
    assert(card.merged == 1 && card.rejected == 1 && card.request == 2);
    assert(o2n_card_read_begin(&z, &r, 1) && r.id == 2);
    o2n_zram_remove(&z, b, C);
    assert(o2n_gb_forget(&g, b, C) == C);
    o2n_card_read_finish(&z, &r, true);
    assert(!card.staged_back && !card.request);
    assert(o2n_card_read_begin(&z, &r, 1));
    memcpy(card.input, disk[r.slot], r.bytes);
    o2n_card_read_finish(&z, &r, true);
    assert(card.prefetched == 1 && !o2n_zram_back(&z, &g, a, C, back));
    assert(card.hits == 1 && !memcmp((void *)(uintptr_t)a, original, C));
    return 0;
}
