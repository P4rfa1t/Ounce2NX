#include "lzram_store.h"
#include "o2n/codec.h"
#include "o2n/zram.h"
#include <assert.h>
#include <lz4.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#define PAGE O2N_ZTAIL_PAGE
static O2nLzStore pool;
static uint8_t *mem, used[16384], mapped[16384];
static uint64_t bits[256], tails[256];
static bool fail_map, fail_unmap;
static uint8_t raw[65536], encoded[49152], scratch[49152], decoded[65536];

static uint32_t change(uint64_t addr, uint64_t bytes, bool map)
{
    uint64_t off = addr - pool.store;
    assert(!(off % PAGE) && bytes && !(bytes % PAGE));
    assert(off / PAGE + bytes / PAGE <= pool.npages - ZRAM_RESERVE_PAGES);
    for (uint32_t i = off / PAGE; i < (off + bytes) / PAGE; ++i) {
        assert(page_used(&pool, i) && mapped[i] != map);
    }
    if (map ? fail_map : fail_unmap) {
        return 1;
    }
    memset(mapped + off / PAGE, map, bytes / PAGE);
    memset(mem + off, map ? 0 : 0xdd, bytes);
    return 0;
}

uint32_t o2n_commit_svc_map(uint64_t addr, uint64_t bytes) { return change(addr, bytes, true); }
uint32_t o2n_commit_svc_unmap(uint64_t addr, uint64_t bytes) { return change(addr, bytes, false); }

static uint32_t put(uint32_t n, bool share)
{
    encoded[0] = (uint8_t)(n - 2);
    encoded[1] = (uint8_t)((n - 2) >> 8);
    bool failed;
    uint32_t rec = o2n_lzstore_put(&pool, encoded, n, share, &failed);
    assert(!failed && rec && !o2n_heap_card_record(rec));
    return rec;
}

static void roundtrip(unsigned prefix)
{
    uint32_t seed = 17;
    memset(raw, 0, sizeof(raw));
    for (unsigned i = 0; i < prefix; ++i) {
        seed = seed * 1664525u + 1013904223u;
        raw[i] = (uint8_t)(seed >> 24);
    }
    int n = LZ4_compress_default((const char *)raw, (char *)encoded + 2, sizeof(raw), sizeof(encoded) - 2);
    assert(n > 0);
    uint32_t rec = put(n + 2, true), charge;
    assert(o2n_ztail_record(rec));
    /* A failed restore must leave both pieces readable on retry. */
    assert(!o2n_lzstore_read(&pool, rec, scratch, n + 1, NULL));
    for (unsigned i = 0; i < 2; ++i) {
        memset(scratch, 0, sizeof(scratch));
        const uint8_t *b = o2n_lzstore_read(&pool, rec, scratch, sizeof(scratch), &charge);
        assert(b && !memcmp(b, encoded, n + 2));
        assert(o2n_lz4_decompress(b + 2, n, decoded, sizeof(decoded)) == sizeof(raw));
        assert(!memcmp(raw, decoded, sizeof(raw)));
    }
    assert(charge == pool.store_pages * PAGE);
    assert(o2n_lzstore_free(&pool, rec, false) == charge - PAGE);
    assert(o2n_lzstore_sweep(&pool, 8) == PAGE && !pool.store_pages);
}

static uint32_t records[8];

static void *give(void *arg)
{
    uint32_t rec = *(uint32_t *)arg;
    const uint8_t *p = o2n_lzstore_read(&pool, rec, NULL, 512, NULL);
    assert(p && p[2] == (uint32_t *)arg - records);
    assert(o2n_lzstore_free(&pool, rec, false) == 0);
    return NULL;
}

