#include "o2n/codec.h"
/* Link test_zram_pool's sources and test_oom_reserve's config sources.
   Pass a temporary game.ini path as the sole argument. */
#include "o2n/cardwhen.h"
#include "o2n/config.h"
#include "o2n/zram_pool.h"
#include "o2n/ztail.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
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
static uint8_t heap[(O2N_CARD_BATCH + O2N_CARD_RAW_EXTRA + 1) * C];
static uint8_t arena[2 * O2N_ZRAM_SLAB], original[C];
static uint8_t disk[2 * MIB];

static void parse(const char *path, const char *keys, unsigned bad)
{
    FILE *f = fopen(path, "wb");
    assert(f && fprintf(f, "title_id = 1\n%s", keys) > 0 && !fclose(f));
    assert(o2n_game_info_load(&game, path) && game.resilience_bad_line == bad);
}

static void config(const char *path)
{
    parse(path, "", 0);
    assert(!game.memory_pack_card_mib && !game.memory_pack_card_heap);
    parse(path, "memory_pack_card_heap = on\n", 0);
    assert(game.memory_pack_card_heap);
    parse(path, "memory_pack_card_heap = invalid\n", 2);
    assert(game.memory_pack_card_piece_kib == 128 && game.shader_code_ahead == 2 &&
           game.shader_code_small && !game.queue_scratch_kib);
    assert(game.log_write_ms == 1000 && game.log_sync_ms == 2000);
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
    parse(path, "memory_pack_card_mib = 768\n", 0);
    assert(game.memory_pack_card_mib == 768);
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
    return a >= z.base && a - z.base < z.count * C && n == C;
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
        assert((uint64_t)w->slot * o2n_card_stride(&card) + w->bytes <= sizeof(disk));
        const uint8_t *src = card.buffer + i * card.slot_bytes;
        memcpy(disk + w->slot * o2n_card_stride(&card), src, w->bytes);
        w->crc = o2n_zram_card_crc(src, w->bytes);
    }
    o2n_zram_card_finish(&z, true);
}

static void read_finish(const O2nCardRead *r, bool corrupt)
{
    memcpy(card.input, disk + r->slot * o2n_card_stride(&card), r->bytes);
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
    assert(!o2n_zram_recent_restore(&z, 0, 10, UINT64_MAX));
    links[0].restored = true;
    links[0].stamp = 10;
    assert(o2n_zram_recent_restore(&z, 0, 21, (192ull << 20) + 1));
    assert(!o2n_zram_recent_restore(&z, 0, 22, UINT64_MAX));
    assert(!o2n_zram_recent_restore(&z, z.count, 10, UINT64_MAX));
    assert(!o2n_zram_recent_restore(&z, 0, 10, 192ull << 20));
    assert(!o2n_zram_recent_restore(&z, 0, 10, 127ull << 20));
    links[0].restored = false;
    links[0].stamp = 0;
    return a;
}

static void finalized_pool(void)
{
    static O2nGbKeep keep;
    static const O2nReclaimOps ops = {plain, protect, clear, zero};
    uint64_t a = reset_log_pool(), noted = 0, reused = 0;
    keep.bits = &noted;
    keep.reused = &reused;
    memcpy((void *)(uintptr_t)a, original, C);
    o2n_zram_track(&z, a, C);
    assert(o2n_gb_keep(&keep, &g, a, C, o2n_gb_hash) == C);
    o2n_zram_pin_pool(&z, a, C);
    o2n_zram_pin(&z, a, C);
    o2n_zram_pin_pool(&z, a, C);
    assert(o2n_zram_device_pinned(&z, a, C));
    assert(!o2n_zram_retire_pool_pin(&z, a) && o2n_zram_pinned(&z, a));
    o2n_zram_pin(&z, a + 2 * C, 1);
    assert(o2n_zram_device_pinned(&z, a + 2 * C - 1, 2));
    assert(!o2n_zram_device_pinned(&z, a + C, C));
    assert(o2n_zram_save_kept(&z, &g, &keep, a, 20, &ops) == O2N_RECLAIM_BUSY);
    o2n_zram_remove(&z, a, C);
    o2n_zram_track(&z, a, C);
    o2n_zram_pin_pool(&z, a, C);
    assert(!o2n_zram_device_pinned(&z, a, C));
    z.publishing_pools = 1;
    assert(o2n_zram_save_kept(&z, &g, &keep, a, 20, &ops) == O2N_RECLAIM_BUSY);
    z.publishing_pools = 0;
    reused = 1;
    assert(o2n_zram_save_kept(&z, &g, &keep, a, 20, &ops) == O2N_RECLAIM_BUSY);
    reused = 0;
    noted = 0;
    assert(o2n_zram_save_kept(&z, &g, &keep, a, 20, &ops) == O2N_RECLAIM_BUSY);
    noted = 1;
    assert(o2n_zram_pinned(&z, a));
    assert(o2n_zram_save_kept(&z, &g, &keep, a, 20, &ops) == O2N_RECLAIM_DONE);
    assert(o2n_zram_out(&z, a) && !o2n_gb_is_lost(&keep, &g, a));
    o2n_gb_keep_remove(&keep, &g, 0);
    assert(!o2n_zram_back(&z, &g, a, C, back));
    assert(!memcmp((void *)(uintptr_t)a, original, C));
}

static uint64_t release_heap(uint32_t rec)
{
    assert(rec == 1);
    return 4096;
}

static void heap_spill(void)
{
    reset_log_pool();
    uint32_t record = 1;
    uint64_t was = 0, tag = 0;
    uint8_t age = 0, store[4096] = {3, 0, 1, 2, 3};
    O2nHeapCard *h = &card.heap;
    h->records = &record;
    h->was = &was;
    h->pool_tags = &tag;
    h->age = &age;
    h->pages = h->count = 1;
    h->store = (uintptr_t)store;
    h->release = release_heap;
    assert(!o2n_heap_card_begin(&card, 1) && age == 1);
    assert(!o2n_heap_card_begin(&card, 15));
    assert(o2n_heap_card_begin(&card, 16) && record == 1 && card.log.taken == 1);
    /* The same record and store page can be allocated again during I/O. */
    o2n_heap_card_retire(&card, record);
    store[2] = 9;
    age = 0;
    assert(!o2n_heap_card_finish(&card, true) && record == 1 && !card.log.taken);
    was = 1;
    assert(!o2n_heap_card_begin(&card, 16));
    for (unsigned i = 1; i <= 4; ++i) {
        assert(!o2n_heap_card_begin(&card, 16 + i * 15) && age == i);
    }
    tag = 1;
    assert(!o2n_heap_card_begin(&card, 91) && age == 5);
    tag = 0;
    assert(o2n_heap_card_begin(&card, 106));
    assert(!memcmp(card.buffer, store, 5));
    card.writes[0].crc = o2n_zram_card_crc(card.buffer, 5);
    assert(o2n_heap_card_finish(&card, true) == 4096 && h->spilled == 1);
    assert(o2n_heap_card_record(record) && card.card_bytes == 5 && card.log.taken == 1);
    assert(!o2n_heap_card_fetch(&card, record) && o2n_card_pending(&card));
    assert(!o2n_heap_card_fetch(&card, record) && !o2n_heap_card_begin(&card, 107));
    O2nCardRead read;
    assert(!o2n_card_read_begin(&z, &read, 1));
    uint32_t id = record - O2N_HEAP_CARD_BASE + 1;
    o2n_heap_card_read_done(&card, id, false);
    assert(card.disabled && card.card_io_errors == 1 && !o2n_card_pending(&card) && card.log.taken == 1);
    assert(!o2n_heap_card_fetch(&card, record) && o2n_card_pending(&card));
    memcpy(card.input, card.buffer, 5);
    o2n_heap_card_read_done(&card, id, true);
    uint32_t seq = card.work_seq;
    for (unsigned retry = 0; retry < 10; ++retry) {
        assert(!o2n_card_pending(&card) && !memcmp(o2n_heap_card_fetch(&card, record), store, 5));
        o2n_heap_card_put(&card, record); /* map refusal: keep verified data */
    }
    assert(card.work_seq == seq);
    o2n_heap_card_clear(&card, record);
    assert(!o2n_heap_card_fetch(&card, record) && o2n_card_pending(&card));
    o2n_heap_card_retire(&card, record);
    record = 0;
    assert(!o2n_heap_card_begin(&card, 107) && card.log.taken == 1);
    assert(h->bytes[id - 1] == 5 && card.card_bytes == 5);
    o2n_heap_card_read_done(&card, id, true);
    assert(!o2n_card_pending(&card) && !o2n_heap_card_begin(&card, 107) && !card.log.taken && !card.card_bytes);
    record = 1;
    card.disabled = false; /* isolated write failure case */
    assert(!o2n_heap_card_begin(&card, 65530) && h->next_scan == 65545);
    assert(!o2n_heap_card_begin(&card, 65544));
    assert(o2n_heap_card_begin(&card, 65545));
    assert(!o2n_heap_card_finish(&card, false) && card.disabled && record == 1 && !card.log.taken);
}

static uint64_t release_batch(uint32_t rec)
{
    assert(rec >= 1 && rec <= 4);
    return 4096;
}

static void heap_batch(void)
{
    reset_log_pool();
    uint32_t records[4] = {1, 2, 3, 4};
    uint8_t age[4] = {1, 1, 1, 1}, store[4 * 4096] = {0};
    uint64_t was = 0;
    O2nHeapCard *h = &card.heap;
    for (unsigned i = 0; i < 4; i++) {
        store[i * 4096] = 3;
        store[i * 4096 + 2] = (uint8_t)(i + 1);
    }
    h->records = records;
    h->was = &was;
    h->age = age;
    h->pages = h->count = 4;
    h->store = (uintptr_t)store;
    h->release = release_batch;
    assert(o2n_heap_card_begin(&card, 1) && card.write_count == 4);
    for (unsigned i = 0; i < 4; i++) {
        assert(card.writes[i].slot == i && card.buffer[i * card.slot_bytes + 2] == i + 1);
    }
    o2n_heap_card_retire(&card, records[1]);
    assert(o2n_heap_card_finish(&card, true) == 3 * 4096);
    assert(records[1] == 2 && card.log.taken == 3 && h->spilled == 3 && h->written == 20);
    assert(o2n_heap_card_record(records[0]) && o2n_heap_card_record(records[2]) &&
           o2n_heap_card_record(records[3]));

    reset_log_pool();
    memset(age, 1, sizeof(age));
    for (unsigned i = 0; i < 4; i++) records[i] = i + 1;
    h = &card.heap;
    h->records = records;
    h->was = &was;
    h->age = age;
    h->pages = h->count = 4;
    h->store = (uintptr_t)store;
    h->release = release_batch;
    assert(o2n_heap_card_begin(&card, 1) && card.write_count == 4);
    assert(!o2n_heap_card_finish(&card, false) && card.disabled && !card.log.taken);
    for (unsigned i = 0; i < 4; i++) assert(records[i] == i + 1);
}

