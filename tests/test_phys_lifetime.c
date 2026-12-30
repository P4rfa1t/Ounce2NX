#include <assert.h>
#include <string.h>

#include "o2n/giveback.h"

#define PAGE O2N_COMMIT_PAGE
#define BASE UINT64_C(0x2fa0000000)
#define N 256u

static O2nPhysLife life;
static uint32_t model[N];
static uint32_t seed = 431;

static uint32_t random_word(void)
{
    seed = seed * 1664525u + 1013904223u;
    return seed;
}

static void compare_pages(void)
{
    uint32_t mapped = 0;
    for (unsigned i = 0; i < N; i++) {
        assert(o2n_phys_serial(&life, BASE + i * PAGE, PAGE) == model[i]);
        mapped += !!model[i];
    }
    assert(life.pages == mapped && !life.missed && !life.grouped);
    for (unsigned i = 0; i < life.count; i++) {
        O2nPhysRange *r = &life.ranges[i];
        assert(r->first < r->end && r->root <= r->first && r->serial);
        assert(!i || life.ranges[i - 1].end <= r->first);
    }
}

static void interleaved(void)
{
    for (unsigned t = 0; t < 20000; t++) {
        unsigned start = (random_word() >> 16) % N;
        unsigned count = 1 + (random_word() >> 16) % (N - start);
        uint64_t addr = BASE + start * PAGE;
        if (random_word() & 1) {
            unsigned added = 0;
            uint32_t serial = life.serial;
            for (unsigned i = start; i < start + count; ++i) {
                if (!model[i]) {
                    model[i] = serial + 1;
                    added++;
                }
            }
            o2n_phys_mapped(&life, addr, count * PAGE, added * PAGE);
            assert(life.serial == serial + !!added);
            assert(o2n_phys_covers(&life, life.serial, addr, count * PAGE));
            assert(o2n_phys_covers(&life, serial, addr, count * PAGE) == !added);
        } else {
            o2n_phys_unmapped(&life, addr, count * PAGE);
            memset(model + start, 0, count * sizeof(*model));
            assert(!o2n_phys_covers(&life, life.serial, addr, PAGE));
        }
        compare_pages();
    }
}

#define POOL UINT64_C(0x49cb490000)
#define MIB (1u << 20)

static void live_pool(void (*visit)(void *, uint64_t, uint64_t), void *ctx)
{
    visit(ctx, POOL, MIB);
}

static void pool_compaction(void)
{
    memset(&life, 0, sizeof(life));
    life.pools = live_pool;
    o2n_phys_mapped(&life, POOL, MIB, MIB);
    uint32_t epoch = life.serial;
    o2n_phys_mapped(&life, POOL - PAGE, PAGE, PAGE);
    o2n_phys_mapped(&life, POOL + MIB, PAGE, PAGE);
    for (unsigned i = 0; i < O2N_PHYS_RANGES; i++) {
        o2n_phys_mapped(&life, BASE + i * PAGE, PAGE, PAGE);
    }
    assert(life.grouped && !life.missed && o2n_phys_covers(&life, epoch, POOL, MIB));
    assert(!o2n_phys_covers(&life, epoch, POOL, MIB + PAGE));
    o2n_phys_unmapped(&life, POOL + PAGE, PAGE);
    assert(!o2n_phys_latest(&life, POOL, MIB));
    o2n_phys_mapped(&life, POOL + PAGE, PAGE, PAGE);
    assert(!o2n_phys_covers(&life, epoch, POOL, MIB));
}

