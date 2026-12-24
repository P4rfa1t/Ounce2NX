/* Link with src/common/commit.c. */
#include "o2n/commit.h"
#include <assert.h>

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

int main(void)
{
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
