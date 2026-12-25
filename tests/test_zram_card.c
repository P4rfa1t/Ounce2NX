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
static uint8_t heap[5 * C], arena[2 * O2N_ZRAM_SLAB], original[C];
static uint8_t disk[MIB];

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
    assert(game.memory_pack_card_piece_kib == 128 && game.shader_code_ahead == 2 &&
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
    assert((n == O2N_ZRAM_SLAB && a - (uintptr_t)arena <= sizeof(arena) - n) ||
           (n == C && a - (uintptr_t)heap <= sizeof(heap) - n));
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

static void save_at(uint64_t a, uint16_t now)
{
    static const O2nReclaimOps ops = {plain, protect, clear, zero};
    memcpy((void *)(uintptr_t)a, original, C);
    o2n_zram_track(&z, a, C);
    assert(o2n_zram_save(&z, &g, a, now, &ops) == O2N_RECLAIM_DONE);
}

static void save(uint64_t a)
{
    save_at(a, 1);
}

static uint32_t back(uint64_t a, bool fault)
{
    return o2n_zram_restore(&z, a, 2, fault);
}

static void spill(void)
{
    for (unsigned i = 0; i < card.write_count; i++) {
        O2nCardWrite *w = &card.writes[i];
        assert(w->slot < sizeof(disk) / card.slot_bytes);
        const uint8_t *src = card.buffer + i * card.slot_bytes;
        memcpy(disk + w->slot * card.slot_bytes, src, w->bytes);
        w->crc = o2n_zram_card_crc(src, w->bytes);
    }
    o2n_zram_card_finish(&z, true);
}

static void read_finish(const O2nCardRead *r, bool corrupt)
{
    memcpy(card.input, disk + r->slot * card.slot_bytes, r->bytes);
    card.input[0] ^= corrupt;
    o2n_card_read_finish(&z, r, o2n_zram_card_crc(card.input, r->bytes) == r->crc);
}

static uint64_t queue_clock(void)
{
    static uint64_t now;
    return ++now;
}

static unsigned wakeups;
static void count_wakeup(uint32_t *seq)
{
    assert(seq == &card.work_seq || seq == &card.result_seq);
    wakeups++;
}

static void prepare_queue(void)
{
    static O2nZramPage queued_pages[O2N_CARD_DEMANDS + 2];
    static O2nCardLink queued_links[O2N_CARD_DEMANDS + 2];
    memset(&card, 0, sizeof(card));
    z = (O2nZram){.base = C, .pages = queued_pages, .count = O2N_CARD_DEMANDS + 2};
    o2n_zram_card_init(&z, &card, queued_links, 1);
    for (unsigned i = 0; i < z.count; i++) {
        queued_pages[i] = (O2nZramPage){.slab = O2N_ZRAM_SLABS, .offset = i, .bytes = 1};
    }
    card.signal = count_wakeup;
    card.read_clock = queue_clock;
    card.work_seq = UINT32_MAX;
}

static void pressure_spill(void)
{
    enum { SLAB0 = O2N_CARD_BATCH + 1, TOTAL = SLAB0 + 2 };
    static O2nZramPage batch[TOTAL];
    static O2nCardLink queue[TOTAL];
    memset(&card, 0, sizeof(card));
    memset(batch, 0, sizeof(batch));
    z = (O2nZram){.arena = (uintptr_t)arena, .pages = batch, .count = TOTAL, .unmap = clear};
    o2n_zram_card_init(&z, &card, queue, 2);
    z.chunks = TOTAL;
    z.payload = TOTAL * O2N_ZRAM_UNIT;
    z.slabs = 2 * O2N_ZRAM_SLAB;
    z.mapped[0] = z.mapped[1] = 1;
    z.used[0] = SLAB0;
    z.used[1] = 2;
    z.bitmap[0][0] = (1ull << SLAB0) - 1;
    z.bitmap[1][0] = 3;
    card.spill[0] = (O2nCardQueue){1, TOTAL};
    for (unsigned i = 0; i < z.count; i++) {
        batch[i] = (O2nZramPage){.slab = i >= SLAB0, .offset = i < SLAB0 ? i : i - SLAB0,
                                .bytes = O2N_ZRAM_UNIT};
        queue[i].prev = i;
        queue[i].next = i + 1 < z.count ? i + 2 : 0;
    }
    assert(o2n_zram_card_begin_mode(&z, 1, true, O2N_CARD_BATCH, true));
    assert(card.write_count == 2 && card.writes[0].id == SLAB0 + 1 && card.writes[1].id == SLAB0 + 2);
    assert(z.mapped[1] && card.spilled_chunks == 0);
    assert(o2n_zram_card_finish(&z, true) == O2N_ZRAM_SLAB);
    assert(!z.mapped[1] && z.mapped[0] && z.spares == 0);
    assert(card.spilled_chunks == 2 && card.spill[0].last == SLAB0);
    memset(&card, 0, sizeof(card));
}

static void queue_capacity(void)
{
    prepare_queue();
    assert(!o2n_zram_card_request(NULL, C) && !o2n_zram_card_request(&z, 0));
    assert(!o2n_card_read_begin(&z, NULL, 1));
    for (unsigned i = 0; i <= O2N_CARD_DEMANDS; i++) {
        uint64_t a = z.base + i * C;
        assert(o2n_zram_card_request(&z, a));
    }
    assert(o2n_card_pending(&card) && card.demand_count == O2N_CARD_DEMANDS && card.full == 1);
    assert(card.work_seq == O2N_CARD_DEMANDS - 1 && wakeups == O2N_CARD_DEMANDS);
    O2nCardRead r;
    assert(o2n_card_read_begin(&z, &r, O2N_CARD_DEMANDS + 2));
    assert(r.demand && r.id == 1 && r.queued_at == 1);
    assert(o2n_zram_card_request(&z, z.base) && card.merged == 1);
    assert(o2n_card_read_finish(&z, &r, true));
    assert(!card.result_seq);
    o2n_card_result(&card);
    assert(card.result_seq == 1 && wakeups == O2N_CARD_DEMANDS + 2);
    assert(!o2n_zram_card_request(&z, z.base));
    assert(o2n_zram_card_request(&z, z.base + O2N_CARD_DEMANDS * C));
    for (unsigned id = 2; id <= O2N_CARD_DEMANDS + 1; id++) {
        assert(o2n_card_read_begin(&z, &r, O2N_CARD_DEMANDS + 2));
        assert(r.demand && r.id == id && r.queued_at == id);
        assert(o2n_card_read_finish(&z, &r, true));
        o2n_card_result(&card);
    }
    assert(!o2n_card_pending(&card) && card.staged_back == O2N_CARD_DEMANDS + 1);
}

static uint64_t reset_log_pool(void)
{
    uint64_t a = ((uintptr_t)heap + C - 1) & ~(C - 1);
    memset(&card, 0, sizeof(card));
    memset(pages, 0, sizeof(pages));
    z = (O2nZram){.base = a, .arena = (uintptr_t)arena, .pages = pages,
                  .count = 4, .map = clear, .unmap = clear};
    bits = 0;
    assert(o2n_gb_init(&g, a, 4 * C, &bits));
    o2n_zram_card_init(&z, &card, links, 1);
    assert(card.slot_bytes == C && card.capacity == 16 && card.log.nslots == card.capacity);
    return a;
}

static void raw_round_trip(void)
{
    static const O2nReclaimOps ops = {plain, protect, clear, zero};
    uint32_t seed = 17;
    for (unsigned i = 0; i < C; i++) {
        seed = seed * 1664525u + 1013904223u;
        original[i] = seed >> 24;
    }
    uint64_t a = reset_log_pool();
    memcpy((void *)(uintptr_t)a, original, C);
    o2n_zram_track(&z, a, C);
    assert(!o2n_card_raw_pressure(128 * MIB, false));
    assert(o2n_card_raw_pressure(128 * MIB, true));
    assert(o2n_zram_save(&z, &g, a, 1, &ops) == O2N_RECLAIM_NOT_ZERO);
    assert(z.skips == 1 && !z.chunks && !g.out);
    card.raw_pressure = o2n_card_raw_pressure(128 * MIB - 1, false);
    card.log.taken = card.capacity;
    assert(!o2n_zram_eligible(&z, a, 2));
    card.log.taken = 0;
    card.disabled = true;
    assert(!o2n_zram_eligible(&z, a, 2));
    card.disabled = false;
    assert(o2n_zram_save(&z, &g, a, 2, &ops) == O2N_RECLAIM_DONE);
    assert(!z.slabs && z.chunks == 1 && pages[0].bytes == UINT16_MAX);
    assert(o2n_zram_card_begin(&z, 2, true, 1) && card.writes[0].bytes == C);
    spill();
    assert(card.card_bytes == C && card.log.taken == 1);
    assert(card.raw_spilled == 1 && !card.raw_pending);
    assert(back(a, true) == O2N_COMMIT_RC_LIMIT);
    O2nCardRead r;
    assert(o2n_card_read_begin(&z, &r, 0) && r.demand && r.bytes == C);
    assert(r.crc == o2n_zram_card_crc(original, C));
    read_finish(&r, false);
    card.cache[0][C - 1] ^= 1;
    assert(back(a, true) == UINT32_MAX && g.out);
    card.cache[0][C - 1] ^= 1;
    assert(!o2n_zram_back(&z, &g, a, C, back));
    assert(!memcmp((void *)(uintptr_t)a, original, C));
    assert(!card.card_bytes && !card.log.taken && !z.chunks && !g.out);

    /* When raw_pressure is active and only the raw staging batch is full,
       an incompressible chunk must not be penalized with skips or cooldown. */
    a = reset_log_pool();
    memcpy((void *)(uintptr_t)a, original, C);
    o2n_zram_track(&z, a, C);
    card.raw_pressure = true;
    for (unsigned i = 0; i < O2N_CARD_BATCH; i++) {
        card.raw_id[i] = 4;
    }
    assert(o2n_zram_save(&z, &g, a, 2, &ops) == O2N_RECLAIM_NOT_ZERO);
    assert(!z.skips && !z.repeats && o2n_zram_eligible(&z, a, 2));
    for (unsigned i = 0; i < O2N_CARD_BATCH; i++) {
        card.raw_id[i] = 0;
    }
    assert(o2n_zram_save(&z, &g, a, 2, &ops) == O2N_RECLAIM_DONE);
    assert(z.chunks == 1 && pages[0].bytes == UINT16_MAX);

    a = reset_log_pool();
    card.raw_pressure = true;
    save(a);
    assert(o2n_zram_card_begin(&z, 2, true, 1));
    o2n_zram_card_finish(&z, false);
    assert(card.disabled && !card.log.taken);
    assert(!o2n_zram_back(&z, &g, a, C, back));
    assert(!memcmp((void *)(uintptr_t)a, original, C));
}

static void log_slots_and_warm_order(void)
{
    uint64_t a = reset_log_pool(), b = a + C, d = b + C;
    save(a);
    save(b);
    save(d);
    assert(o2n_zram_card_begin(&z, 1, true, O2N_CARD_BATCH) && card.write_count == 3);
    assert(card.log.taken == 3 && card.log.head == 3);
    for (unsigned i = 0; i < 3; i++) {
        assert(card.writes[i].slot == i && card.writes[i].id == i + 1);
    }
    /* Removal and same-address reuse invalidate one result. A pending pin
       makes another unpublishable. Both slots remain reserved until finish. */
    o2n_zram_remove(&z, b, C);
    assert(o2n_gb_forget(&g, b, C) == C);
    save(b);
    o2n_zram_pin(&z, d, C);
    assert(card.log.taken == 3 && !card.writes[1].id);
    assert(!o2n_zram_card_begin(&z, 1, true, O2N_CARD_BATCH));
    spill();
    assert(card.log.taken == 1 && card.spilled_chunks == 1 && z.chunks == 3);
    assert(o2n_cardlog_is_taken(&card.log, 0));
    assert(!o2n_cardlog_is_taken(&card.log, 1) && !o2n_cardlog_is_taken(&card.log, 2));
    assert(o2n_zram_card_request(&z, a));
    O2nCardRead r;
    assert(o2n_card_read_begin(&z, &r, 0) && r.slot == 0);
    read_finish(&r, false);
    assert(!o2n_zram_back(&z, &g, a, C, back) && !card.log.taken);
    assert(!memcmp((const void *)(uintptr_t)a, original, C));
    o2n_zram_remove(&z, b, C);
    assert(o2n_gb_forget(&g, b, C) == C);
    save_at(a, 40); /* Quick refault, already past the mandatory cooldown. */
    save_at(b, 40);
    assert(card.spill[1].first == 1 && card.spill[0].first == 2);
    assert(o2n_zram_card_begin(&z, 40, true, O2N_CARD_BATCH));
    assert(card.write_count == 1 && card.writes[0].id == 2 && card.writes[0].slot == 3);
    spill();
    assert(o2n_zram_card_begin(&z, 40, true, O2N_CARD_BATCH));
    assert(card.writes[0].id == 1 && card.writes[0].slot == 4);
    o2n_zram_card_finish(&z, false);
    assert(card.log.taken == 1 && o2n_cardlog_is_taken(&card.log, 3));
    assert(card.disabled && card.card_io_errors == 1 && pages[0].slab < O2N_ZRAM_SLABS);

    a = reset_log_pool();
    card.warm_off = true;
    save(a);
    assert(!o2n_zram_back(&z, &g, a, C, back));
    save_at(a, 40);
    assert(!card.spill[1].first && card.spill[0].first == 1);
}

static uint32_t card_now;

static uint32_t card_seconds(void)
{
    return card_now;
}

static void timed_fault(uint64_t a)
{
    assert(!o2n_zram_restore(&z, a, card_now, true));
    assert(o2n_gb_forget(&g, a, C) == C);
}

static void wrapped_timestamps(void)
{
    uint64_t a = reset_log_pool();
    z.seconds = card_seconds;
    z.hot_backoff = true;
    card_now = 65534;
    save_at(a, card_now);
    card_now += 65536 + 4;
    assert(o2n_zram_card_begin(&z, card_now, false, 1));
    card.writes[0].id = 0;
    o2n_zram_card_finish(&z, true);
    timed_fault(a);
    assert(!z.fast_refaults_5s && !z.fast_refaults_30s && !links[0].refault);
    card_now += 38;
    save_at(a, card_now);
    assert(card.spill[0].first == 1 && !card.spill[1].first);

    a = reset_log_pool();
    z.seconds = card_seconds;
    card_now = 65534;
    save_at(a, card_now);
    card_now += 4;
    timed_fault(a);
    assert(z.fast_refaults_5s == 1 && z.fast_refaults_30s == 1 && links[0].refault);
    card_now += 38;
    save_at(a, card_now);
    assert(!card.spill[0].first && card.spill[1].first == 1);
    card_now += 4;
    timed_fault(a);
    assert(links[0].refault);
    card_now += 65536 + 70;
    save_at(a, card_now);
    assert(card.spill[0].first == 1 && !card.spill[1].first);
}

#ifdef O2N_TEST_THREADS
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
static O2nZram *const test_pool = &z;
#define g_o2n_zram (*test_pool)
#define R_SUCCEEDED(x) ((x) == 0)
#define O2N_ERR(...) ((void)0)
typedef uint64_t u64;
typedef int64_t s64;
enum { FsReadOption_None = 0, O2N_WAIT_PRESSURE = 17 };
static struct { int file; uint64_t below; bool audit, open; } g_card = {.below = MIB, .open = true};
static bool g_writer_live = true, g_reader_live = true, g_writer_stop, g_pack_early;
static uint32_t g_writer_busy, g_card_io;
static uint64_t g_card_start, g_card_last_ns, g_card_done, g_card_freed;
static atomic_int blocked, resume_io, owner;
static bool card_owner(void) { return !atomic_exchange(&owner, 1); }
static void o2n_phys_released(void) { atomic_store(&owner, 0); }
static bool card_take_owner(const bool *stop)
{
    while (!__atomic_load_n(stop, __ATOMIC_ACQUIRE)) {
        if (card_owner()) return true;
        sched_yield();
    }
    return false;
}
static uint64_t test_tick = 1;
static void svcSleepThread(int n)
{
    test_tick += (uint64_t)n * 12 / 625;
    sched_yield();
}
static void card_wait(uint32_t *seq, uint32_t expected, s64 timeout)
{
    (void)timeout;
    if (__atomic_load_n(seq, __ATOMIC_ACQUIRE) == expected) sched_yield();
}
#define armGetSystemTick() test_tick
#define armTicksToNs(x) ((x) * 625 / 12)
#define o2n_zram_seconds() 1
typedef pthread_mutex_t Mutex;
static void mutexLock(Mutex *m) { assert(!pthread_mutex_lock(m)); }
static void mutexUnlock(Mutex *m) { assert(!pthread_mutex_unlock(m)); }
static uint8_t unflushed[sizeof(disk)];
static unsigned reads, flushes, writes, last_write_size, fail_write;
static bool fail_flush, pause_flush;
static atomic_int flush_blocked, resume_flush;
static int fsFileWrite(int *f, s64 pos, const void *buf, unsigned n, int opt)
{
    assert(f && pos >= 0 && (uint64_t)pos + n <= sizeof(disk) && !opt && !atomic_load(&owner));
    atomic_store(&blocked, 1);
    while (!atomic_load(&resume_io)) sched_yield();
    memcpy((uint8_t *)unflushed + pos, buf, n);
    last_write_size = n;
    return ++writes == fail_write;
}
static int fsFileFlush(int *f)
{
    assert(f && !atomic_load(&owner));
    flushes++;
    if (pause_flush) {
        atomic_store(&flush_blocked, 1);
        while (!atomic_load(&resume_flush)) sched_yield();
    }
    if (fail_flush) return 1;
    memcpy(disk, unflushed, sizeof(disk));
    return 0;
}
static int fsFileRead(int *f, s64 pos, void *buf, unsigned n, int opt, u64 *got)
{
    assert(f && pos >= 0 && (uint64_t)pos + n <= sizeof(disk) && !opt);
    reads++;
    memcpy(buf, (uint8_t *)disk + pos, n);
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
static void *write_thread(void *p) { (void)p; card_write_loop(); return NULL; }
static void slow_io(void)
{
    pthread_t thread;
    assert(!pthread_mutex_init(&g_card_file_lock, NULL));
    g_card.open = false;
    assert(!card_read_slot(&card, 0, card.input, 1, 0));
    assert(!card_write_pieces(&card, 0, card.input, 1));
    g_card.open = true;
    assert(!card_read_slot(NULL, 0, card.input, 1, 0));
    assert(!card_read_slot(&card, 0, NULL, 1, 0));
    assert(!card_write_pieces(&card, 0, NULL, 1));
    assert(!card_tick(true, 64 * MIB, false, false) && g_writer_busy && g_card_urgent);
    assert(!pthread_create(&thread, NULL, write_thread, NULL));
    while (!atomic_load(&blocked)) sched_yield();
    assert(!card_tick(false, 32 * MIB, false, false) && !g_card_urgent);
    assert(!card_tick(false, 32 * MIB, true, false) && g_card_urgent);
    for (int i = 0; i < 10000; i++) assert(!card_tick(true, 0, false, false));
    assert(z.payload && !card.spilled_chunks && card.free_slot == 1);
    __atomic_store_n(&card.demand_count, 1, __ATOMIC_RELEASE);
    assert(card_tick(true, 0, false, false));
    __atomic_store_n(&card.demand_count, 0, __ATOMIC_RELEASE);
    atomic_store(&resume_io, 1);
    while (__atomic_load_n(&g_writer_busy, __ATOMIC_ACQUIRE)) sched_yield();
    __atomic_store_n(&g_writer_stop, true, __ATOMIC_RELEASE);
    assert(!pthread_join(thread, NULL) && card.spilled_chunks == 1);
    assert(!reads && flushes == 1 && !g_card_dirty);
    assert(card_read_slot(&card, 0, card.input, card.writes[0].bytes, card.crc_or_next[0]));
    assert(reads == 1 && flushes == 1 && !g_card_dirty);

    g_writer_stop = false;
    g_card.audit = true;
    assert(!card_tick(true, 64 * MIB, false, false) && g_writer_busy && card.writes[0].id == 1);
    assert(!pthread_create(&thread, NULL, write_thread, NULL));
    while (__atomic_load_n(&g_writer_busy, __ATOMIC_ACQUIRE)) sched_yield();
    __atomic_store_n(&g_writer_stop, true, __ATOMIC_RELEASE);
    assert(!pthread_join(thread, NULL) && card.spilled_chunks == 2);
    assert(reads == 2 && flushes == 2 && !g_card_dirty);
    g_card.audit = false;
}

static void *queue_producer(void *arg)
{
    unsigned i = *(unsigned *)arg;
    while (!card_owner()) sched_yield();
    assert(o2n_zram_card_request(&z, z.base + (i % O2N_CARD_DEMANDS) * C));
    o2n_phys_released();
    return NULL;
}

static void concurrent_demands(void)
{
    prepare_queue();
    pthread_t threads[2 * O2N_CARD_DEMANDS];
    unsigned ids[2 * O2N_CARD_DEMANDS];
    for (unsigned i = 0; i < 2 * O2N_CARD_DEMANDS; i++) {
        ids[i] = i;
        assert(!pthread_create(&threads[i], NULL, queue_producer, &ids[i]));
    }
    for (unsigned i = 0; i < 2 * O2N_CARD_DEMANDS; i++) {
        assert(!pthread_join(threads[i], NULL));
    }
    assert(card.demand_count == O2N_CARD_DEMANDS && card.merged == O2N_CARD_DEMANDS && !card.full);
    unsigned seen = 0;
    for (unsigned i = 0; i < O2N_CARD_DEMANDS; i++) {
        O2nCardRead r;
        assert(o2n_card_read_begin(&z, &r, O2N_CARD_DEMANDS + 2) && r.demand);
        assert(r.id >= 1 && r.id <= O2N_CARD_DEMANDS && !(seen & (1u << r.id)));
        seen |= 1u << r.id;
        o2n_card_read_finish(&z, &r, true);
    }
    assert(!o2n_card_pending(&card));
}

static void log_writer_io(void)
{
    uint64_t a = reset_log_pool();
    save(a);
    save(a + C);
    g_writer_stop = false;
    g_card.audit = true;
    unsigned before_writes = writes, before_reads = reads, before_flushes = flushes;
    assert(!card_tick(false, 96ull << 20, false, true) && g_writer_busy && card.write_count == 2);
    unsigned span = C + card.writes[1].bytes;
    pthread_t thread;
    assert(!pthread_create(&thread, NULL, write_thread, NULL));
    while (__atomic_load_n(&g_writer_busy, __ATOMIC_ACQUIRE)) sched_yield();
    __atomic_store_n(&g_writer_stop, true, __ATOMIC_RELEASE);
    assert(!pthread_join(thread, NULL));
    assert(writes == before_writes + 1 && last_write_size == span);
    assert(reads == before_reads + 2 && flushes == before_flushes + 1 && !g_card_dirty);
    assert(card.spilled_chunks == 2 && card.log.taken == 2 && !z.payload);
    for (unsigned i = card.writes[0].bytes; i < C; i++) {
        assert(!disk[i]);
    }

    save(a + 2 * C);
    save(a + 3 * C);
    g_writer_stop = false;
    g_card.audit = false;
    g_card_piece = C;
    fail_write = writes + 2; /* A torn run changes neither RAM record. */
    assert(!card_tick(true, 0, false, false) && g_writer_busy && card.write_count == 2);
    assert(!pthread_create(&thread, NULL, write_thread, NULL));
    while (__atomic_load_n(&g_writer_busy, __ATOMIC_ACQUIRE)) sched_yield();
    __atomic_store_n(&g_writer_stop, true, __ATOMIC_RELEASE);
    assert(!pthread_join(thread, NULL));
    assert(writes == fail_write && card.disabled && card.card_io_errors == 1);
    assert(card.spilled_chunks == 2 && card.log.taken == 2 && z.payload);
    assert(!o2n_cardlog_is_taken(&card.log, 2) && !o2n_cardlog_is_taken(&card.log, 3));
    assert(flushes == before_flushes + 2 && !g_card_dirty);
    assert(card_read_slot(&card, 0, card.input, card.writes[0].bytes, card.crc_or_next[0]));
    assert(!card_read_slot(&card, 0, card.input, card.writes[0].bytes, card.crc_or_next[0] ^ 1u));
    g_card_piece = 0;
}

static void raw_writer_io(void)
{
    uint64_t a = reset_log_pool();
    card.raw_pressure = true;
    save(a);
    g_writer_stop = false;
    fail_flush = pause_flush = false;
    g_card.audit = true;
    /* Emergency staging must drain even above the ordinary spill threshold. */
    assert(!card_tick(false, 12 * MIB, false, false) && g_writer_busy);
    pthread_t thread;
    assert(!pthread_create(&thread, NULL, write_thread, NULL));
    while (__atomic_load_n(&g_writer_busy, __ATOMIC_ACQUIRE)) sched_yield();
    __atomic_store_n(&g_writer_stop, true, __ATOMIC_RELEASE);
    assert(!pthread_join(thread, NULL));
    assert(card.raw_spilled == 1 && !g_card_dirty && last_write_size == C);
    assert(card_read_slot(&card, 0, card.input, C, card.crc_or_next[0]));
    assert(!memcmp(card.input, original, C));
    disk[C - 1] ^= 1;
    assert(!card_read_slot(&card, 0, card.input, C, card.crc_or_next[0]));
    g_card.audit = false;
}

static void flush_failure_keeps_ram(void)
{
    uint64_t a = reset_log_pool();
    save(a);
    save(a + C);
    uint64_t payload = z.payload;
    g_writer_stop = false;
    unsigned before_flushes = flushes, before_reads = reads;
    fail_flush = pause_flush = true;
    pthread_t thread;
    assert(!card_tick(true, 0, false, false) && g_writer_busy && card.write_count == 2);
    assert(!pthread_create(&thread, NULL, write_thread, NULL));
    for (;;) {
        bool busy = __atomic_load_n(&g_writer_busy, __ATOMIC_ACQUIRE) != 0;
        if (atomic_load(&flush_blocked)) {
            break;
        }
        assert(busy);
        sched_yield();
    }
    assert(card.log.taken == 2 && !card.spilled_chunks && z.payload == payload);
    atomic_store(&resume_flush, 1);
    while (__atomic_load_n(&g_writer_busy, __ATOMIC_ACQUIRE)) sched_yield();
    __atomic_store_n(&g_writer_stop, true, __ATOMIC_RELEASE);
    assert(!pthread_join(thread, NULL));
    assert(flushes == before_flushes + 2 && reads == before_reads);
    assert(card.disabled && card.card_io_errors == 1 && !card.write_count && !card.log.taken);
    assert(!card.spilled_chunks && !card.card_bytes && z.payload == payload && z.chunks == 2);
    for (unsigned i = 0; i < 2; i++) {
        uint64_t addr = a + i * C;
        assert(pages[i].slab < O2N_ZRAM_SLABS && o2n_gb_is_out(&g, addr));
        assert(!o2n_zram_back(&z, &g, addr, C, back));
        assert(!memcmp((const void *)(uintptr_t)addr, original, C));
    }
    assert(g_card_flushes + g_card_flush_errors == flushes);
    assert(!pthread_mutex_destroy(&g_card_file_lock));
}

static void yield_to_reads(void)
{
    g_writer_stop = false;
    g_o2n_cardq.readers = 1;
    uint64_t before = g_o2n_cardq.pause_ticks;
    uint64_t run_ns = 0;
    g_card_urgent = true;
    card_yield_to_reads(&run_ns);
    g_card_urgent = false;
    test_commit.oom_want = O2N_WAIT_PRESSURE;
    card_yield_to_reads(&run_ns);
    test_commit.oom_want = 0;
    g_writer_stop = true;
    card_yield_to_reads(&run_ns);
    assert(!run_ns && g_o2n_cardq.pause_ticks == before);
    g_writer_stop = false;
    card_yield_to_reads(&run_ns);
    assert(run_ns == O2N_CARDQ_PAUSE_NS);
    assert(armTicksToNs(g_o2n_cardq.pause_ticks - before) == run_ns);
    before = g_o2n_cardq.pause_ticks;
    run_ns = O2N_CARDQ_RUN_PAUSE_NS;
    card_yield_to_reads(&run_ns);
    assert(g_o2n_cardq.pause_ticks == before && g_o2n_cardq.pause_cut == 4);
}
#endif

int main(int argc, char **argv)
{
    assert(argc == 2);
    config(argv[1]);
    pressure_spill();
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
    o2n_zram_card_init_layout(&z, &card, links, 1, O2N_CARD_LAYOUT_SCATTER);
    save(b);
    save(a);
    z.hot_backoff = true;
    assert(!o2n_zram_card_begin(&z, 15, false, 1));
    z.recent[1].stamp = 10;
    assert(o2n_zram_card_begin(&z, 16, false, 1) && card.writes[0].id == 1);
    card.writes[0].id = 0; /* Cancel this probe and leave FIFO order intact. */
    o2n_zram_card_finish(&z, true);
    assert(card.spill[0].first == 2 && card.spill[0].last == 1);
    z.recent[1].stamp = 1;
#ifdef O2N_TEST_THREADS
    slow_io();
#else
    assert(o2n_zram_card_begin(&z, 1, true, 1) && card.writes[0].id == 2);
    spill();
    assert(o2n_zram_card_begin(&z, 1, true, 1) && card.writes[0].id == 1);
    spill();
#endif
    assert(z.slabs == O2N_ZRAM_SLAB && z.spares == 1);
    assert(!z.payload && z.chunks == 2 && card.spilled_chunks == 2);
    assert(card.card_bytes && o2n_gb_is_out(&g, b));
    assert(back(b, true) == O2N_COMMIT_RC_LIMIT);
    O2nCardRead r;
    assert(card.demand_count == 1 && o2n_card_read_begin(&z, &r, 0) && r.id == 2);
    assert(!o2n_card_read_begin(&z, &r, 0));
    memcpy(card.input, disk + r.slot * card.slot_bytes, r.bytes);
    o2n_card_read_finish(&z, &r, true);
    assert(!o2n_card_pending(&card) && !card.read_id);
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
    assert(o2n_zram_card_begin(&z, 1, true, 1) && card.writes[0].slot == 0);
    o2n_zram_remove(&z, d, C);
    assert(o2n_gb_forget(&g, d, C) == C);
    save(d);
    assert(!o2n_zram_card_begin(&z, 1, true, 1) && card.write_count && !card.writes[0].id);
    spill();
    assert(z.payload && card.spilled_chunks == 2);
    /* Pinning the oldest while I/O is in flight keeps its RAM copy and
       makes the next oldest available immediately. */
    uint64_t e = a + 3 * C;
    save(e);
    assert(o2n_zram_card_begin(&z, 1, true, 1) && card.writes[0].id == 3);
    o2n_zram_pin(&z, d, C);
    spill();
    assert(card.spilled_chunks == 2 && card.spill[0].first == 4);
    assert(o2n_zram_card_begin(&z, 1, true, 1) && card.writes[0].id == 4);
    o2n_zram_card_finish(&z, false);
    assert(card.disabled && card.card_io_errors == 1 && !o2n_zram_card_begin(&z, 1, true, 1));
    assert(!o2n_zram_back(&z, &g, e, C, back));
    assert(!memcmp((void *)(uintptr_t)e, original, C));
    assert(!o2n_zram_back(&z, &g, d, C, back));
    assert(!memcmp((void *)(uintptr_t)d, original, C));

    /* Writes stay disabled, existing slots remain readable. Bad CRC never
       publishes a mapping or clears the out bit. */
    assert(o2n_zram_back(&z, &g, a, C, back) == O2N_COMMIT_RC_LIMIT);
    assert(o2n_card_read_begin(&z, &r, 0) && r.id == 1);
    read_finish(&r, true);
    assert(card.card_io_errors == 2 && o2n_gb_is_out(&g, a));
    assert(o2n_zram_back(&z, &g, a, C, back) == O2N_COMMIT_RC_LIMIT);
    assert(o2n_card_read_begin(&z, &r, 0));
    read_finish(&r, false);
    assert(!o2n_zram_back(&z, &g, a, C, back));
    assert(!memcmp((void *)(uintptr_t)a, original, C));
    assert(!card.card_bytes && !z.chunks && !g.out && card.staged_back == 2);

    /* Fresh run. Retiring the page during a read must not clear another
       pending request or publish the stale bytes for a reused address. */
    memset(&card, 0, sizeof(card));
    memset(pages, 0, sizeof(pages));
    o2n_zram_card_init_layout(&z, &card, links, 1, O2N_CARD_LAYOUT_SCATTER);
    save(a);
    save(b);
    for (unsigned i = 0; i < 2; i++) {
        assert(o2n_zram_card_begin(&z, 1, true, 1));
        spill();
    }
    assert(o2n_zram_card_request(&z, a) && !o2n_zram_card_begin(&z, 1, true, 1));
    assert(o2n_card_read_begin(&z, &r, 2) && r.demand && r.id == 1);
    o2n_zram_remove(&z, a, C);
    assert(o2n_gb_forget(&g, a, C) == C);
    save(a);
    assert(o2n_zram_card_begin(&z, 1, true, 1) && card.writes[0].slot == r.slot);
    spill();
    assert(o2n_zram_card_request(&z, a) && o2n_zram_card_request(&z, b));
    assert(!o2n_card_read_finish(&z, &r, true));
    assert(!card.staged_back && card.demand_count == 2);
    assert(o2n_card_read_begin(&z, &r, 0) && r.id == 1);
    read_finish(&r, false);
    assert(!o2n_zram_back(&z, &g, a, C, back) && card.demand_count == 1);
    assert(o2n_card_read_begin(&z, &r, 0) && r.id == 2);
    read_finish(&r, false);
    assert(!o2n_zram_back(&z, &g, b, C, back));
    assert(!card.card_bytes && !z.chunks && !g.out);
    memset(&card, 0, sizeof(card));
    memset(pages, 0, sizeof(pages));
    o2n_zram_card_init_layout(&z, &card, links, 1, O2N_CARD_LAYOUT_SCATTER);
    save(a);
    save(b);
    for (unsigned i = 0; i < 2; i++) {
        assert(o2n_zram_card_begin(&z, 1, true, 1));
        spill();
    }
    assert(!o2n_card_read_begin(&z, &r, 5));
    assert(o2n_zram_card_request(&z, a) && o2n_card_read_begin(&z, &r, 0));
    o2n_card_read_finish(&z, &r, false);
    assert(card.card_io_errors == 1 && card.disabled && !card.staged_back && !o2n_card_pending(&card));
    assert(o2n_gb_is_out(&g, a));
    card.disabled = false; /* resume the independent speculation test */
    assert(o2n_card_read_begin(&z, &r, 1));
    assert(o2n_zram_card_request(&z, b) && o2n_zram_card_request(&z, b));
    o2n_card_read_finish(&z, &r, true);
    assert(card.merged == 1 && card.rejected == 1 && card.demand_count == 1);
    assert(o2n_card_read_begin(&z, &r, 1) && r.id == 2);
    o2n_zram_remove(&z, b, C);
    assert(o2n_gb_forget(&g, b, C) == C);
    o2n_card_read_finish(&z, &r, true);
    assert(!card.staged_back && !o2n_card_pending(&card));
    assert(o2n_card_read_begin(&z, &r, 1));
    memcpy(card.input, disk + r.slot * card.slot_bytes, r.bytes);
    o2n_card_read_finish(&z, &r, true);
    assert(card.prefetched == 1 && !o2n_zram_back(&z, &g, a, C, back));
    assert(card.hits == 1 && !memcmp((void *)(uintptr_t)a, original, C));
    {
        O2nCardAhead tr = {0};
        assert(o2n_card_ahead_next(&tr, 10, 100, false, 32ull << 20) == 0);
        assert(o2n_card_ahead_next(&tr, 50, 100, false, 32ull << 20) == 0);
        assert(o2n_card_ahead_next(&tr, 11, 100, false, 32ull << 20) == 12);
        assert(o2n_card_ahead_next(&tr, 51, 100, false, 32ull << 20) == 52);
        assert(o2n_card_ahead_next(&tr, 12, 100, true, 32ull << 20) == 0);
        assert(o2n_card_ahead_next(&tr, 13, 100, false, 8ull << 20) == 0);
        assert(o2n_card_ahead_next(&tr, 14, 100, false, 16ull << 20) == 15);
    }
    queue_capacity();
    log_slots_and_warm_order();
    wrapped_timestamps();
#ifdef O2N_TEST_THREADS
    concurrent_demands();
    log_writer_io();
    yield_to_reads();
    flush_failure_keeps_ram();
#endif
    raw_round_trip();
#ifdef O2N_TEST_THREADS
    assert(!pthread_mutex_init(&g_card_file_lock, NULL));
    raw_writer_io();
    assert(!pthread_mutex_destroy(&g_card_file_lock));
#endif
    return 0;
}
