#include <assert.h>
#include <stdio.h>

#include "o2n/texture_size.h"

static _Alignas(4096) uint8_t storage[16384];
static NvnPool pool = {.magic = NVN_POOL_MAGIC, .mem = storage, .size = sizeof(storage),
                       .flags = O2N_CUT_MIXED_FLAGS};
static const NvnTex asset = {.pool = &pool, .target = NVN_TARGET_2D, .format = 0x44,
                             .width = 4096, .height = 4096, .depth = 1, .levels = 13};
static O2nCutStat stats[O2N_CUT_REASONS];

static void expect(O2nCutReason actual, O2nCutReason expected)
{
    assert(actual == expected);
    uint64_t count = stats[actual].count, bytes = stats[actual].bytes;
    o2n_cut_record(stats, actual, UINT64_C(0x100000200));
    assert(stats[actual].count == count + (actual != O2N_CUT_OK));
    assert(stats[actual].bytes == bytes + (actual ? UINT64_C(0x100000200) : 0));
}

static void candidate(NvnTex t, O2nCutReason expected)
{
    uint32_t k;
    expect(o2n_cut_candidate(&t, 512, false, &k), expected);
    assert(k == (expected == O2N_CUT_OK ? 3u : 0u));
}

static unsigned missing;
static bool writable(uint64_t addr, uint64_t size)
{
    return addr == (uintptr_t)(storage + 512) && size == 12288;
}

static bool mapped(const void *addr)
{
    return (size_t)((const uint8_t *)addr - storage) / 4096 != missing;
}

static uint64_t signature(const uint8_t *p, uint64_t size)
{
    assert(missing > 3);
    return size ? *p : 0;
}

static bool reclaimable(uint64_t addr)
{
    return addr >= 4096 && addr < 8192;
}