static uint64_t release_split(uint32_t rec)
{
    assert(rec == o2n_ztail_encode(1, 17, false));
    return 4096; /* Only the prefix was unmapped. */
}

static void heap_shared(void)
{
    reset_log_pool();
    uint32_t first = o2n_ztail_encode(0, 16, true), second = o2n_ztail_encode(1, 17, false);
    uint32_t records[] = {first, second, 2, O2N_ZREC_BUSY, O2N_ZREC_PROBE};
    uint64_t was = 0, tags[3] = {0, 42, 0};
    uint8_t age[] = {1, 1, 1, 1, 1}, store[3 * 4096] = {0};
    uint8_t *tail = store + 8192;
    tail[0] = 3;
    tail[2] = 55;
    store[0] = 7;
    store[1] = 16;
    store[4095] = 66;
    memset(tail + 512, 77, 9);
    store[4096] = 4;
    O2nHeapCard *h = &card.heap;
    h->records = records;
    h->age = age;
    h->was = &was;
    h->pool_tags = tags;
    h->count = 5;
    h->pages = 3;
    h->store = (uintptr_t)store;
    h->release = release_split;
    assert(o2n_heap_card_begin(&card, 1) && card.write_count == 2);
    assert(card.writes[0].bytes == 5 && !memcmp(card.buffer, tail, 5));
    assert(card.writes[1].bytes == 4105 && !memcmp(card.buffer + C, store, 4096));
    assert(!memcmp(card.buffer + C + 4096, tail + 512, 9));
    o2n_heap_card_retire(&card, first);
    assert(o2n_heap_card_finish(&card, true) == 4096);
    assert(records[0] == first && o2n_heap_card_record(records[1]) && records[2] == 2);
    assert(h->saved == 4096 && h->spilled == 1);
    assert(!o2n_heap_card_begin(&card, 1));
    assert(o2n_heap_card_begin(&card, 16) && card.write_count == 1);
    assert(!o2n_heap_card_finish(&card, false) && records[0] == first && tail[2] == 55);
}

static uint64_t heap_ticks;
static uint64_t heap_clock(void) { return heap_ticks; }

static void heap_read_queue(void)
{
    prepare_queue();
    card.read_clock = heap_clock;
    heap_ticks = 100;
    bool heap_turn = false;
    O2nCardRead r;
    const uint32_t base = O2N_HEAP_CARD_BASE + 10;
    for (unsigned i = 0; i < O2N_HEAP_STAGES; ++i) {
        card.heap.bytes[10 + i] = 5;
        assert(!o2n_heap_card_fetch(&card, base + i));
        assert(o2n_zram_card_request(&z, z.base + i * C));
    }
    const uint8_t *held = NULL;
    for (unsigned i = 0; i < O2N_HEAP_STAGES; ++i) {
        assert(o2n_card_read_next(&z, &r, 8, &heap_turn) && r.demand && r.id == i + 1);
        assert(o2n_card_read_finish(&z, &r, true));
        assert(o2n_card_read_next(&z, &r, 8, &heap_turn) && r.demand && !r.id);
        assert(r.slot == 10 + i && r.queued_at == 100 && r.bytes == 5);
        card.input[0] = (uint8_t)(i + 1);
        o2n_heap_card_read_done(&card, r.slot + 1, true);
        if (!i) {
            held = o2n_heap_card_fetch(&card, base);
            assert(held && held[0] == 1);
        }
    }
    assert(!o2n_heap_card_fetch(&card, base + 4) && !o2n_card_pending(&card));
    heap_ticks += 384000;
    card.heap.bytes[14] = 5;
    assert(!o2n_heap_card_fetch(&card, base + 4));
    assert(o2n_card_read_next(&z, &r, 8, &heap_turn) && !r.id && r.slot == 14);
    o2n_heap_card_clear(&card, base + 2);
    assert(!o2n_heap_card_fetch(&card, base + 2));
    card.input[0] = 5;
    o2n_heap_card_read_done(&card, r.slot + 1, true);
    const uint8_t *latest = o2n_heap_card_fetch(&card, base + 4);
    assert(latest && latest[0] == 5 && held[0] == 1 && card.heap.read_evictions == 1);
    assert(o2n_heap_card_pending(&card) == 13);
    o2n_heap_card_put(&card, base);
    o2n_heap_card_put(&card, base + 4);
}

static uint32_t deny_slab(uint64_t a, uint64_t n)
{
    return n == O2N_ZRAM_SLAB ? O2N_COMMIT_RC_LIMIT : clear(a, n);
}

static uint32_t policy_deny_slab(uint64_t a, uint64_t n)
{
    if (n == O2N_ZRAM_SLAB) {
        z.slab_denied++;
    }
    return deny_slab(a, n);
}

static void fragmented_swap(void)
{
    uint64_t a = reset_log_pool();
    o2n_zram_card_init(&z, &card, links, 512);
    uint32_t slot, seed = 17;
    /* A large compressed page heads the queue, followed by a small page. */
    memset(original, 0, C);
    for (unsigned i = 0; i < 36 * 1024; i++) {
        seed = seed * 1664525u + 1013904223u;
        original[i] = seed >> 24;
    }
    save(a);
    memset(original, 0x31, C);
    save(a + C);
    assert(pages[0].bytes > C / 2 && pages[1].bytes < C / 2);
    for (unsigned i = 0; i < card.capacity; i++) {
        assert(o2n_card_take_record(&card, 1, &slot) && slot == i);
    }
    for (unsigned i = 0; i < card.capacity; i += 2) {
        o2n_card_free_record(&card, i, 1);
    }
    /* 256 MiB free, no aligned pair. A one-record dispatch must still
       release the small page without overwriting its live neighbour. */
    assert(o2n_zram_card_begin(&z, 30, true, 1));
    assert(card.write_count == 1 && card.writes[0].id == 2 && !(card.writes[0].slot & 1));
    assert(!o2n_card_raw_room(&card));
    uint32_t small = card.writes[0].slot;
    o2n_zram_card_finish(&z, true);
    unsigned pair = small ? 0 : 2;
    o2n_card_free_record(&card, pair + 1, 1);
    assert(o2n_card_raw_room(&card));
    /* Preserve the only pair despite repeated small allocations. */
    for (unsigned i = 0; i < 20000; i++) {
        assert(o2n_card_take_record(&card, 128, &slot) && (slot & ~1u) != pair);
        assert(!(slot & 1) && slot != small && o2n_cardlog_is_taken(&card.log, slot + 1));
        o2n_card_free_record(&card, slot, 128);
    }
    assert(o2n_zram_card_begin(&z, 31, true, 1));
    assert(card.writes[0].id == 1 && card.writes[0].slot == pair);
    o2n_zram_card_finish(&z, true);
    assert(!z.payload && card.log.taken == card.capacity / 2 + 2);
}

