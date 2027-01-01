/* Bounded host model. Run directly in the C11 suite or via memory-stress.py.
   Only the mapping callbacks, clock, workload and SD device are simulated. */
#include "o2n/zram_pool.h"
#include "o2n/rt_heal.h"
#include "o2n/reclaim_sched.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define C O2N_GB_CHUNK
#define MIB (1ull << 20)
#define N 128u
#define S O2N_ZRAM_SLAB
static uint8_t guest[(N + 1) * C], arena[4 * MIB], disk[2 * MIB], reference[C];
static O2nZram z;
static O2nZramPage pages[N];
static O2nGiveback gb;
static uint64_t bits[N / 64];
static uint32_t versions[N], seed, rng, seconds, round_no, step;
static bool resident[N], slabs[sizeof(arena) / S], deny_restore, deny_drop;
static uint64_t room, budget, saves, restores, reads, writes, denied, peak_out, raw_saves;
static unsigned peak_slots, full, raw_pct;
static const char *phase;
static bool detailed;
static uint64_t virtual_ms;

/* In detailed mode stdout is a streaming CSV. Keep diagnostics separate. */
static void record(const char *action, int page, int slot, unsigned bytes)
{
    if (!detailed) return;
    O2nZramCard *c = z.card;
    printf("%s,%u,%u,%" PRIu64 ",%s,%d,%d,%u,%" PRIu64 ",%" PRIu64 ",%" PRIu64
           ",%u,%u,%u,%u,%u,%u\n", phase, round_no, step, virtual_ms, action, page, slot,
           bytes, room >> 10, (uint64_t)z.slabs >> 10, (uint64_t)gb.out >> 10,
           c->log.taken, c->log.free_pairs, c->raw_pending, c->demand_count,
           (unsigned)c->card_io_errors, (unsigned)z.slab_denied);
}

#define CHECK(cond) do { if (!(cond)) { \
    fprintf(stderr, "FAIL phase=%s seed=%" PRIu32 " round=%u step=%u line=%d: %s\n", \
            phase, seed, round_no, step, __LINE__, #cond); exit(1); \
} } while (0)

static uint32_t next(void)
{
    rng = rng * 1664525u + 1013904223u;
    return rng;
}

static uint32_t clock_seconds(void) { return seconds; }
static uint64_t address(unsigned i) { return z.base + i * C; }

/* Recreate the expected bytes without a second guest-size copy. */
static void pattern(uint8_t *p, unsigned i, uint32_t version)
{
    uint32_t x = seed ^ (version * 2654435761u) ^ (i * 1103515245u);
    unsigned noise = version % 100 < raw_pct ? (unsigned)C : (version >> 8) % 45000;
    memset(p, (int)(i + 1), C);
    for (unsigned j = 0; j < noise; j++) {
        x = x * 1664525u + 1013904223u;
        p[j] = x >> 24;
    }
}

static bool plain(uint64_t a, uint64_t n)
{
    return a >= z.base && a < address(N) && !(a % C) && n == C && resident[(a - z.base) / C];
}

static uint32_t protect(uint64_t a, uint64_t n, bool writable)
{
    (void)writable;
    return !plain(a, n);
}

static int zero(const void *data, size_t size)
{
    const uint8_t *p = data;
    for (size_t i = 0; i < size; i++) {
        if (p[i]) return 0;
    }
    return 1;
}

static uint32_t map(uint64_t a, uint64_t n)
{
    if (n == S) {
        if (a - z.arena >= sizeof(arena) || !o2n_zram_slab_allow(&z, room, n, true)) {
            z.slab_denied++;
            return O2N_COMMIT_RC_LIMIT;
        }
        CHECK(!slabs[(a - z.arena) / S]);
        slabs[(a - z.arena) / S] = true;
    } else {
        CHECK(n == C && a >= z.base && a < address(N) && !(a % C));
        if (room < n || deny_restore) return O2N_COMMIT_RC_LIMIT;
        CHECK(!resident[(a - z.base) / C]);
        resident[(a - z.base) / C] = true;
    }
    CHECK(room >= n);
    room -= n;
    return 0;
}