static void check(unsigned mib)
{
    memset(bits, 0, sizeof(bits));
    memset(mapped, 0, sizeof(mapped));
    mem = malloc(mib << 20);
    assert(mem);
    pool = (O2nLzStore){.store = (uintptr_t)mem, .pages = bits, .npages = mib * 256};
    uint32_t limit = pool.npages - ZRAM_RESERVE_PAGES;
    o2n_ztail_init(&pool.tails, used, tails, limit);
    assert(!o2n_ztail_record(O2N_ZREC_BUSY) && !o2n_ztail_record(O2N_ZREC_PROBE));
    assert(!o2n_ztail_record(O2N_HEAP_CARD_BASE + O2N_CARD_LOG_SLOTS - 1));
    roundtrip(0);
    roundtrip(8192);
    for (uint32_t n = 3; n <= sizeof(encoded); ++n) {
        uint32_t pages, units;
        o2n_ztail_split(n, &pages, &units);
        assert(units < 8 && pages * 8 + units == (n + 511) / 512);
    }
    uint32_t a = put(3585, true), b = put(4096, true), c = put(513, false);
    assert(!o2n_ztail_record(a) && !o2n_ztail_record(b) && !o2n_ztail_record(c));
    assert(o2n_lzstore_free(&pool, a, false) == PAGE);
    assert(o2n_lzstore_free(&pool, b, false) == PAGE);
    assert(o2n_lzstore_free(&pool, c, false) == PAGE);
    pool.cursor = limit - 1;
    for (unsigned i = 0; i < 8; ++i) {
        encoded[2] = (uint8_t)i;
        records[i] = put(512, true);
        assert(used[limit - 1] == (1u << (i + 1)) - 1);
    }
    assert(pool.store_pages == 1 && pool.live == 8 && pool.units == 8);
    assert(!page_used(&pool, limit) && !o2n_lzstore_sweep(&pool, 8));
    pthread_t threads[8];
    for (unsigned i = 0; i < 8; ++i) assert(!pthread_create(&threads[i], NULL, give, &records[i]));
    for (unsigned i = 0; i < 8; ++i) assert(!pthread_join(threads[i], NULL));
    assert(!pool.live && !pool.units && o2n_lzstore_sweep(&pool, 8) == PAGE);
    assert(!pool.store_pages && !pool.tails.nmapped);

    /* Fail both a fresh run and a private prefix with an already leased tail. */
    bool failed;
    fail_map = true;
    assert(!o2n_lzstore_put(&pool, encoded, 4200, true, &failed) && failed);
    assert(!pool.store_pages && !pool.tails.nmapped);
    fail_map = false;
    pool.cursor = 0;
    a = put(512, true);
    fail_map = true;
    assert(!o2n_lzstore_put(&pool, encoded, 4200, true, &failed) && failed);
    assert(used[0] == 1 && pool.store_pages == 1 && !page_used(&pool, 1));
    fail_map = false;
    pool.cursor = limit - 1;
    b = put(4200, true);
    uint32_t charge;
    assert(o2n_lzstore_read(&pool, b, scratch, 4200, &charge) == scratch);
    assert(!memcmp(scratch, encoded, 4200) && charge == PAGE);
    assert(!o2n_lzstore_free(&pool, a, false) && !o2n_lzstore_sweep(&pool, 8));
    assert(o2n_lzstore_read(&pool, b, scratch, 4200, NULL) == scratch && !memcmp(scratch, encoded, 4200));
    assert(o2n_lzstore_free(&pool, b, false) == PAGE);
    assert(o2n_lzstore_sweep(&pool, 8) == PAGE);
    a = put(4200, true);
    b = put(3584, true);
    c = put(3584, true);
    assert(o2n_lzstore_free(&pool, a, true) == PAGE && pool.debt == PAGE);
    assert(!o2n_lzstore_free(&pool, b, false) && !o2n_lzstore_free(&pool, c, false));
    assert(o2n_lzstore_sweep(&pool, 1) == PAGE && pool.store_pages == 1);
    fail_unmap = true;
    assert(!o2n_lzstore_sweep(&pool, 8) && pool.quarantined == 1 && pool.store_pages == 1);
    fail_unmap = false;
    assert(!pool.tails.nmapped);
    unsigned occupied = 0;
    for (uint32_t i = 0; i < limit; ++i) {
        assert(page_used(&pool, i) == !!mapped[i]);
        occupied += mapped[i];
    }
    assert(occupied == 1);
    memset(bits, 0xff, limit / 8);
    assert(!o2n_lzstore_put(&pool, encoded, 4200, true, &failed) && !failed);
    assert(!page_used(&pool, limit));
    free(mem);
}

int main(void)
{
    check(32);
    check(64);
    return 0;
}