static void expanded_raw_staging(void)
{
    enum { SLOTS = O2N_CARD_BATCH + O2N_CARD_RAW_EXTRA };
    static O2nZramPage burst_pages[SLOTS];
    size_t bytes = o2n_zram_card_storage_bytes(SLOTS, O2N_CARD_LAYOUT_LOG);
    O2nZramCardStorage *storage = calloc(1, bytes);
    assert(storage && bytes > o2n_zram_card_bytes(SLOTS));
    O2nZramCard *c = &storage->card;
    uint64_t a = ((uintptr_t)heap + C - 1) & ~(C - 1);
    z = (O2nZram){.base = a, .arena = (uintptr_t)arena, .pages = burst_pages,
                  .count = SLOTS, .map = deny_slab, .unmap = clear};
    bits = 0;
    assert(o2n_gb_init(&g, a, SLOTS * C, &bits));
    o2n_zram_card_init_layout(&z, c, storage->links, 512, O2N_CARD_LAYOUT_LOG);
    assert(o2n_zram_raw_slots(c) == 48 && c->capacity == 16384);
    assert(o2n_card_cold_slots(c) == 36 && O2N_CARD_RAW_RESERVE == 12);
    uint64_t rejected[O2N_RAW_REJECTIONS] = {0};
    O2nRawPressure pressure = {.adaptive = true, .io_valid = true, .thrash = true};
    c->raw_pending = 8;
    c->log.taken = 12288 - 16;
    o2n_card_raw_capacity(c, &pressure);
    assert(!pressure.slots_under_75 && o2n_raw_spill_plan(pressure).quota == 4);
    c->log.taken--;
    o2n_card_raw_capacity(c, &pressure);
    assert(pressure.slots_under_75 && o2n_raw_spill_plan(pressure).quota == 16);
    c->log.taken = 0;
    unsigned pairs = c->log.free_pairs;
    c->log.free_pairs = c->raw_pending;
    o2n_card_raw_capacity(c, &pressure);
    assert(!pressure.has_aligned_pair && o2n_raw_spill_plan(pressure).quota == 4);
    o2n_raw_reject(rejected, o2n_card_raw_stage_reason(c, 16));
    assert(rejected[O2N_RAW_BLOCK_PAIRS] == 1 && rejected[O2N_RAW_CARD] == 1);
    c->log.free_pairs = pairs;
    for (unsigned limit = 8; limit <= 16; limit += 4) {
        c->raw_pending = limit - 1;
        assert(o2n_card_raw_stage_limit(c, limit));
        c->raw_pending++;
        o2n_raw_reject(rejected, o2n_card_raw_stage_reason(c, limit));
    }
    c->raw_pending = 35;
    assert(o2n_card_raw_stage_limit(c, 48));
    c->raw_pending++;
    assert(!o2n_card_raw_stage_limit(c, 48));
    o2n_raw_reject(rejected, o2n_card_raw_stage_reason(c, 16));
    assert(rejected[O2N_RAW_STAGE_FULL] == 1 && rejected[O2N_RAW_PENDING_LIMIT] == 3);
    assert(rejected[O2N_RAW_STAGING] == 4);
    c->raw_pending = 0;
    c->read_clock = queue_clock;
    assert(o2n_card_stride(c) == C / 2);
    uint32_t slot;
    for (unsigned i = 0; i < c->capacity; i++) {
        assert(o2n_card_take_record(c, C / 2, &slot) && slot == i);
    }
    assert(!o2n_card_take_record(c, 1, &slot));
    o2n_card_free_record(c, 16383, 1);
    assert(!o2n_card_take_record(c, C, &slot));
    assert(o2n_card_take_record(c, 1, &slot) && slot == 16383);
    o2n_card_free_record(c, 16383, 1);
    o2n_card_free_record(c, 16382, 1);
    assert(o2n_card_take_record(c, C, &slot) && slot == 16382);
    assert((uint64_t)slot * o2n_card_stride(c) + C == 512 * MIB);
    o2n_cardlog_free(&c->log, 0, c->capacity);
    for (unsigned i = 0; i < SLOTS; i++) {
        memset(original, i + 1, C);
        save(a + i * C);
        assert(c->raw_pending == i + 1);
        assert(o2n_zram_raw_flush_due(c) == (i + 1 >= SLOTS / 2));
        if (i + 1 == SLOTS / 2) {
            c->demand_count = 1;
            assert(!o2n_zram_raw_flush_due(c));
            assert(!o2n_zram_card_begin(&z, 1, true, O2N_CARD_BATCH));
            c->demand_count = 0;
            assert(o2n_zram_card_begin(&z, 1, true, O2N_CARD_BATCH));
            assert(c->write_count == O2N_CARD_BATCH);
        }
    }
    /* The first write is still in flight. All 48 source copies are live. */
    assert(!z.store_failures && c->fallback_chunks == SLOTS && c->raw_pending == SLOTS);
    uint64_t last = a + (SLOTS - 1) * C;
    assert(c->raw_stamp[SLOTS - 1]);
    assert(!o2n_zram_back(&z, &g, last, C, back));
    assert(!c->raw_stamp[SLOTS - 1] && c->raw_stamp[0]);
    assert(!memcmp((void *)(uintptr_t)last, original, C) && c->raw_pending == SLOTS - 1);
    /* Restore and replace the first page while its old write is in flight.
       The writer owns a snapshot. Its completion must not publish over
       the new payload, even though the address and size match. */
    assert(!o2n_zram_back(&z, &g, a, C, back));
    memset(original, 1, C);
    assert(!memcmp((void *)(uintptr_t)a, original, C));
    memset(original, 0xa5, C);
    save_at(a, 40); /* Past the refault cooldown. */
    assert(!c->writes[0].id && c->raw_pending == SLOTS - 1);
    for (unsigned batch = 0; batch < 3; batch++) {
        for (unsigned i = 0; i < c->write_count; i++) {
            const uint8_t *staged = c->buffer + i * C;
            unsigned id = batch * O2N_CARD_BATCH + i;
            if (!batch) {
                id = i ? i + 1 : 0;
            } else if (batch == 1 && !i) {
                id = 1;
            }
            assert(c->writes[i].id == id);
            memset(original, id == 1 ? 0xa5 : id ? (int)id : 1, C);
            uint8_t decoded[C];
            assert(c->writes[i].bytes <= C / 2);
            assert(o2n_lz4_decompress(staged, c->writes[i].bytes, decoded, C) == C);
            assert(!memcmp(decoded, original, C));
            c->writes[i].crc = o2n_zram_card_crc(staged, c->writes[i].bytes);
        }
        o2n_zram_card_finish(&z, true);
        if (batch < 2) {
            assert(o2n_zram_card_begin(&z, 1, true, O2N_CARD_BATCH));
        }
    }
    assert(!c->raw_pending && !c->raw_spilled && c->spilled_chunks == SLOTS - 1);
    assert(c->log.taken == SLOTS - 1 && !o2n_zram_raw_flush_due(c));
    for (unsigned i = 0; i < SLOTS; i++) {
        assert(!c->raw_stamp[i]);
    }
    O2nCardSample published = o2n_card_sample(&c->residence);
    assert(published.count == SLOTS - 1 && published.mean && published.peak >= published.mean);
    z.card = NULL;
    free(storage);
}

static void slab_fallback_staging(void)
{
    static const O2nReclaimOps ops = {plain, protect, clear, zero};
    uint64_t a = reset_log_pool(), b = a + C;
    o2n_zram_card_init(&z, &card, links, 512);
    assert(card.capacity == 16384);
    memset(original, 0x5a, C);
    memcpy((void *)(uintptr_t)a, original, C);
    memcpy((void *)(uintptr_t)b, original, C);
    o2n_zram_track(&z, a, 2 * C);
    z.map = deny_slab;

    /* The ordinary raw batch is nearly full while disk has room. */
    for (unsigned i = 0; i < O2N_CARD_BATCH - 1; i++) {
        card.raw_id[i] = 4;
    }
    card.raw_pending = O2N_CARD_BATCH - 1;
    assert(o2n_zram_save(&z, &g, a, 1, &ops) == O2N_RECLAIM_DONE);
    assert(card.raw_pending == O2N_CARD_BATCH && card.fallback_chunks == 1);
    assert(!z.slabs && !z.store_failures && !card.log.taken);
    assert(o2n_zram_save(&z, &g, b, 1, &ops) == O2N_RECLAIM_NOT_ZERO);
    assert(z.store_failures == 1 && !card.fallback_denied && !o2n_gb_is_out(&g, b));
    assert(!memcmp((void *)(uintptr_t)b, original, C));

    for (unsigned i = 0; i < O2N_CARD_BATCH - 1; i++) {
        card.raw_id[i] = 0;
    }
    card.raw_pending = 1;
    assert(o2n_zram_card_begin(&z, 2, true, 1));
    spill();
    assert(card.log.taken == 1 && !card.raw_pending);
    assert(o2n_zram_save(&z, &g, b, 2, &ops) == O2N_RECLAIM_DONE);
    assert(card.fallback_chunks == 2 && card.raw_pending == 1);
    assert(!o2n_zram_back(&z, &g, b, C, back));
    assert(!card.raw_pending && !memcmp((void *)(uintptr_t)b, original, C));

    /* Policy denial may use the last isolated slot. Failed publication
       returns exactly that slot and leaves the staged copy restorable. */
    uint32_t first;
    while (card.log.taken < card.capacity) {
        assert(o2n_cardlog_take(&card.log, 32, &first));
    }
    o2n_card_free_record(&card, 16383, 1);
    z.map = policy_deny_slab;
    assert(o2n_zram_save(&z, &g, b, 1000, &ops) == O2N_RECLAIM_DONE);
    assert(z.slab_denied && !z.slabs && card.emergency_chunks == 1);
    assert(o2n_zram_card_begin(&z, 1000, true, 1));
    assert(card.writes[0].slot == 16383 && card.log.taken == card.capacity);
    o2n_zram_card_finish(&z, false);
    assert(card.log.taken == card.capacity - 1 && !o2n_cardlog_is_taken(&card.log, 16383));
    assert(!o2n_zram_back(&z, &g, b, C, back));
    assert(!memcmp((void *)(uintptr_t)b, original, C));
}

static void slab_fallback(void)
{
    static const O2nReclaimOps ops = {plain, protect, clear, zero};
    uint64_t a = reset_log_pool();
    memset(original, 0x5a, C);
    memcpy((void *)(uintptr_t)a, original, C);
    o2n_zram_track(&z, a, C);
    z.map = deny_slab;
    card.log.taken = card.capacity * 3 / 4;
    assert(o2n_zram_save(&z, &g, a, 1, &ops) == O2N_RECLAIM_NOT_ZERO);
    assert(!g.out && !card.raw_pending && !memcmp((void *)(uintptr_t)a, original, C));
    assert(card.fallback_denied == 1);
    o2n_card_raw_mode(&card, 0, false);
    assert(card.raw_emergency);
    o2n_card_raw_mode(&card, 128 * MIB, false);
    assert(!card.raw_emergency);
    o2n_card_raw_mode(&card, O2N_GB_FAULT_RESERVE, true);
    assert(card.raw_emergency);
    card.demand_count = 1;
    assert(o2n_zram_save(&z, &g, a, 2, &ops) == O2N_RECLAIM_NOT_ZERO);
    card.demand_count = 0;
    card.log.taken = card.capacity;
    assert(o2n_zram_save(&z, &g, a, 2, &ops) == O2N_RECLAIM_NOT_ZERO);
    assert(!card.raw_pending && !g.out && card.fallback_denied == 2);
    card.log.taken = 0;
    uint32_t first;
    assert(o2n_cardlog_take(&card.log, 12, &first) == 12 && first == 0);
    assert(o2n_zram_save(&z, &g, a, 2, &ops) == O2N_RECLAIM_DONE);
    assert(card.fallback_chunks == 1 && card.raw_pending == 1 && !z.slabs);
    assert(card.emergency_chunks == 1);
    assert(o2n_zram_card_begin(&z, 2, true, 1));
    o2n_zram_card_finish(&z, false);
    assert(card.disabled && card.log.taken == 12 && card.raw_pending == 1);
    assert(!o2n_zram_back(&z, &g, a, C, back));
    assert(!g.out && !card.raw_pending && !memcmp((void *)(uintptr_t)a, original, C));

    a = reset_log_pool();
    z.map = deny_slab;
    o2n_card_raw_mode(&card, 0, true);
    assert(o2n_cardlog_take(&card.log, 13, &first) == 13);
    save(a);
    assert(card.emergency_chunks == 1 && o2n_zram_card_begin(&z, 2, true, 1));
    spill();
    assert(card.log.taken == 14 && !card.raw_pending);
    assert(back(a, true) == O2N_COMMIT_RC_CARD);
    O2nCardRead r;
    assert(o2n_card_read_begin(&z, &r, 0) && r.demand && r.bytes == C);
    read_finish(&r, false);
    assert(!o2n_zram_back(&z, &g, a, C, back));
    assert(!g.out && card.log.taken == 13 && !memcmp((void *)(uintptr_t)a, original, C));
}