static uint32_t unmap(uint64_t a, uint64_t n)
{
    if (n == S) {
        CHECK(a - z.arena < sizeof(arena) && slabs[(a - z.arena) / S]);
        slabs[(a - z.arena) / S] = false;
    } else {
        CHECK(plain(a, n));
        if (deny_drop) return 1;
        resident[(a - z.base) / C] = false;
    }
    memset((void *)(uintptr_t)a, 0, n);
    room += n;
    return 0;
}

static const O2nReclaimOps ops = {plain, protect, unmap, zero};

static void init(const char *name, uint64_t headroom)
{
    phase = name;
    round_no = step = 0;
    virtual_ms = 0;
    seconds = 65510; /* cross the short timestamp wrap in the default run */
    memset(pages, 0, sizeof(pages));
    memset(bits, 0, sizeof(bits));
    memset(slabs, 0, sizeof(slabs));
    z = (O2nZram){.base = ((uintptr_t)guest + C - 1) & ~(C - 1), .arena = (uintptr_t)arena,
                  .count = N, .pages = pages, .map = map, .unmap = unmap};
    CHECK(o2n_gb_init(&gb, z.base, N * C, bits));
    O2nZramCardStorage *store = calloc(1, o2n_zram_card_storage_bytes(N, O2N_CARD_LAYOUT_LOG));
    CHECK(store);
    o2n_zram_card_init(&z, &store->card, store->links, sizeof(disk) / MIB);
    CHECK(z.card && z.card->packed_log && z.card->capacity == 64);
    o2n_zram_track(&z, z.base, N * C);
    z.seconds = clock_seconds;
    room = headroom;
    budget = room + N * C;
    for (unsigned i = 0; i < N; i++) {
        resident[i] = true;
        versions[i] = next();
        pattern((void *)(uintptr_t)address(i), i, versions[i]);
    }
}

static void audit(void)
{
    O2nZramCard *c = z.card;
    unsigned out = 0, mapped = 0, slots = 0, pairs = 0;
    for (unsigned i = 0; i < N; i++) {
        CHECK(resident[i] != o2n_gb_is_out(&gb, address(i)));
        CHECK((pages[i].bytes != 0) == !resident[i]);
        out += !resident[i];
    }
    for (unsigned i = 0; i < sizeof(arena) / S; i++) {
        CHECK(slabs[i] == !!z.mapped[i]);
        mapped += slabs[i];
    }
    for (unsigned i = 0; i < c->capacity; i += 2) {
        unsigned n = o2n_cardlog_is_taken(&c->log, i) + o2n_cardlog_is_taken(&c->log, i + 1);
        slots += n;
        pairs += !n;
    }
    CHECK(slots == c->log.taken && pairs == c->log.free_pairs);
    CHECK(z.chunks == out && gb.out == out * C && z.slabs == mapped * S);
    CHECK(room + z.slabs + (N - out) * C == budget);
    if (gb.out > peak_out) peak_out = gb.out;
    if (slots > peak_slots) peak_slots = slots;
    full += slots == c->capacity;
}

static void set_room(uint64_t bytes)
{
    audit();
    budget = budget - room + bytes; /* external game allocation or release */
    room = bytes;
}

static bool spill(bool durable)
{
    O2nZramCard *c = z.card;
    if (!o2n_zram_card_begin_mode(&z, seconds, true, O2N_CARD_BATCH, true)) return false;
    for (unsigned k = 0; k < c->write_count; k++) {
        O2nCardWrite *w = &c->writes[k];
        size_t offset = w->slot * o2n_card_stride(c);
        CHECK(offset + w->bytes <= sizeof(disk));
        const uint8_t *src = c->buffer + k * c->slot_bytes;
        w->crc = o2n_zram_card_crc(src, w->bytes);
        memcpy(disk + offset, src, durable ? w->bytes : w->bytes / 2);
        writes += durable;
        record(durable ? "write" : "torn_write", w->id - 1, w->slot, w->bytes);
    }
    o2n_zram_card_finish(&z, durable);
    record(durable ? "publish" : "rollback", -1, -1, 0);
    audit();
    return true;
}

static void read_one(bool corrupt)
{
    O2nCardRead r;
    CHECK(o2n_card_read_begin(&z, &r, 0) && r.demand);
    O2nZramCard *c = z.card;
    size_t offset = r.slot * o2n_card_stride(c);
    CHECK(offset + r.bytes <= sizeof(disk));
    memcpy(c->input, disk + offset, r.bytes);
    if (corrupt) c->input[r.bytes / 2] ^= 1;
    bool ok = o2n_zram_card_crc(c->input, r.bytes) == r.crc;
    CHECK(ok != corrupt && o2n_card_read_finish(&z, &r, ok));
    reads++;
    record(ok ? "read" : "crc_error", r.id - 1, r.slot, r.bytes);
}

