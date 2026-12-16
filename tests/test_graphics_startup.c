/* gcc -std=c11 -Wall -Wextra -Werror -Iinclude -Isrc/runtime tests/test_graphics_startup.c */
#include <assert.h>
#include <stdio.h>

#include "nvn_range.h"
#include "vi_frame.h"

static void frame_number(void)
{
    const int layer = 1, other = 2;
    uint64_t n = UINT64_MAX;
    assert(o2n_vi_latest_frame(&n, &layer, &layer, true, 0, 42) == 0 && n == 0);
    assert(o2n_vi_latest_frame(&n, &layer, &layer, true, 7, 42) == 0 && n == 7);
    assert(o2n_vi_latest_frame(&n, &other, &layer, true, 8, 42) == 42);
    assert(o2n_vi_latest_frame(&n, NULL, NULL, true, 8, 42) == 42);
    assert(o2n_vi_latest_frame(&n, &layer, &layer, false, 8, 42) == 42);
    assert(o2n_vi_latest_frame(NULL, &layer, &layer, true, 8, 42) == 42);
    assert(n == 7);
    O2nViHistory h = {0};
    O2nViFrame records[2] = {0};
    assert(sizeof(records[0]) == 40);
    assert(!o2n_vi_history(&h, NULL, 0, &layer, &layer, true));
    o2n_vi_publish(&h, 1, 19200000);
    assert(o2n_vi_history(&h, NULL, 0, &layer, &layer, true) == 1);
    assert(!o2n_vi_history(&h, records, 0, &layer, &layer, true));
    assert(!o2n_vi_history(&h, records, 1, &other, &layer, true));
    assert(!o2n_vi_history(&h, records, 1, &layer, &layer, false));
    assert(o2n_vi_history(&h, records, 1, &layer, &layer, true) == 1);
    assert(records[0].number == 1 && records[0].status == 2 && records[0].displayed == 31250000);
    o2n_vi_publish(&h, 64, 38400000);
    assert(o2n_vi_history(&h, records, 2, &layer, &layer, true) == 1);
    assert(records[0].number == 64 && records[0].latched == 62500000 && !records[1].number);
}

static void buffer_address(void)
{
    uint32_t words[32] = {0};
    const uint32_t flags = NVN_POOL_CPU_CACHED | NVN_POOL_GPU_CACHED;
    NvnPool p = {.magic = NVN_POOL_MAGIC, .mem = (uint8_t *)words, .size = sizeof(words),
                 .flags = flags};
    NvnBuf b = {.pool = &p, .size = sizeof(words)};
    /* The first block may start exactly where a sparse allocation ends. */
    const uint64_t gpu = (1ull << 34) + (1ull << 30);
    assert(o2n_nvn_buffer_address(&b, gpu, false) == gpu);
    uint64_t a = o2n_nvn_buffer_address(&b, gpu, true);
    assert(a == (uintptr_t)words);
    uint32_t *header = (uint32_t *)(uintptr_t)a;
    *header = (*header & 0xc0u) | 0x60bu;
    assert(words[0] == 0x60b);
    assert(flags == 0x24 && o2n_nvn_pool_address(&p, gpu) == gpu);
    p.flags = 0xa1;
    assert(o2n_nvn_pool_address(&p, gpu) == a);
    assert(o2n_nvn_buffer_address(&b, gpu, false) == gpu);
    assert(o2n_nvn_buffer_address(&b, gpu, true) == gpu);
    b.off = 16;
    b.size -= 16;
    p.flags = NVN_POOL_CPU_UNCACHED | NVN_POOL_GPU_CACHED;
    assert(o2n_nvn_buffer_address(&b, gpu, true) == (uintptr_t)&words[4]);
    b.size = UINT64_MAX;
    assert(o2n_nvn_buffer_address(&b, gpu, true) == gpu);
    b.size = sizeof(words) - 16;
    assert(o2n_nvn_buffer_address(&b, 0, true) == 0);
    b.size++;
    assert(o2n_nvn_buffer_address(&b, gpu, true) == gpu);
    b.size = 4;
    b.off = -1;
    assert(o2n_nvn_buffer_address(&b, gpu, true) == gpu);
    b.off = 0;
    const uint32_t special[] = {NVN_POOL_CPU_NO_ACCESS, NVN_POOL_GPU_NO_ACCESS,
                                NVN_POOL_SHADER_CODE, NVN_POOL_COMPRESSIBLE,
                                NVN_POOL_VIRTUAL, NVN_POOL_PHYSICAL};
    for (size_t i = 0; i < sizeof(special) / sizeof(special[0]); i++) {
        p.flags = flags | special[i];
        assert(o2n_nvn_buffer_address(&b, gpu, true) == gpu);
    }
    p.flags = NVN_POOL_CPU_NO_ACCESS | NVN_POOL_GPU_CACHED | NVN_POOL_COMPRESSIBLE;
    assert(o2n_nvn_pool_address(&p, gpu) == (uintptr_t)words);
    assert(o2n_nvn_pool_address(&p, 0) == 0);
    assert(o2n_nvn_buffer_address(&b, gpu, true) == gpu);
    assert(o2n_nvn_pool_address(NULL, gpu) == gpu);
    const uint32_t excluded[] = {NVN_POOL_PHYSICAL, NVN_POOL_VIRTUAL, NVN_POOL_SHADER_CODE,
                                 NVN_POOL_GPU_NO_ACCESS, NVN_POOL_CPU_CACHED};
    for (unsigned i = 0; i < sizeof(excluded) / sizeof(*excluded); i++) {
        p.flags |= excluded[i];
        assert(o2n_nvn_pool_address(&p, gpu) == gpu);
        p.flags &= ~excluded[i];
    }
    p.mem = NULL;
    assert(o2n_nvn_pool_address(&p, gpu) == gpu);
    p.flags = flags;
    assert(o2n_nvn_buffer_address(&b, gpu, true) == gpu);
}

int main(void)
{
    RawEnt ranges[] = {{10, 30, 100, 0}, {10, 12, 200, 1}, {15, 25, 300, 0},
                       {20, 40, 400, 1}, {45, 50, 500, 0}};
    assert(o2n_raw_disjoint(ranges, 5) == 3);
    assert(ranges[1].lo == 30 && ranges[1].gpu == 410 && ranges[1].win == 1);
    assert(ranges[2].lo == 45 && ranges[2].hi == 50);
    frame_number();
    buffer_address();
    puts("Graphics startup checks passed");
    return 0;
}
