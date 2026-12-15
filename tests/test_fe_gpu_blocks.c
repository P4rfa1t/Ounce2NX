#include <assert.h>
#include <stdio.h>

#define O2N_NVN_HOST_TEST
#include "../src/runtime/nvn_priv.h"

#define KIB 1024ull
#define MIB (1024 * KIB)

static O2nNvnRangeBounds resident(void *ctx, uint64_t off, bool padding)
{
    (void)padding;
    O2nNvnRangeBounds run = *(O2nNvnRangeBounds *)ctx;
    return off >= run.lo && off < run.hi ? run : (O2nNvnRangeBounds){0};
}

static void whole_pool(void)
{
    const uint32_t flags[] = {0x21, 0x22, 0x24};
    O2nNvnRangeBounds need = {704 * KIB, 720 * KIB}, none = {0};
    for (unsigned i = 0; i < 3; i++) {
        uint64_t window = o2n_nvn_range_window(flags[i], false, 256);
        assert(window == (i ? 2 * MIB : 256 * KIB));
        assert(o2n_nvn_plain_pool(flags[i]));
        for (uint64_t size = 736 * KIB; size <= 2 * MIB; size += 4096) {
            O2nNvnRangeBounds pool = {0, size};
            uint64_t cap = o2n_nvn_growth_cap(size, window, true, false, false, false, false);
            O2nNvnRangeBounds block = o2n_nvn_range_resident(need, pool, none, cap, 4096,
                                                              resident, &pool);
            assert(block.lo == 0 && block.hi == size);
            assert(o2n_nvn_range_covers(block, need, 4096));
        }
        uint64_t cap = o2n_nvn_growth_cap(3 * MIB, window, true, false, false, false, false);
        assert(cap == (i ? NVN_RANGE_COALESCE_CAP : 256 * KIB));
    }
    assert(!o2n_nvn_plain_pool(0xe2));
}

static void exclusions(void)
{
    uint64_t window = o2n_nvn_range_window(0x21, false, 256);
    O2nNvnRangeBounds pool = {0, 2 * MIB}, mip0 = {0, MIB};
    O2nNvnRangeBounds need = {MIB, MIB + 4096};
    assert(!o2n_nvn_growth_cap(pool.hi, window, true, true, false, false, false));
    assert(!o2n_nvn_growth_cap(pool.hi, window, true, false, true, false, false));
    assert(!o2n_nvn_growth_cap(pool.hi, window, true, false, false, true, false));
    assert(!o2n_nvn_growth_cap(pool.hi, window, true, false, false, false, true));
    O2nNvnRangeBounds block = o2n_nvn_range_resident(need, pool, mip0, pool.hi, 4096,
                                                     resident, &pool);
    assert(block.lo == mip0.hi && !o2n_nvn_range_overlaps(block, mip0));
    O2nNvnRangeBounds run = {MIB, MIB + 64 * KIB};
    block = o2n_nvn_range_resident(need, pool, (O2nNvnRangeBounds){0}, pool.hi, 4096,
                                   resident, &run);
    assert(block.lo == run.lo && block.hi == run.hi);
    assert(o2n_nvn_growth_pressure(true, 0, 512 * MIB, 128 * MIB));
    assert(o2n_nvn_growth_pressure(false, 384 * MIB, 512 * MIB, 128 * MIB));
    assert(o2n_nvn_growth_pressure(false, 513 * MIB, 512 * MIB, 128 * MIB));
    assert(!o2n_nvn_growth_pressure(false, 128 * MIB, 512 * MIB, 128 * MIB));
}

static void sync_poll(void)
{
    assert(!o2n_nvn_sync_current(3, 2, false));
    assert(!o2n_nvn_sync_current(0, UINT32_MAX, false));
    assert(!o2n_nvn_sync_current(2, 3, false));
    assert(!o2n_nvn_sync_current(3, 3, true));
    assert(o2n_nvn_sync_current(3, 3, false));
    assert(!o2n_nvn_sync_ready(0, false, false));
    assert(!o2n_nvn_sync_ready(1, true, false));
    assert(!o2n_nvn_sync_ready(1, false, true));
    assert(o2n_nvn_sync_ready(1, true, true));
    assert(o2n_nvn_sync_ready(2, false, true));
    assert(o2n_nvn_sync_ready(0, false, true));
}

int main(void)
{
    whole_pool();
    exclusions();
    sync_poll();
    puts("FE GPU blocks and sync poll passed");
    return 0;
}