static O2nReclaimResult save_sample(uint64_t a, uint16_t now, uint16_t age, bool same,
                                   uint64_t left, bool urgent, O2nRawSpill *budget)
{
    static const O2nReclaimOps ops = {plain, protect, clear, zero};
    bool raw = o2n_card_raw_pressure(left, 384 * MIB, urgent) && o2n_raw_spill_aged(same, age);
    return o2n_zram_save_hashed(&z, &g, a, now, &ops, o2n_gb_hash((const void *)(uintptr_t)a, C),
                                raw ? budget : NULL);
}

static uint32_t raw_back(uint64_t a, bool fault)
{
    return o2n_zram_restore(&z, a, 21, fault);
}

static void raw_round_trip(void)
{
    uint32_t seed = 17;
    for (unsigned i = 0; i < C; i++) {
        seed = seed * 1664525u + 1013904223u;
        original[i] = seed >> 24;
    }
    uint64_t a = reset_log_pool();
    memcpy((void *)(uintptr_t)a, original, C);
    o2n_zram_track(&z, a, C);
    z.hot_backoff = true;
    O2nRawSpill budget = {.pass_left = O2N_RAW_PASS_CHUNKS};
    assert(o2n_raw_spill_budget(&budget, 19000));
    assert(save_sample(a, 19, 15, true, 384 * MIB, false, &budget) == O2N_RECLAIM_NOT_ZERO);
    assert(z.skips == 1 && !z.chunks && !g.out);
    assert(o2n_zram_sample_eligible(&z, a, 20, true) && !o2n_zram_eligible(&z, a, 20));
    card.disabled = true;
    assert(save_sample(a, 20, 15, true, 250 * MIB, false, &budget) == O2N_RECLAIM_BUSY);
    card.disabled = false;
    assert(save_sample(a, 20, 15, true, 250 * MIB, false, &budget) == O2N_RECLAIM_DONE);
    assert(!z.slabs && z.chunks == 1 && pages[0].bytes == UINT16_MAX);
    assert(o2n_zram_card_begin(&z, 20, true, 1) && card.writes[0].bytes == C);
    spill();
    assert(card.card_bytes == C && card.log.taken == 1);
    assert(card.raw_spilled == 1 && !card.raw_pending);
    assert(raw_back(a, true) == O2N_COMMIT_RC_CARD);
    O2nCardRead r;
    assert(o2n_card_read_begin(&z, &r, 0) && r.demand && r.bytes == C);
    assert(r.crc == o2n_zram_card_crc(original, C));
    read_finish(&r, false);
    card.cache[0][C - 1] ^= 1;
    assert(raw_back(a, true) == UINT32_MAX && g.out);
    card.cache[0][C - 1] ^= 1;
    assert(!raw_back(a, true));
    assert(o2n_gb_forget(&g, a, C) == C);
    assert(!memcmp((void *)(uintptr_t)a, original, C));
    assert(!card.card_bytes && !card.log.taken && !z.chunks && !g.out);

    assert(z.fast_refaults_5s == 1 && z.heat_stats.card_back == 1);
    assert(save_sample(a, 22, 15, true, 0, true, &budget) == O2N_RECLAIM_BUSY);
    assert(o2n_zram_mature_mode(&z, a, 81, true, true));
    assert(save_sample(a, 81, 60, true, 0, true, &budget) == O2N_RECLAIM_NOT_ZERO);
    assert(!card.raw_pending && !g.out);
    assert(o2n_zram_mature_mode(&z, a, 200, false, false));
    assert(save_sample(a, 200, 179, true, 250 * MIB, false, &budget) == O2N_RECLAIM_NOT_ZERO);
    assert(save_sample(a, 201, 180, true, 250 * MIB, false, &budget) == O2N_RECLAIM_DONE);

    /* A backlogged batch leaves the source resident and eligible for a later
       cold retry. A failed writer leaves the staged copy available to fault. */
    a = reset_log_pool();
    memcpy((void *)(uintptr_t)a, original, C);
    o2n_zram_track(&z, a, C);
    for (unsigned i = 0; i < O2N_CARD_BATCH - 1; i++) {
        card.raw_id[i] = 4;
    }
    card.raw_pending = O2N_CARD_BATCH - 1;
    assert(save_sample(a, 20, 15, true, 250 * MIB, false, &budget) == O2N_RECLAIM_NOT_ZERO);
    assert(o2n_zram_sample_eligible(&z, a, 20, true) && !o2n_zram_eligible(&z, a, 20));
    for (unsigned i = 0; i < O2N_CARD_BATCH - 1; i++) {
        card.raw_id[i] = 0;
    }
    card.raw_pending = 0;
    assert(save_sample(a, 20, 15, true, 250 * MIB, false, &budget) == O2N_RECLAIM_DONE);
    assert(z.chunks == 1 && pages[0].bytes == UINT16_MAX);

    assert(o2n_zram_card_begin(&z, 20, true, 1));
    o2n_zram_card_finish(&z, false);
    assert(card.disabled && !card.log.taken);
    assert(!o2n_zram_back(&z, &g, a, C, raw_back));
    assert(!memcmp((void *)(uintptr_t)a, original, C));
}

static void raw_admission(void)
{
    uint64_t a = reset_log_pool();
    O2nRawSpill budget = {.pass_left = O2N_RAW_PASS_CHUNKS};
    assert(o2n_raw_spill_budget(&budget, 20000));
    for (unsigned i = 0; i < 4; i++) {
        memcpy((void *)(uintptr_t)(a + i * C), original, C);
    }
    o2n_zram_track(&z, a, 4 * C);
    assert(save_sample(a, 20, 14, true, 0, true, &budget) == O2N_RECLAIM_NOT_ZERO);
    assert(save_sample(a + C, 20, 30, false, 0, true, &budget) == O2N_RECLAIM_NOT_ZERO);
    o2n_heat_touch(&z.heat_stats, 0, 20, 6);
    assert(save_sample(a + 2 * C, 20, 15, true, 0, true, &budget) == O2N_RECLAIM_NOT_ZERO);
    assert(!g.out && !card.raw_pending && budget.pass_left == O2N_RAW_PASS_CHUNKS);

    uint32_t first;
    assert(o2n_cardlog_take(&card.log, 11, &first) == 11 && first == 0);
    card.demand_count = 1;
    assert(save_sample(a + 3 * C, 32, 15, true, 250 * MIB, false, &budget) == O2N_RECLAIM_NOT_ZERO);
    card.demand_count = 0;
    assert(save_sample(a, 32, 15, true, 250 * MIB, false, &budget) == O2N_RECLAIM_DONE);
    assert(!o2n_card_raw_room(&card) && card.raw_pending == 1);
    assert(save_sample(a + C, 32, 15, true, 250 * MIB, false, &budget) == O2N_RECLAIM_BUSY);
    assert(o2n_zram_card_begin(&z, 32, true, 1));
    spill();
    assert(card.log.taken == 12 && !card.raw_pending && !o2n_card_raw_room(&card));
    o2n_card_raw_mode(&card, 30 * MIB, false);
    assert(o2n_card_raw_room(&card));
    assert(save_sample(a + C, 33, 15, true, 30 * MIB, false, &budget) == O2N_RECLAIM_DONE);
    assert(!z.slabs && card.raw_pending == 1 && o2n_zram_card_begin(&z, 33, true, 1));
    spill();
    assert(card.log.taken == 13 && card.raw_spilled == 2);

    static const O2nReclaimOps ops = {plain, protect, clear, zero};
    a = reset_log_pool();
    memcpy((void *)(uintptr_t)a, original, C);
    o2n_zram_track(&z, a, C);
    uint64_t stale_hash = o2n_gb_hash(original, C) ^ 1;
    unsigned before = budget.pass_left;
    assert(o2n_zram_save_hashed(&z, &g, a, 20, &ops, stale_hash, &budget) == O2N_RECLAIM_NOT_ZERO);
    assert(z.races == 1 && budget.pass_left == before && !card.raw_pending && !g.out);
    assert(!memcmp((void *)(uintptr_t)a, original, C));
}