int main(void)
{
    assert(pool.flags == 0xe2);
    candidate(asset, O2N_CUT_OK);
    NvnTex t = asset;
    for (uint32_t f = 0x41; f <= 0x94; f++) {
        t.format = f;
        candidate(t, f <= 0x50 || f >= 0x79 ? O2N_CUT_OK : O2N_CUT_NOT_BC);
    }
    t.format = 0x4e;
    t.flags = NVN_TEX_IMAGE;
    candidate(t, O2N_CUT_OK);
    const uint32_t excluded[] = {NVN_TEX_COMPRESSIBLE, NVN_TEX_DISPLAY, NVN_TEX_LINEAR,
                                 NVN_TEX_LINEAR_RENDER_TARGET, NVN_TEX_VIDEO_DECODE,
                                 NVN_TEX_MINIMAL_LAYOUT, 0x80000000u};
    for (unsigned i = 0; i < sizeof(excluded) / sizeof(*excluded); i++) {
        t.flags = excluded[i];
        candidate(t, O2N_CUT_TEX_FLAGS);
    }
    t = asset;
    t.flags = NVN_TEX_SPARSE;
    candidate(t, O2N_CUT_SPARSE);
    t = asset;
    t.has_layout = 1;
    t.layout[1] = 1;
    candidate(t, O2N_CUT_SPARSE);
    t.layout[1] = 0;
    t.layout[0] = 6;
    candidate(t, O2N_CUT_LAYOUT);
    t.layout[0] = 4;
    t.format = 0x6d; /* RGBX8 */
    uint32_t k;
    expect(o2n_cut_candidate(&t, 512, false, &k), O2N_CUT_NOT_BC);
    expect(o2n_cut_candidate(&t, 512, true, &k), O2N_CUT_DEPTH);
    expect(o2n_cut_candidate(&t, 0, false, &k), O2N_CUT_LIMIT);
    pool.flags = NVN_POOL_CPU_CACHED | NVN_POOL_GPU_CACHED;
    expect(o2n_cut_candidate(&t, 512, false, &k), O2N_CUT_OK);
    pool.flags |= NVN_POOL_COMPRESSIBLE;
    candidate(asset, O2N_CUT_POOL_FLAGS);
    pool.flags = O2N_CUT_MIXED_FLAGS | NVN_POOL_VIRTUAL;
    candidate(asset, O2N_CUT_POOL_FLAGS);
    pool.flags = O2N_CUT_MIXED_FLAGS | NVN_POOL_PHYSICAL;
    candidate(asset, O2N_CUT_POOL_FLAGS);
    pool.flags = O2N_CUT_MIXED_FLAGS;
    t = asset;
    t.levels = 1;
    candidate(t, O2N_CUT_SINGLE_MIP);
    t.levels = 14;
    candidate(t, O2N_CUT_LAYOUT);
    t = asset;
    t.width--;
    candidate(t, O2N_CUT_NPOT);
    t = asset;
    t.target = NVN_TARGET_2D_ARRAY;
    candidate(t, O2N_CUT_SHAPE);
    t = asset;
    t.samples = 4;
    candidate(t, O2N_CUT_SHAPE);
    t = asset;
    t.depth = 2;
    candidate(t, O2N_CUT_SHAPE);
    t = asset;
    t.off = -1;
    candidate(t, O2N_CUT_STORAGE);
    for (uint8_t state = 0; state <= 3; state++) {
        if (state == 1) {
            continue;
        }
        expect(o2n_cut_tests(pool.flags, state, 1, 1), O2N_CUT_SELFTEST);
        expect(o2n_cut_tests(pool.flags, 1, state, 1), O2N_CUT_CPU_TEST);
        expect(o2n_cut_tests(pool.flags, 1, 1, state), O2N_CUT_MIXED_TEST);
    }
    expect(o2n_cut_tests(pool.flags, 1, 1, 1), O2N_CUT_OK);
    expect(o2n_cut_tests(NVN_POOL_CPU_NO_ACCESS, 1, 0, 0), O2N_CUT_OK);
    expect(o2n_cut_tests(NVN_POOL_CPU_CACHED, 3, 0, 0), O2N_CUT_OK);
    expect(o2n_cut_layout(&asset, 8192, 4096, 4096, 512, 512, 512), O2N_CUT_OK);
    expect(o2n_cut_layout(&asset, 8192, 4096, 3584, 512, 512, 512), O2N_CUT_LAYOUT);
    expect(o2n_cut_layout(&asset, 8192, 4096, 4096, 512, 256, 512), O2N_CUT_LAYOUT);
    expect(o2n_cut_layout(&asset, 8192, 4095, 4097, 512, 512, 512), O2N_CUT_LAYOUT);
    t.off = 1;
    expect(o2n_cut_layout(&t, 8192, 4096, 4096, 512, 512, 512), O2N_CUT_LAYOUT);
    t.off = 12288;
    expect(o2n_cut_layout(&t, 8192, 4096, 4096, 512, 512, 512), O2N_CUT_STORAGE);
    expect(o2n_cut_prior(4096, 0, 8192), O2N_CUT_ALIAS);
    expect(o2n_cut_prior(4096, 4096, 8192), O2N_CUT_OK);
    expect(o2n_cut_prior(4096, 0, 4096), O2N_CUT_OK);
    expect(o2n_cut_reclaim(4096, 4096, reclaimable), O2N_CUT_OK);
    expect(o2n_cut_reclaim(4096, 4097, reclaimable), O2N_CUT_RECLAIM);
    expect(o2n_cut_reclaim(4095, 4096, reclaimable), O2N_CUT_RECLAIM);
    assert(o2n_cut_mip_boundary(4096, 4096, 6144, 8192, 2048));
    assert(!o2n_cut_mip_boundary(4096, 4096, 6144, 8192, 1024));
    assert(!o2n_cut_mip_boundary(4096, 4096, 6145, 8192, 2049));
    assert(!o2n_cut_mip_boundary(4096, 6144, 6144, 8192, 2048));
    assert(!o2n_cut_mip_boundary(4096, 6144, 8192, 8192, 4096));
    expect(o2n_cut_tail(storage, 12288, writable, mapped, signature), O2N_CUT_UNMAPPED);
    for (missing = 0; missing < 4; missing++) {
        expect(o2n_cut_tail(storage + 512, 12288, writable, mapped, signature), O2N_CUT_UNMAPPED);
    }
    expect(o2n_cut_tail(storage + 512, 12288, writable, mapped, signature), O2N_CUT_ZERO);
    storage[512] = 1;
    expect(o2n_cut_tail(storage + 512, 12288, writable, mapped, signature), O2N_CUT_OK);
    for (unsigned i = 1; i < O2N_CUT_REASONS; i++) {
        assert(stats[i].count && stats[i].bytes == stats[i].count * UINT64_C(0x100000200));
    }
    puts("tex_cut gates and rejection totals passed");
    return 0;
}