static void verify(unsigned i)
{
    CHECK(resident[i]);
    pattern(reference, i, versions[i]);
    CHECK(!memcmp(reference, (void *)(uintptr_t)address(i), C));
}

static void restore(unsigned i)
{
    uint64_t a = address(i);
    if (o2n_zram_card_request(&z, a)) {
        CHECK(o2n_zram_card_request(&z, a) && z.card->demand_count == 1);
        CHECK(!o2n_zram_card_begin(&z, seconds, true, 1));
        read_one(false);
    }
    uint32_t rc = o2n_zram_restore(&z, a, seconds, true);
    if (rc) {
        CHECK(rc == O2N_COMMIT_RC_LIMIT && room < C && !resident[i] && pages[i].bytes);
        denied++;
        record("restore_denied", i, -1, C);
        set_room(C);
        record("external_relief", i, -1, C);
        CHECK(!o2n_zram_restore(&z, a, seconds, true));
    }
    CHECK(o2n_gb_forget(&gb, a, C) == C);
    verify(i);
    restores++;
    record("restore_verified", i, -1, C);
}

static void finish(void)
{
    set_room(N * C);
    record("cleanup", -1, -1, 0);
    for (unsigned i = 0; i < N; i++) {
        if (!resident[i]) restore(i);
        else verify(i);
    }
    audit();
    CHECK(!gb.out && !z.slabs && !z.chunks && !z.payload && !z.card->log.taken);
    CHECK(!z.card->card_bytes && !z.card->raw_pending && !o2n_card_pending(z.card));
    record("cleanup_verified", -1, -1, 0);
    free(z.card);
    z.card = NULL;
}

static void failures(void)
{
    for (unsigned torn = 0; torn < 2; torn++) {
        init(torn ? "torn-write" : "bad-read", 24 * MIB);
        versions[0] = 99;
        pattern((void *)(uintptr_t)z.base, 0, versions[0]);
        deny_drop = true;
        CHECK(o2n_zram_save(&z, &gb, z.base, seconds, &ops) == O2N_RECLAIM_FAILED);
        deny_drop = false;
        record("injected_unmap_denied", 0, -1, C);
        verify(0);
        audit();
        seconds += 600;
        virtual_ms += 600000;
        CHECK(o2n_zram_save(&z, &gb, z.base, seconds, &ops) == O2N_RECLAIM_DONE);
        saves++;
        record("save", 0, -1, pages[0].bytes);
        CHECK(spill(!torn));
        if (!torn) {
            CHECK(o2n_zram_card_request(&z, z.base));
            read_one(true);
            CHECK(!resident[0] && o2n_zram_card_request(&z, z.base));
            read_one(false);
        }
        CHECK(z.card->disabled && z.card->card_io_errors == 1);
        deny_restore = true;
        CHECK(o2n_zram_restore(&z, z.base, seconds, true) == O2N_COMMIT_RC_LIMIT);
        deny_restore = false;
        record("injected_restore_denied", 0, -1, C);
        CHECK(!resident[0] && pages[0].bytes);
        finish();
    }
}

static bool never(uint64_t deadline) { (void)deadline; return false; }