static void raw_budget(void)
{
    O2nCardMetric metric = {0};
    o2n_card_measure(&metric, 19200);
    o2n_card_measure(&metric, 57600);
    O2nCardSample first = o2n_card_sample(&metric);
    assert(first.count == 2 && first.mean == 38400 && first.peak == 57600);
    o2n_card_measure(&metric, 9600);
    O2nCardSample next = o2n_card_sample(&metric);
    assert(next.count == 1 && next.mean == 9600 && next.peak == 9600);
    assert(next.run_count == 3 && next.run_peak == 57600 && next.run_mean == 28800);
    next = o2n_card_sample(&metric);
    assert(!next.count && !next.mean && !next.peak && next.run_peak == 57600);
    static O2nZramPage more_pages[O2N_RAW_PASS_CHUNKS + 1];
    static O2nCardLink more_links[O2N_RAW_PASS_CHUNKS + 1];
    uint64_t a = reset_log_pool();
    z.pages = more_pages;
    z.count = O2N_RAW_PASS_CHUNKS + 1;
    assert(o2n_gb_init(&g, a, z.count * C, &bits));
    o2n_zram_card_init(&z, &card, more_links, 1);
    for (unsigned i = 0; i < z.count; i++) {
        memcpy((void *)(uintptr_t)(a + i * C), original, C);
    }
    o2n_zram_track(&z, a, z.count * C);
    O2nRawSpill budget = {.pass_left = O2N_RAW_PASS_CHUNKS};
    assert(o2n_raw_spill_budget(&budget, 20000));
    for (unsigned i = 0; i < O2N_RAW_PASS_CHUNKS; i++) {
        assert(save_sample(a + i * C, 20, 15, true, 250 * MIB, false, &budget) == O2N_RECLAIM_DONE);
    }
    a += O2N_RAW_PASS_CHUNKS * C;
    assert(card.raw_pending == O2N_RAW_PASS_CHUNKS && !budget.pass_left && !budget.window_left);
    assert(o2n_card_raw_stage_ready(&card));
    assert(o2n_zram_card_begin(&z, 20, true, O2N_CARD_BATCH));
    spill();
    assert(!card.raw_pending && card.raw_spilled == O2N_RAW_PASS_CHUNKS);
    assert(save_sample(a, 20, 15, true, 250 * MIB, false, &budget) == O2N_RECLAIM_NOT_ZERO);
    budget.pass_left = O2N_RAW_PASS_CHUNKS;
    assert(!o2n_raw_spill_budget(&budget, 20000 + O2N_RAW_WINDOW_MS - 1));
    assert(save_sample(a, 20, 15, true, 250 * MIB, false, &budget) == O2N_RECLAIM_BUSY);
    budget.pass_left = 0;
    assert(!o2n_raw_spill_budget(&budget, 20000 + O2N_RAW_WINDOW_MS));
    assert(save_sample(a, 20, 15, true, 250 * MIB, false, &budget) == O2N_RECLAIM_BUSY);
    budget.pass_left = O2N_RAW_PASS_CHUNKS;
    assert(o2n_raw_spill_budget(&budget, 20000 + O2N_RAW_WINDOW_MS));
    assert(save_sample(a, 20, 15, true, 250 * MIB, false, &budget) == O2N_RECLAIM_DONE);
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
    z.recent[0].index = O2N_ZRAM_RECENT + 1; /* another page replaced the sample */
    timed_fault(a);
    assert(pages[0].fast_streak == 1 && pages[0].refault_seconds == 4);
    assert(z.fast_refaults_5s == 1 && z.fast_refaults_30s == 1 && links[0].refault);
    card_now += 38;
    save_at(a, card_now);
    assert(!card.spill[0].first && card.spill[1].first == 1);
    card_now += 4;
    timed_fault(a);
    assert(links[0].refault && pages[0].fast_streak == 2);
    assert(!o2n_zram_mature(&z, a, card_now + 60 + 119, false));
    assert(!o2n_zram_raw_cold(&z, a, card_now + 60 + 119));
    assert(o2n_zram_mature(&z, a, card_now + 60 + 119, true));
    assert(o2n_zram_mature(&z, a, card_now + 60 + 120, false));
    card_now += 65536 + 70;
    save_at(a, card_now);
    assert(card.spill[0].first == 1 && !card.spill[1].first);
}

