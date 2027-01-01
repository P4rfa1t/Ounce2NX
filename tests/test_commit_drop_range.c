/* Link with src/common/commit.c. */
#include "o2n/commit.h"
#include "o2n/zram.h"
#include <assert.h>
#include <string.h>

#define CHUNK (1ull << 16)
#define BASE (4ull << 20)
static unsigned attempts;
static uint32_t map(uint64_t addr, uint64_t size)
{
    (void)addr;
    (void)size;
    return 0;
}

static uint32_t unmap(uint64_t addr, uint64_t size)
{
    attempts++;
    return size > CHUNK || addr == BASE + 64 * CHUNK;
}

static bool want(void *ctx, uint64_t idx)
{
    return idx != *(uint64_t *)ctx;
}

static uint8_t data[CHUNK];
static uint32_t missing, refused;

static uint32_t fill(uint64_t addr, uint64_t size)
{
    assert(addr == BASE && size == CHUNK);
    for (unsigned i = 0; i < CHUNK / O2N_COMMIT_PAGE; i++) {
        if (missing & (1u << i)) {
            memset(data + i * O2N_COMMIT_PAGE, 0, O2N_COMMIT_PAGE);
        }
    }
    missing = 0;
    return 0;
}

static uint32_t discard(uint64_t addr, uint64_t size)
{
    assert(addr >= BASE && addr + size <= BASE + CHUNK);
    assert(!(addr % O2N_COMMIT_PAGE) && !(size % O2N_COMMIT_PAGE));
    if (!refused) {
        missing |= ((1u << (size / O2N_COMMIT_PAGE)) - 1) << ((addr - BASE) / O2N_COMMIT_PAGE);
    }
    return refused;
}

static void partial_pages(void)
{
    O2nCommit c = {0};
    uint64_t bits = 0, holes = 0;
    uint32_t records[2] = {0};
    const uint64_t page = O2N_COMMIT_PAGE;
    assert(o2n_commit_init(&c, BASE, 2 * CHUNK, 16, &bits, fill));
    c.limit = c.cap;
    c.zrec = records;
    assert(o2n_commit_mark(&c, 0));
    assert(o2n_commit_drop_pages(&c, BASE, page, discard));
    o2n_commit_set_holes(&c, &holes);
    assert(o2n_commit_drop_pages(&c, BASE, 0, discard));
    assert(o2n_commit_drop_pages(&c, BASE + 1, page, discard));
    assert(o2n_commit_drop_pages(&c, BASE, page - 1, discard));
    assert(o2n_commit_drop_pages(&c, BASE, CHUNK, discard));
    assert(o2n_commit_drop_pages(&c, BASE + CHUNK - page, 2 * page, discard));
    assert(o2n_commit_drop_pages(&c, BASE + CHUNK, page, discard));
    assert(o2n_commit_drop_pages(&c, UINT64_MAX - page + 1, page, discard));
    const uint32_t protected[] = {O2N_ZREC_BUSY, O2N_ZREC_PROBE, 42, O2N_HEAP_CARD_BASE};
    for (unsigned i = 0; i < sizeof(protected) / sizeof(protected[0]); i++) {
        records[0] = protected[i];
        assert(o2n_commit_drop_pages(&c, BASE, page, discard));
        assert(records[0] == protected[i]);
    }
    records[0] = 0;
    assert(!holes && !missing);
    c.cutting = 1;
    uint64_t failed = 0;
    assert(o2n_commit_try_range(&c, BASE, page, &failed) == O2N_COMMIT_RC_LOCK);
    assert(o2n_commit_rc_retry(O2N_COMMIT_RC_LOCK) && !o2n_commit_rc_waits(O2N_COMMIT_RC_LOCK));
    assert(failed == BASE && o2n_commit_drop_pages(&c, BASE, page, discard));
    c.cutting = 0;
    c.filling = 1;
    assert(o2n_commit_drop_pages(&c, BASE, page, discard));
    c.filling = 0;
    refused = 7;
    assert(o2n_commit_drop_pages(&c, BASE, page, discard) == 7);
    refused = 0;
    assert(!c.cutting && !holes && !missing && !o2n_commit_unmapped(&c, BASE, CHUNK));
    memset(data, 0xa5, sizeof(data));
    assert(!o2n_commit_drop_pages(&c, BASE, 2 * page, discard));
    assert(!o2n_commit_drop_pages(&c, BASE + CHUNK - page, page, discard));
    refused = 7;
    assert(o2n_commit_drop_pages(&c, BASE + 3 * page, page, discard) == 7);
    assert(missing == 0x8003 && o2n_commit_has_holes(&c, BASE));
    assert(bits == 1 && c.chunks == 1 && !c.dropped && !c.reclaimed);
    assert(!o2n_commit_range(&c, BASE, page));
    assert(!missing && !holes);
    for (unsigned i = 0; i < CHUNK; i++) {
        assert(data[i] == (i < 2 * page || i >= CHUNK - page ? 0 : 0xa5));
    }
}