static void saturation(void)
{
    /* A map far from a live 2 MiB GPU pool forces index compaction. */
    memset(&life, 0, sizeof(life));
    for (unsigned i = 0; i < O2N_PHYS_RANGES; i++) {
        o2n_phys_mapped(&life, BASE + i * PAGE, PAGE, PAGE);
    }
    uint32_t epoch = life.serial;
    o2n_phys_mapped(&life, BASE + O2N_PHYS_RANGES * PAGE, PAGE, PAGE);
    assert(life.grouped && o2n_phys_covers(&life, epoch, BASE, 512 * PAGE));
    assert(!o2n_phys_covers(&life, epoch, BASE + O2N_PHYS_RANGES * PAGE, PAGE));
    o2n_phys_unmapped(&life, BASE + PAGE, PAGE);
    assert(!o2n_phys_covers(&life, epoch, BASE, 512 * PAGE));
    o2n_phys_mapped(&life, BASE + PAGE, PAGE, PAGE);
    assert(!o2n_phys_covers(&life, epoch, BASE, 512 * PAGE));

    memset(&life, 0, sizeof(life));
    for (unsigned i = 0; i < 60000; i++) {
        o2n_phys_mapped(&life, BASE + i * PAGE, PAGE, PAGE);
    }
    assert(life.grouped && !life.missed && life.pages == 60000);
    assert(!o2n_phys_covers(&life, 1, BASE, PAGE));
    assert(o2n_phys_covers(&life, life.serial, BASE, 60000 * PAGE));
    memset(&life, 0, sizeof(life));
    for (unsigned i = 0; i < O2N_PHYS_RANGES; i++) {
        o2n_phys_mapped(&life, BASE + i * 4 * PAGE, 3 * PAGE, 3 * PAGE);
    }
    assert(life.peak == 8192 && !life.grouped && !life.missed);
    o2n_phys_unmapped(&life, BASE + PAGE, PAGE);
    assert(life.missed == 1 && life.pages == 3 * O2N_PHYS_RANGES - 2);
    assert(o2n_phys_serial(&life, BASE, PAGE) == 1);
    assert(!o2n_phys_serial(&life, BASE + PAGE, PAGE));
    assert(!o2n_phys_serial(&life, BASE + 2 * PAGE, PAGE));
    assert(o2n_phys_serial(&life, BASE + 4 * PAGE, PAGE) == 2);
    o2n_phys_mapped(&life, BASE + PAGE, PAGE, PAGE);
    assert(life.missed == 2 && !o2n_phys_serial(&life, BASE + PAGE, PAGE));
    life.serial = UINT32_MAX;
    o2n_phys_unmapped(&life, BASE, PAGE);
    o2n_phys_mapped(&life, BASE, PAGE, PAGE);
    assert(!o2n_phys_serial(&life, BASE, PAGE) && life.serial == UINT32_MAX);
}

int main(void)
{
    assert(sizeof(life.ranges) == 131072);
    assert(sizeof(O2nGbKept) == 24);
    assert(!o2n_phys_serial(NULL, BASE, PAGE));
    assert(!o2n_phys_serial(&life, BASE, 0));
    assert(!o2n_phys_serial(&life, UINT64_MAX - PAGE + 1, PAGE));
    assert(!o2n_phys_covers(&life, 1, BASE + 1, PAGE));
    /* A chunk spanning two roots stays eligible for sampling. Replacing
       its older half must invalidate a previous sample of the whole. */
    o2n_phys_mapped(&life, BASE, 8 * PAGE, 8 * PAGE);
    o2n_phys_mapped(&life, BASE + 8 * PAGE, 8 * PAGE, 8 * PAGE);
    assert(!o2n_phys_serial(&life, BASE, 16 * PAGE));
    assert(o2n_phys_latest(&life, BASE, 16 * PAGE) == 2);
    o2n_phys_unmapped(&life, BASE + PAGE, PAGE);
    assert(!o2n_phys_latest(&life, BASE, 16 * PAGE));
    o2n_phys_mapped(&life, BASE + PAGE, PAGE, PAGE);
    assert(o2n_phys_latest(&life, BASE, 16 * PAGE) == 3);
    assert(!o2n_phys_covers(&life, 2, BASE, 16 * PAGE));
    memset(&life, 0, sizeof(life));
    interleaved();
    saturation();
    pool_compaction();
    return 0;
}