static void churn(unsigned rounds, uint64_t headroom, bool trace)
{
    init("churn", headroom);
    O2nRawSpill raw = {0};
    for (round_no = 1; round_no <= rounds; round_no++) {
        if (trace) {
            unsigned free_kib, delta_ms;
            CHECK(scanf("%u%u", &free_kib, &delta_ms) == 2 && free_kib <= 16777216 && delta_ms <= 86400000);
            headroom = (uint64_t)free_kib * 1024;
            virtual_ms += delta_ms;
        } else {
            virtual_ms += 31000;
        }
        seconds = 65510 + (uint32_t)(virtual_ms / 1000);
        set_room(headroom);
        step = 0;
        record("sample", -1, -1, 0);
        for (step = 0; step < N; step++) {
            unsigned i = (step * 73u + round_no * 11u) % N;
            uint64_t a = address(i);
            if (!(step % 16)) {
                raw.pass_used = 0;
                o2n_raw_spill_limit(&raw, 16);
                (void)o2n_raw_spill_budget(&raw, trace ? virtual_ms + 250 : virtual_ms + step * 20);
            }
            if (resident[i]) {
                verify(i);
                if (next() % 4 == 0) {
                    versions[i] = next();
                    pattern((void *)(uintptr_t)a, i, versions[i]);
                }
                o2n_card_raw_mode(z.card, room, true);
                O2nReclaimResult r = o2n_zram_save_hashed(&z, &gb, a, seconds, &ops,
                                    o2n_gb_hash((const void *)(uintptr_t)a, C), &raw);
                if (r == O2N_RECLAIM_DONE) {
                    saves++;
                    raw_saves += pages[i].bytes == UINT16_MAX;
                    bool uncompressed = pages[i].bytes == UINT16_MAX;
                    record(uncompressed ? "save_raw" : "save", i, -1, uncompressed ? C : pages[i].bytes);
                } else {
                    record(r == O2N_RECLAIM_BUSY ? "busy" : "not_saved", i, -1, C);
                    CHECK(r == O2N_RECLAIM_BUSY || r == O2N_RECLAIM_NOT_ZERO);
                    verify(i);
                }
            } else if ((next() >> 16) % 4 != 0) {
                restore(i);
            }
            if (step % 16 == 15) {
                spill(true);
                audit();
            }
        }
        if (round_no % 4 == 0) {
            o2n_zram_compact(&z, 2, never, 0);
            record("compact", -1, -1, 0);
            audit();
        }
        if (detailed) CHECK(!fflush(stdout));
    }
    finish();
}

static void boundaries(void)
{
    phase = "limits";
    for (unsigned i = 0; i <= 8192; i++) {
        uint64_t left = i * 4096ull;
        O2nGbAttempt a = {.available = left, .need = C};
        CHECK(o2n_gb_phys_fits(left, C) == (left >= 16 * MIB + C));
        CHECK(o2n_gb_sync_fits(left, 57 * C) == (left >= 4 * MIB + 57 * C));
        CHECK(o2n_rt_short_retry(o2n_rt_stall_stamp(3, 30), 3, 100, a, true, false) == (left < O2N_GB_FAULT_RESERVE));
        CHECK(!o2n_rt_short_retry(o2n_rt_stall_stamp(3, 30), 3, 100, a, false, false));
        CHECK(o2n_reclaim_sched_tier(left, false, false, true) == O2N_SCHED_OOM);
    }
}

int main(int argc, char **argv)
{
    unsigned rounds = argc > 1 ? (unsigned)strtoul(argv[1], NULL, 10) : 4;
    seed = rng = argc > 2 ? (uint32_t)strtoul(argv[2], NULL, 10) : 12345;
    uint64_t kib = argc > 3 ? strtoull(argv[3], NULL, 10) : 240;
    unsigned noise = argc > 4 ? (unsigned)strtoul(argv[4], NULL, 10) : 35;
    if (!rounds || rounds > 100000 || kib > 1048576 || noise > 100) return 2;
    detailed = argc > 6 && !strcmp(argv[6], "csv");
    if (detailed) puts("phase,round,step,time_ms,action,page,slot,bytes,free_kib,slabs_kib,out_kib,"
                       "slots,free_pairs,raw_pending,demand,io_errors,slab_denied");
    boundaries();
    failures();
    raw_pct = noise;
    churn(rounds, kib * 1024, argc > 5 && !strcmp(argv[5], "trace"));
    CHECK(saves == restores);
    if (detailed) CHECK(!fflush(stdout));
    fprintf(detailed ? stderr : stdout, "rounds=%u seed=%u free_kib=%" PRIu64 " raw_pct=%u saved=%" PRIu64
           " restored=%" PRIu64 " raw=%" PRIu64 " reads=%" PRIu64 " writes=%" PRIu64
           " denied=%" PRIu64 " peak_out_kib=%" PRIu64 " peak_slots=%u full_checks=%u residual_kib=0\n",
           rounds, seed, kib, noise, saves, restores, raw_saves, reads, writes, denied,
           peak_out >> 10, peak_slots, full);
    return 0;
}