#ifdef O2N_TEST_THREADS
#include "o2n/reclaim_sched.h"
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
static O2nZram *const test_pool = &z;
#define g_o2n_zram (*test_pool)
#define R_SUCCEEDED(x) ((x) == 0)
#define O2N_ERR(...) ((void)0)
#define O2N_INFO(...) ((void)0)
typedef uint64_t u64;
typedef int64_t s64;
typedef struct { unsigned s; } FsFile;
typedef uint32_t Result;
enum { FsReadOption_None = 0, FsOpenMode_Read = 1, FsOpenMode_Write = 2, O2N_WAIT_PRESSURE = 17 };
static Result swap_open_rc;
static unsigned swap_opens;
static struct { void *sd; FsFile file; const char *path; uint64_t below; bool audit, open; } g_card =
    {.sd = &swap_open_rc, .path = "/zram-swap.bin", .below = MIB};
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
static atomic_uint_fast64_t test_tick = 1;
static bool inject_waiter;
static uint32_t g_card_read_waiting;
static void svcSleepThread(int n)
{
    if (inject_waiter) {
        assert(__atomic_sub_fetch(&g_card_read_waiting, 1, __ATOMIC_ACQ_REL) == 0);
    }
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
static void mutexInit(Mutex *m) { assert(!pthread_mutex_init(m, NULL)); }
static void mutexLock(Mutex *m) { assert(!pthread_mutex_lock(m)); }
static void mutexUnlock(Mutex *m) { assert(!pthread_mutex_unlock(m)); }
static uint8_t unflushed[sizeof(disk)];
static unsigned reads, flushes, writes, last_write_size, fail_write, written_bytes;
static uint64_t next_write_ticks;
static bool fail_flush, pause_flush;
static atomic_int flush_blocked, resume_flush;
static int fsFileWrite(FsFile *f, s64 pos, const void *buf, unsigned n, int opt)
{
    assert(f == &g_card.file && pos >= 0 && (uint64_t)pos + n <= sizeof(disk) && !opt && !atomic_load(&owner));
    atomic_store(&blocked, 1);
    while (!atomic_load(&resume_io)) sched_yield();
    memcpy((uint8_t *)unflushed + pos, buf, n);
    if (inject_waiter) {
        assert(n == C / 2);
        assert(__atomic_add_fetch(&g_card_read_waiting, 1, __ATOMIC_ACQ_REL) == 1);
    }
    written_bytes += n;
    last_write_size = n;
    test_tick += next_write_ticks;
    next_write_ticks = 0;
    return ++writes == fail_write;
}
static int fsFileFlush(FsFile *f)
{
    assert(f == &g_card.file && !atomic_load(&owner));
    if (inject_waiter) {
        assert(!__atomic_load_n(&g_card_read_waiting, __ATOMIC_ACQUIRE));
    }
    flushes++;
    if (pause_flush) {
        atomic_store(&flush_blocked, 1);
        while (!atomic_load(&resume_flush)) sched_yield();
    }
    if (fail_flush) return 1;
    memcpy(disk, unflushed, sizeof(disk));
    return 0;
}
static int fsFileRead(FsFile *f, s64 pos, void *buf, unsigned n, int opt, u64 *got)
{
    assert(f == &g_card.file && pos >= 0 && (uint64_t)pos + n <= sizeof(disk) && !opt);
    reads++;
    memcpy(buf, (uint8_t *)disk + pos, n);
    *got = n;
    return 0;
}
#include "o2n/cardq.h"
O2nCardQ g_o2n_cardq;
static uint32_t g_card_piece;
static bool g_card_urgent;
static unsigned g_raw_rate;
static O2nCommit test_commit;
#define g_o2n_commit test_commit
void o2n_commit_oom_freed(O2nCommit *c)
{
    assert(c == &test_commit && !atomic_load(&owner));
    c->oom_gen++;
}
static Result fsFsOpenFile(void *sd, const char *path, unsigned mode, FsFile *out)
{
    assert(sd == &swap_open_rc && !strcmp(path, "/zram-swap.bin"));
    assert(mode == (FsOpenMode_Read | FsOpenMode_Write));
    assert(out == &g_card.file && !g_card.open);
    swap_opens++;
    if (!swap_open_rc) {
        out->s = 17;
    }
    return swap_open_rc;
}
#include "../src/runtime/card_writer.inc"
static bool writer_tick(bool oom, uint64_t left, bool fast, bool map_pressure)
{
    O2nReclaimSched sched = {0};
    O2nReclaimTier tier = o2n_reclaim_sched_tier(left, false, map_pressure, oom);
    unsigned ready = O2N_SCHED_BIT(card.heap.restore_rescue ? O2N_SCHED_RESCUE : O2N_SCHED_SPILL);
    O2nReclaimPlan plan = o2n_reclaim_sched_plan(&sched, tier, ready, UINT32_MAX);
    return card_tick(oom, left, fast, map_pressure, &plan);
}
static void *write_thread(void *p) { (void)p; card_write_loop(); return NULL; }

typedef struct {
    uint32_t bytes, crc;
    atomic_bool done;
    O2nZramCard *source;
} TestDemand;

static void *read_thread(void *p)
{
    TestDemand *demand = p;
    O2nZramCard *source = demand->source ? demand->source : &card;
    assert(card_read_slot(source, 0, source->input, demand->bytes, demand->crc, true));
    __atomic_store_n(&source->demand_count, 0, __ATOMIC_RELEASE);
    atomic_store(&demand->done, true);
    return NULL;
}

static void overlapping_readers(void)
{
    /* Independent input buffers, same file mutex. Hold the lock until
       both readers announce themselves, then trigger the slow-wait path. */
    pthread_t threads[2];
    TestDemand requests[2] = {0};
    O2nZramCard *second = calloc(1, sizeof(*second));
    assert(second);
    second->capacity = card.capacity;
    second->slot_bytes = card.slot_bytes;
    second->demand_count = card.demand_count = 1;
    requests[1].source = second;
    mutexLock(&g_card_file_lock);
    for (unsigned i = 0; i < 2; ++i) {
        requests[i].bytes = 1;
        requests[i].crc = o2n_zram_card_crc(disk, 1);
        assert(!pthread_create(&threads[i], NULL, read_thread, &requests[i]));
    }
    while (__atomic_load_n(&g_card_read_waiting, __ATOMIC_ACQUIRE) != 2) sched_yield();
    test_tick += O2N_CARDQ_WAIT_TICKS;
    mutexUnlock(&g_card_file_lock);
    for (unsigned i = 0; i < 2; ++i) {
        assert(!pthread_join(threads[i], NULL));
    }
    free(second);
    assert(!card_waiting() && card_read_pressure());
    g_card_free = 12 * MIB;
    assert(card_batch_limit(&card) == 4);
    test_tick += O2N_CARDQ_TICK_HZ / 2;
    assert(!card_read_pressure() && card_batch_limit(&card) == 8);
    g_card_free = 128 * MIB;
    g_card_oom = g_card_write_urgent = false;
    assert(card_batch_limit(&card) == 16);
}

static void slow_io(void)
{
    pthread_t thread;
    /* A lock on the initial open must leave both workers unable to do I/O. */
    swap_open_rc = 0xe02;
    assert(card_open_shared() == swap_open_rc && swap_opens == 1 && !g_card.open);
    assert(!card_read_slot(&card, 0, card.input, 1, 0, false));
    uint64_t paused = 0;
    assert(!card_write_pieces(&card, 0, card.input, 1, &paused));
    assert(!reads && !writes && !flushes);

    swap_open_rc = 0;
    swap_opens = 0;
    assert(!card_open_shared() && swap_opens == 1 && g_card.open && g_card.file.s == 17);
    /* Continue through a write, flush, demand read and bad CRC on this same file. */
    assert(!card_read_slot(NULL, 0, card.input, 1, 0, false));
    assert(!card_read_slot(&card, 0, NULL, 1, 0, false));
    assert(!card_write_pieces(&card, 0, NULL, 1, &paused));
    assert(!writer_tick(true, 64 * MIB, false, false) && g_writer_busy && g_card_urgent);
    assert(!pthread_create(&thread, NULL, write_thread, NULL));
    while (!atomic_load(&blocked)) sched_yield();
    assert(!writer_tick(false, 32 * MIB, false, false) && !g_card_urgent);
    assert(!writer_tick(false, 32 * MIB, true, false) && g_card_urgent);
    for (int i = 0; i < 10000; i++) assert(!writer_tick(true, 0, false, false));
    assert(z.payload && !card.spilled_chunks && card.free_slot == 1);
    __atomic_store_n(&card.demand_count, 1, __ATOMIC_RELEASE);
    assert(writer_tick(true, 0, false, false));
    __atomic_store_n(&card.demand_count, 0, __ATOMIC_RELEASE);
    atomic_store(&resume_io, 1);
    while (__atomic_load_n(&g_writer_busy, __ATOMIC_ACQUIRE)) sched_yield();
    __atomic_store_n(&g_writer_stop, true, __ATOMIC_RELEASE);
    assert(!pthread_join(thread, NULL) && card.spilled_chunks == 1);
    assert(!reads && flushes == 1 && !g_card_dirty);
    assert(card_read_slot(&card, 0, card.input, card.writes[0].bytes, card.crc_or_next[0], false));
    assert(reads == 1 && flushes == 1 && !g_card_dirty);
    uint32_t bytes = card.writes[0].bytes, crc = card.crc_or_next[0];
    card.demand_count = 1;
    assert(card_read_slot(&card, 0, card.input, bytes, crc, true));
    assert(g_card_demand_reads == 1 && !g_card_read_waiting);
    assert(!card_read_slot(&card, 0, card.input, bytes, crc ^ 1, true));
    card.demand_count = 0;

    g_writer_stop = false;
    g_card.audit = true;
    atomic_store(&blocked, 0);
    atomic_store(&resume_io, 0);
    pause_flush = true;
    assert(!writer_tick(true, 64 * MIB, false, false) && g_writer_busy && card.writes[0].id == 1);
    assert(!pthread_create(&thread, NULL, write_thread, NULL));
    /* Slot zero is published. Slot one must remain in RAM through flush.
       A demand reader waits behind the current write/flush on one FsFile. */
    while (!atomic_load(&blocked)) sched_yield();
    atomic_store(&resume_io, 1);
    while (!atomic_load(&flush_blocked)) sched_yield();
    O2nCardRead dirty;
    assert(!o2n_card_read_begin(&z, &dirty, card.writes[0].id));
    __atomic_store_n(&card.demand_count, 1, __ATOMIC_RELEASE);
    TestDemand demand = {.bytes = bytes, .crc = crc};
    pthread_t reader;
    assert(!pthread_create(&reader, NULL, read_thread, &demand));
    while (!__atomic_load_n(&g_card_read_waiting, __ATOMIC_ACQUIRE)) sched_yield();
    assert(!atomic_load(&demand.done) && card.spilled_chunks == 1 && z.payload);
    svcSleepThread(1000000);
    atomic_store(&resume_flush, 1);
    assert(!pthread_join(reader, NULL));
    while (__atomic_load_n(&g_writer_busy, __ATOMIC_ACQUIRE)) sched_yield();
    __atomic_store_n(&g_writer_stop, true, __ATOMIC_RELEASE);
    assert(!pthread_join(thread, NULL) && card.spilled_chunks == 2);
    assert(reads == 5 && flushes == 2 && !g_card_dirty);
    assert(swap_opens == 1 && g_card.open && g_card.file.s == 17);
    assert(g_card_demand_reads == 3 && g_card_demand_lock_ticks >= 19200 && !g_card_read_waiting);
    O2nCardSample read = o2n_card_sample(&g_card_read_lock);
    assert(read.count == 3 && read.peak == g_card_demand_lock_ticks);
    g_o2n_cardq.demand_end = g_o2n_cardq.read_end = g_o2n_cardq.burst_end = 0;
    pause_flush = false;
    atomic_store(&flush_blocked, 0);
    atomic_store(&resume_flush, 0);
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

static void heap_writer_io(void)
{
    reset_log_pool();
    uint32_t first, records[4] = {1, 2, 3, 4};
    uint8_t age[4] = {1, 1, 1, 1}, store[4 * 4096] = {0};
    uint64_t was = 0;
    /* Leave a live slot between free slots. No write may cross it. */
    assert(o2n_cardlog_take(&card.log, 2, &first) == 2 && !first);
    o2n_cardlog_free(&card.log, 0, 1);
    card.log.head = 0;
    for (unsigned i = 0; i < 4; i++) {
        store[i * 4096] = 3;
        store[i * 4096 + 2] = (uint8_t)(i + 1);
    }
    O2nHeapCard *h = &card.heap;
    h->records = records;
    h->was = &was;
    h->age = age;
    h->pages = h->count = 4;
    h->store = (uintptr_t)store;
    h->release = release_batch;
    assert(o2n_heap_card_begin(&card, 1) && card.write_count == 4);
    assert(card.writes[0].slot == 0 && card.writes[1].slot == 2);
    unsigned bytes = written_bytes, flushed = flushes, verified = reads;
    g_writer_stop = false;
    g_writer_busy = 1;
    pthread_t thread;
    assert(!pthread_create(&thread, NULL, write_thread, NULL));
    while (__atomic_load_n(&g_writer_busy, __ATOMIC_ACQUIRE)) sched_yield();
    __atomic_store_n(&g_writer_stop, true, __ATOMIC_RELEASE);
    assert(!pthread_join(thread, NULL));
    assert(written_bytes - bytes == 20 && flushes - flushed == 1 && reads - verified == 4);
    assert(h->spilled == 4 && h->saved == 4 * 4096 && h->written == 20);
    for (unsigned i = 0; i < 4; i++) {
        assert(disk[card.writes[i].slot * C + 2] == i + 1);
    }
}

static void heap_emergency_writer(void)
{
    for (unsigned failure = 0; failure < 3; failure++) {
        reset_log_pool();
        uint32_t first, record = 1;
        uint8_t age = 2, store[4096] = {3, 0, 42};
        uint64_t was = 0;
        assert(o2n_cardlog_take(&card.log, 12, &first) == 12);
        O2nHeapCard *h = &card.heap;
        h->records = &record;
        h->was = &was;
        h->age = &age;
        h->pages = h->count = 1;
        h->store = (uintptr_t)store;
        h->release = release_heap;
        h->next_scan = 100;
        g_writer_stop = false;
        assert(!writer_tick(false, 0, false, false) && !g_writer_busy);
        assert(!writer_tick(true, O2N_GB_FAULT_RESERVE + 1, false, false) && !g_writer_busy);
        g_writer_busy = 1;
        assert(!writer_tick(true, 0, false, false) && h->emergency_request);
        g_writer_busy = 0;
        __atomic_store_n(&card.demand_count, 1, __ATOMIC_RELEASE);
        assert(writer_tick(true, 0, false, false) && h->emergency_request);
        __atomic_store_n(&card.demand_count, 0, __ATOMIC_RELEASE);
        assert(!writer_tick(false, 0, false, false) && g_writer_busy);
        assert(h->emergency_queued == 1 && age == 2 && card.log.taken == 13);
        unsigned verified = reads;
        fail_write = failure == 1 ? writes + 1 : 0;
        if (failure == 2) {
            atomic_store(&blocked, 0);
            atomic_store(&resume_io, 0);
        }
        pthread_t thread;
        assert(!pthread_create(&thread, NULL, write_thread, NULL));
        if (failure == 2) {
            while (!atomic_load(&blocked)) sched_yield();
            o2n_heap_card_retire(&card, record);
            atomic_store(&resume_io, 1);
        }
        while (__atomic_load_n(&g_writer_busy, __ATOMIC_ACQUIRE)) sched_yield();
        __atomic_store_n(&g_writer_stop, true, __ATOMIC_RELEASE);
        assert(!pthread_join(thread, NULL));
        if (failure == 1) {
            assert(card.disabled && record == 1 && card.log.taken == 12);
            assert(!h->emergency_spilled && reads == verified);
        } else if (failure == 2) {
            assert(!card.disabled && record == 1 && card.log.taken == 12);
            assert(!h->emergency_spilled && reads == verified + 1);
        } else {
            assert(o2n_heap_card_record(record) && h->emergency_spilled == 1);
            assert(reads == verified + 1 && disk[12 * C + 2] == 42);
        }
        fail_write = 0;
    }
    reset_log_pool();
    uint32_t first, record = 1;
    uint8_t age = 2, store[4096] = {3, 0, 42};
    uint64_t was = 0;
    assert(o2n_cardlog_take(&card.log, 14, &first) == 14);
    card.heap.records = &record;
    card.heap.was = &was;
    card.heap.age = &age;
    card.heap.pages = card.heap.count = 1;
    card.heap.store = (uintptr_t)store;
    card.heap.release = release_heap;
    g_writer_stop = false;
    assert(!writer_tick(true, 0, false, false) && !g_writer_busy);
    assert(record == 1 && card.log.taken == 14 && card.heap.emergency_full == 1);
    o2n_cardlog_free(&card.log, 13, 1);
    card.heap.written = 3ull << 30;
    assert(!writer_tick(true, 0, false, false) && !g_writer_busy);
    assert(card.heap.emergency_budget == 1 && record == 1);
    card.heap.written = 0;
    g_writer_busy = 1;
    assert(!writer_tick(true, 0, false, false) && card.heap.emergency_request);
    assert(!writer_tick(false, O2N_GB_FAULT_RESERVE + 1, false, false));
    assert(!card.heap.emergency_request);
    g_writer_busy = 0;
}

static void log_writer_io(void)
{
    uint64_t a = reset_log_pool();
    save(a);
    save(a + C);
    g_writer_stop = false;
    g_card.audit = true;
    unsigned before_writes = writes, before_reads = reads, before_flushes = flushes;
    uint32_t generation = test_commit.oom_gen;
    assert(!writer_tick(false, 96ull << 20, false, true) && g_writer_busy && card.write_count == 2);
    unsigned span = C + card.writes[1].bytes;
    pthread_t thread;
    assert(!pthread_create(&thread, NULL, write_thread, NULL));
    while (__atomic_load_n(&g_writer_busy, __ATOMIC_ACQUIRE)) sched_yield();
    __atomic_store_n(&g_writer_stop, true, __ATOMIC_RELEASE);
    assert(!pthread_join(thread, NULL));
    assert(writes == before_writes + 2 && last_write_size == span - C);
    assert(reads == before_reads + 2 && flushes == before_flushes + 1 && !g_card_dirty);
    assert(card.spilled_chunks == 2 && card.log.taken == 2 && !z.payload);
    assert(test_commit.oom_gen == generation + 1);
    for (unsigned i = card.writes[0].bytes; i < C; i++) {
        assert(!disk[i]);
    }

    save(a + 2 * C);
    save(a + 3 * C);
    g_writer_stop = false;
    g_card.audit = false;
    g_card_piece = C;
    fail_write = writes + 2; /* A torn run changes neither RAM record. */
    assert(!writer_tick(true, 0, false, false) && g_writer_busy && card.write_count == 2);
    assert(!pthread_create(&thread, NULL, write_thread, NULL));
    while (__atomic_load_n(&g_writer_busy, __ATOMIC_ACQUIRE)) sched_yield();
    __atomic_store_n(&g_writer_stop, true, __ATOMIC_RELEASE);
    assert(!pthread_join(thread, NULL));
    assert(writes == fail_write && card.disabled && card.card_io_errors == 1);
    assert(card.spilled_chunks == 2 && card.log.taken == 2 && z.payload);
    assert(test_commit.oom_gen == generation + 1); /* a torn write freed nothing */
    assert(!o2n_cardlog_is_taken(&card.log, 2) && !o2n_cardlog_is_taken(&card.log, 3));
    assert(flushes == before_flushes + 2 && !g_card_dirty);
    assert(card_read_slot(&card, 0, card.input, card.writes[0].bytes, card.crc_or_next[0], false));
    assert(!card_read_slot(&card, 0, card.input, card.writes[0].bytes, card.crc_or_next[0] ^ 1u, false));
    g_card_piece = 0;
}

static void manual_writer_io(void)
{
    enum { N = 32 };
    static O2nZramPage records[N];
    O2nZramCardStorage *storage = calloc(1, o2n_zram_card_storage_bytes(N, O2N_CARD_LAYOUT_LOG));
    assert(storage && O2N_CARD_BATCH == 16 && O2N_RAW_MAX_CHUNKS == 16 && O2N_RAW_MANUAL_MAX_CHUNKS == N);
    O2nZramCard *c = &storage->card;
    uint64_t a = reset_log_pool();
    z.pages = records;
    z.map = deny_slab;
    z.count = N;
    assert(o2n_gb_init(&g, a, N * C, &bits));
    o2n_zram_card_init_layout(&z, c, storage->links, 512, O2N_CARD_LAYOUT_LOG);
    for (unsigned i = 0; i < N; ++i) {
        memcpy((void *)(uintptr_t)(a + i * C), original, C);
    }
    o2n_zram_track(&z, a, N * C);
    O2nRawWindows counts = {0};
    O2nRawSpill raw = {.sync_readers = &g_o2n_cardq.sync_readers};
    O2nRawPressure p = {.manual_rate = 1, .thrash = true, .churn_pct = 100};
    o2n_raw_window_plan(&raw, &counts, o2n_card_raw_plan(c, p), 19750);
    c->raw_pending = 4;
    assert(o2n_card_raw_admission(c, &raw) == O2N_RAW_PENDING_LIMIT);
    assert(o2n_card_raw_stage_ready(c)); /* legacy and auto base allow eight */
    c->raw_pending = 0;
    p.manual_rate = 8;
    o2n_raw_window_plan(&raw, &counts, o2n_card_raw_plan(c, p), 20000);
    assert(raw.pending_limit == N && raw.window_left == N);
    assert(save_sample(a, 20, 14, true, 0, true, &raw) != O2N_RECLAIM_DONE);
    assert(save_sample(a, 20, 15, false, 0, true, &raw) != O2N_RECLAIM_DONE);
    assert(!raw.admitted && !c->raw_pending);
    for (unsigned i = 0; i < N; ++i) {
        assert(save_sample(a + i * C, 20, 15, true, 0, true, &raw) == O2N_RECLAIM_DONE);
        assert(o2n_zram_raw_flush_due(c) == (i + 1 >= 8));
        assert(o2n_zram_raw_flush_due_limit(c, 4) == (i + 1 >= 4));
    }
    assert(!raw.window_left && raw.admitted == N && c->raw_pending == N && z.raw_peak == N);
    assert(o2n_zram_raw_slots(c) - c->raw_pending >= O2N_CARD_RAW_RESERVE);
    g_writer_stop = fail_flush = pause_flush = false;
    g_card.audit = true;
    uint64_t done = g_card_done;
    assert(!writer_tick(false, 12 * MIB, false, false) && g_writer_busy);
    assert(c->write_count == 8 && g_write_batch_limit == 8);
    pthread_t thread;
    assert(!pthread_create(&thread, NULL, write_thread, NULL));
    while (__atomic_load_n(&g_writer_busy, __ATOMIC_ACQUIRE)) sched_yield();
    __atomic_store_n(&g_writer_stop, true, __ATOMIC_RELEASE);
    assert(!pthread_join(thread, NULL));
    assert(g_card_done == done + 4 && c->raw_spilled == N && !c->raw_pending && !g_card_dirty);
    assert(g_write_piece_kib == 32);
    for (unsigned i = 0; i < N; ++i) {
        assert(!memcmp(disk + i * C, original, C));
    }
    free(storage);
    z.card = NULL;
}

static void raw_writer_io(void)
{
    uint64_t a = reset_log_pool();
    memcpy((void *)(uintptr_t)a, original, C);
    o2n_zram_track(&z, a, C);
    O2nRawSpill budget = {.pass_left = O2N_RAW_PASS_CHUNKS};
    assert(o2n_raw_spill_budget(&budget, 20000));
    assert(save_sample(a, 20, 15, true, 250 * MIB, false, &budget) == O2N_RECLAIM_DONE);
    g_writer_stop = false;
    fail_flush = pause_flush = false;
    g_card.audit = true;
    /* Emergency staging must drain even above the ordinary spill threshold. */
    assert(!writer_tick(false, 12 * MIB, false, false) && g_writer_busy);
    pthread_t thread;
    assert(!pthread_create(&thread, NULL, write_thread, NULL));
    while (__atomic_load_n(&g_writer_busy, __ATOMIC_ACQUIRE)) sched_yield();
    __atomic_store_n(&g_writer_stop, true, __ATOMIC_RELEASE);
    assert(!pthread_join(thread, NULL));
    assert(card.raw_spilled == 1 && !g_card_dirty && last_write_size == C / 2);
    O2nCardSample batch = o2n_card_sample(&card.batch_records);
    assert(batch.mean == 1 && batch.peak == 1 && batch.run_count == 1);
    assert(g_card_write_lock.count && g_card_flush_lock.count);
    assert(card_read_slot(&card, 0, card.input, C, card.crc_or_next[0], false));
    assert(!memcmp(card.input, original, C));
    disk[C - 1] ^= 1;
    assert(!card_read_slot(&card, 0, card.input, C, card.crc_or_next[0], false));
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
    assert(!writer_tick(true, 0, false, false) && g_writer_busy && card.write_count == 2);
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
    uint64_t cuts = g_o2n_cardq.pause_cut;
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
    assert(g_o2n_cardq.pause_ticks == before && g_o2n_cardq.pause_cut == cuts + 4);
    g_o2n_cardq.readers = 0;

    /* Two overlapping reads, including one ending on an error. A
       continuous stream shares the demand cap across pieces and flush. */
    o2n_cardq_sync_begin(&g_o2n_cardq);
    o2n_cardq_sync_begin(&g_o2n_cardq);
    o2n_cardq_sync_end(&g_o2n_cardq);
    for (unsigned mode = 0; mode < 3; mode++) {
        g_card_urgent = mode == 1;
        test_commit.oom_want = mode == 2 ? O2N_WAIT_PRESSURE : 0;
        run_ns = O2N_CARDQ_PAUSE_NS;
        uint64_t yields = g_card_ext_read_yields;
        card_yield_to_reads(&run_ns);
        assert(g_card_ext_read_yields > yields);
        yields = g_card_ext_read_yields;
        assert(run_ns == (mode ? O2N_CARDQ_URGENT_PAUSE_NS : O2N_CARDQ_RUN_PAUSE_NS));
        uint64_t tick = test_tick;
        card_yield_to_reads(&run_ns);
        assert(test_tick == tick && g_card_ext_read_yields == yields);
    }
    test_commit.oom_want = 0;
    o2n_cardq_sync_end(&g_o2n_cardq);
    run_ns = 0;
    card_yield_to_reads(&run_ns);
    assert(!run_ns && !g_o2n_cardq.sync_readers);
}

static void early_write_backoff(void)
{
    reset_log_pool();
    g_card_free = 128 * MIB;
    g_card_write_urgent = g_card_oom = false;
    g_card_piece = 2 * C;
    g_raw_rate = 0;
    g_o2n_cardq.slow_demand_tick = g_o2n_cardq.slow_write_tick = 0;
    uint64_t run_ns = 0;
    unsigned prior = writes;
    next_write_ticks = O2N_CARDQ_SLOW_WRITE_TICKS - 1;
    assert(card_write_pieces(&card, 8, card.buffer, 3 * C, &run_ns));
    assert(writes == prior + 2 && card_batch_limit(&card) == 16);

    prior = writes;
    next_write_ticks = O2N_CARDQ_SLOW_WRITE_TICKS;
    assert(card_write_pieces(&card, 8, card.buffer, 3 * C, &run_ns));
    assert(writes == prior + 3 && last_write_size == 32u * 1024u);
    assert(!g_o2n_cardq.slow_demand_tick && card_batch_limit(&card) == 8);
    assert(card_flush(&run_ns) && !g_card_dirty);
    test_tick += O2N_CARDQ_WRITE_BACKOFF_TICKS;
    assert(card_batch_limit(&card) == 16);

    o2n_cardq_sync_begin(&g_o2n_cardq);
    o2n_cardq_sync_end_at(&g_o2n_cardq, test_tick);
    assert(card_batch_limit(&card) == 16); /* one isolated read */
    test_tick += O2N_CARDQ_BURST_TICKS;
    o2n_cardq_sync_begin(&g_o2n_cardq);
    o2n_cardq_sync_end_at(&g_o2n_cardq, test_tick);
    assert(!g_o2n_cardq.sync_readers && card_batch_limit(&card) == 8);
    prior = writes;
    assert(card_write_pieces(&card, 8, card.buffer, C, &run_ns));
    assert(writes == prior + 2 && g_write_piece_kib == 32);
    assert(card_flush(&run_ns) && !g_card_dirty);
    test_tick += O2N_CARDQ_WRITE_BACKOFF_TICKS;
    assert(card_batch_limit(&card) == 16);
    g_o2n_cardq.slow_write_tick = g_o2n_cardq.read_end = g_o2n_cardq.burst_end = 0;
}

static void demand_write_window(void)
{
    reset_log_pool();
    uint64_t run_ns = 0;
    uint32_t crc = o2n_zram_card_crc(disk, 1);
    assert(!o2n_cardq_demand_busy(false, 0, 1));
    assert(o2n_cardq_shared_piece(4 * C, 0) == 2 * C);
    assert(o2n_cardq_shared_piece(4 * C, 4 * C) == 2 * C);
    assert(o2n_cardq_shared_piece(4 * C, C) == C);
    unsigned pieces = writes;
    g_card_free = 128 * MIB;
    g_card_write_urgent = g_card_oom = false;
    g_card_piece = 2 * C;
    assert(card_write_pieces(&card, 8, card.buffer, 3 * C, &run_ns));
    assert(writes == pieces + 2 && last_write_size == C && g_card_dirty);
    assert(card_flush(&run_ns) && !g_card_dirty);
    g_card_piece = 0;
    g_card_free = 37 * MIB;
    inject_waiter = true;
    run_ns = 0;
    assert(card_write_pieces(&card, 8, card.buffer, C, &run_ns));
    assert(run_ns == O2N_CARDQ_STEP_NS && writes == pieces + 4);
    assert(card_flush(&run_ns) && run_ns == 2 * O2N_CARDQ_STEP_NS);
    inject_waiter = false;
    run_ns = 0;
    assert(card_read_slot(&card, 0, card.input, 1, crc, false));
    assert(!g_o2n_cardq.demand_end); /* prefetch */

    card.demand_count = 1;
    assert(card_read_slot(&card, 0, card.input, 1, crc, false)); /* demand arrived during prefetch */
    assert(card_read_slot(&card, 0, card.buffer, 1, crc, false));
    assert(!g_o2n_cardq.demand_end); /* writer verification */
    assert(card_read_slot(&card, 0, card.input, 1, crc, true));
    card.demand_count = 0;
    uint64_t end = g_o2n_cardq.demand_end;
    assert(end == test_tick);
    assert(o2n_cardq_demand_busy(false, end, end + O2N_CARDQ_QUIET_TICKS - 1));
    assert(!o2n_cardq_demand_busy(false, end, end + O2N_CARDQ_QUIET_TICKS));

    uint64_t yields = g_card_quiet_yields;
    card_yield_to_reads(&run_ns);
    assert(!run_ns && g_card_quiet_yields == yields && !g_o2n_cardq.burst_end);
    /* An isolated RomFS read just outside the interval earns no pause. */
    test_tick += O2N_CARDQ_BURST_TICKS + 1;
    o2n_cardq_sync_begin(&g_o2n_cardq);
    o2n_cardq_sync_end_at(&g_o2n_cardq, test_tick);
    card_yield_to_reads(&run_ns);
    assert(!run_ns && !g_o2n_cardq.burst_end);
    /* Include the 10 ms boundary and keep out-of-order completions monotonic. */
    test_tick += O2N_CARDQ_TICK_HZ / 100;
    o2n_cardq_sync_begin(&g_o2n_cardq);
    o2n_cardq_sync_end_at(&g_o2n_cardq, test_tick);
    end = test_tick;
    assert(g_o2n_cardq.burst_end == end);
    o2n_cardq_read_completed(&g_o2n_cardq, end - 1);
    assert(g_o2n_cardq.read_end == end && g_o2n_cardq.burst_end == end);
    for (unsigned mode = 0; mode < 6; ++mode) {
        g_card_urgent = mode == 0;
        g_card_write_urgent = mode == 1;
        g_card_oom = mode == 2;
        test_commit.oom_want = mode == 3 ? O2N_WAIT_PRESSURE : 0;
        card.raw_pending = mode == 4 ? 4 : 0;
        card.write_count = mode == 5 ? O2N_CARD_BATCH / 2 : 0;
        card_yield_to_reads(&run_ns);
        assert(!run_ns && test_tick == end);
    }
    assert(g_card_quiet_yields == yields);
    card.raw_pending = 3;
    card.write_count = O2N_CARD_BATCH / 2 - 1;
    assert(card_write_pieces(&card, 0, card.input, 1, &run_ns));
    card.raw_pending = card.write_count = 0;
    const uint64_t quiet_ns = 2000000;
    assert(g_card_quiet_yields > yields);
    assert(run_ns == quiet_ns && test_tick == end + O2N_CARDQ_QUIET_TICKS);
    card.demand_count = 1;
    assert(card_read_slot(&card, 1, card.input, 1, o2n_zram_card_crc(disk + C, 1), true));
    card.demand_count = 0;
    assert(card_flush(&run_ns) && run_ns == 2 * quiet_ns);
    /* A fresh completion cannot replenish the remaining transaction time. */
    run_ns = O2N_CARDQ_RUN_PAUSE_NS - O2N_CARDQ_STEP_NS;
    g_o2n_cardq.demand_end = test_tick;
    o2n_cardq_read_completed(&g_o2n_cardq, test_tick);
    card_yield_to_reads(&run_ns);
    assert(run_ns == O2N_CARDQ_RUN_PAUSE_NS);
    assert(armTicksToNs(test_tick - g_o2n_cardq.demand_end) == O2N_CARDQ_STEP_NS);

    /* A demand that never drains cannot block the first piece or flush
       indefinitely. Rechecking the same transaction adds no extra pause. */
    card.demand_count = 1;
    card.raw_pending = 4;
    card.write_count = O2N_CARD_BATCH / 2;
    for (unsigned mode = 0; mode < 3; mode++) {
        g_card_urgent = mode == 1;
        test_commit.oom_want = mode == 2 ? O2N_WAIT_PRESSURE : 0;
        run_ns = 0;
        unsigned prior = writes;
        assert(card_write_pieces(&card, 0, card.input, 1, &run_ns));
        assert(writes == prior + 1 && run_ns == (mode ? 20000000u : 100000000u));
        uint64_t tick = test_tick;
        assert(card_flush(&run_ns) && test_tick == tick && !g_card_dirty);
    }
    /* Exhausting the quiet budget must still give an actual file-lock
       waiter a single bounded handoff. The whole transaction cap stands. */
    g_card_read_waiting = 1;
    run_ns = O2N_CARDQ_RUN_PAUSE_NS;
    uint64_t tick = test_tick;
    card_yield_to_reads(&run_ns);
    assert(armTicksToNs(test_tick - tick) == O2N_CARDQ_STEP_NS &&
           run_ns == O2N_CARDQ_RUN_PAUSE_NS);
    g_card_read_waiting = 0;
    card.raw_pending = card.write_count = 0;
    test_commit.oom_want = 0;
    card.demand_count = 0;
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
    assert(back(b, true) == O2N_COMMIT_RC_CARD);
    O2nCardRead r;
    assert(card.demand_count == 1 && o2n_card_read_begin(&z, &r, 0) && r.id == 2);
    assert(!o2n_card_read_begin(&z, &r, 0));
    memcpy(card.input, disk + r.slot * o2n_card_stride(&card), r.bytes);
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
    assert(o2n_zram_back(&z, &g, a, C, back) == O2N_COMMIT_RC_CARD);
    assert(o2n_card_read_begin(&z, &r, 0) && r.id == 1);
    read_finish(&r, true);
    assert(card.card_io_errors == 2 && o2n_gb_is_out(&g, a));
    assert(o2n_zram_back(&z, &g, a, C, back) == O2N_COMMIT_RC_CARD);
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
    memcpy(card.input, disk + r.slot * o2n_card_stride(&card), r.bytes);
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
    heap_writer_io();
    heap_emergency_writer();
    log_writer_io();
    yield_to_reads();
    early_write_backoff();
    demand_write_window();
    flush_failure_keeps_ram();
#endif
    finalized_pool();
    heap_spill();
    heap_batch();
    heap_shared();
    heap_read_queue();
    slab_fallback();
    slab_fallback_staging();
    fragmented_swap();
    expanded_raw_staging();
    raw_round_trip();
    raw_admission();
    raw_budget();
#ifdef O2N_TEST_THREADS
    assert(!pthread_mutex_init(&g_card_file_lock, NULL));
    overlapping_readers();
    raw_writer_io();
    manual_writer_io();
    assert(!pthread_mutex_destroy(&g_card_file_lock));
#endif
    return 0;
}