/* Interleave a pre-map with a whole-chunk release. The kernel skips the
   still-present mapping, then the repair after unmap runs out of RAM. */
static O2nCommit race;
static bool resident, starved;
static uint32_t race_map(uint64_t addr, uint64_t size)
{
    assert(addr == BASE && size == CHUNK);
    if (!resident && starved) {
        return O2N_COMMIT_RC_LIMIT;
    }
    resident = true;
    return 0;
}

static uint32_t race_unmap(uint64_t addr, uint64_t size)
{
    assert(resident && !o2n_commit_mapped(&race, addr));
    assert(!o2n_commit_range(&race, addr, size));
    resident = refused != 0;
    return refused;
}

static bool plain(uint64_t addr, uint64_t size) { return addr == BASE && size == CHUNK; }
static uint32_t protect(uint64_t addr, uint64_t size, bool rw)
{
    (void)rw;
    return !plain(addr, size);
}
static int zero(const void *p, size_t n) { return plain((uintptr_t)p, n); }

static void remap_race(void)
{
    const O2nReclaimOps ops = {plain, protect, race_unmap, zero};
    for (unsigned mode = 0; mode < 6; mode++) {
        uint64_t marks = 0, holes = 0;
        assert(o2n_commit_init(&race, BASE, CHUNK, 16, &marks, race_map));
        race.limit = race.cap;
        if (mode >= 3) {
            o2n_commit_set_holes(&race, &holes);
        }
        resident = true;
        assert(o2n_commit_mark(&race, 0));
        for (unsigned i = 0; i < 1000; i++) {
            starved = true;
            refused = i % 3 == 2 ? 7 : 0;
            if (mode % 3 == 0) {
                assert(o2n_commit_drop(&race, BASE, race_unmap) == refused);
            } else if (mode % 3 == 1) {
                O2nCommitDrops out;
                o2n_commit_drop_range(&race, BASE, CHUNK, race_unmap, NULL, NULL, &out);
                assert(out.refused == !!refused && out.dropped == !refused);
            } else {
                assert(o2n_commit_reclaim(&race, BASE, CHUNK, &ops) ==
                       (refused ? O2N_RECLAIM_FAILED : O2N_RECLAIM_DONE));
            }
            uint64_t failed = 0;
            if (!refused) {
                assert(o2n_commit_unmapped(&race, BASE, CHUNK) == CHUNK);
                assert(o2n_commit_try_range(&race, BASE, CHUNK, &failed) == O2N_COMMIT_RC_LIMIT);
                assert(failed == BASE && !resident);
            }
            starved = false;
            assert(!o2n_commit_range(&race, BASE, CHUNK) && resident);
            assert(race.chunks == 1 && marks == 1 && !holes && !race.dropping);
        }
    }
    refused = 0;
}

int main(void)
{
    partial_pages();
    remap_race();
    O2nCommit c = {0};
    uint64_t bits[2] = {0}, holes[2] = {0, 1};
    uint32_t records[68] = {0};
    assert(o2n_commit_init(&c, BASE, 68 * CHUNK, 16, bits, map));
    c.gave_up = 1;
    c.restore_gave_up = 2;
    c.restore_fail_far = BASE;
    assert(c.gave_up == 1 && c.restore_gave_up == 2);
    assert(!o2n_commit_release(&c, unmap));
    assert(!c.gave_up && !c.restore_gave_up && !c.restore_fail_far);
    c.limit = c.cap;
    c.zrec = records;
    c.holes = holes;
    records[61] = O2N_ZREC_BUSY;
    records[62] = 42;
    for (unsigned i = 58; i < 68; ++i) {
        assert(o2n_commit_mark(&c, i));
    }
    O2nCommitDrops result;
    uint64_t skip = 65;
    o2n_commit_drop_range(&c, BASE + 58 * CHUNK + 1, 10 * CHUNK - 2, unmap, want, &skip, &result);
    assert(result.kept == 3 && result.refused == 1 && result.dropped == 4);
    assert(attempts == 6 && c.chunks == 6 && c.dropped == 4);
    assert(bits[0] == ((1ull << 58) | (1ull << 61) | (1ull << 62)));
    assert(bits[1] == 11 && holes[1] == 1);
    assert(records[61] == O2N_ZREC_BUSY && records[62] == 42);
    o2n_commit_drop_range(&c, BASE + 66 * CHUNK, UINT64_MAX, unmap, NULL, NULL, &result);
    assert(result.dropped == 1 && bits[1] == 3);
    return 0;
}
