#include <assert.h>
#include <stdio.h>
#include <string.h>

#define O2N_NVN_HOST_TEST
#include "../src/runtime/nvn_priv.h"
#include "o2n/rawgob.h"

static void conversion(void)
{
    _Alignas(8) uint8_t data[2 * O2N_RAWGOB] = {0};
    uint32_t hash[2][O2N_RAWGOB_UNITS] = {0};
    assert(!o2n_rawgob_convert(data, 512, hash[0], 0, 0, o2n_rawgob_swap));
    for (unsigned i = 0; i < sizeof(data); i++) {
        data[i] = (uint8_t)(i / 32);
    }
    /* The CPU flush converted one 128-byte unit before the first bind. */
    o2n_rawgob_swap(data + 128, 128);
    assert(o2n_rawgob_convert(data, 512, hash[0], 128, 256, o2n_rawgob_swap));
    assert(o2n_rawgob_convert(data + 512, 512, hash[1], 0, 0, o2n_rawgob_swap));
    for (unsigned i = 0; i < sizeof(data); i++) {
        unsigned chunk = i / 32;
        unsigned lane = chunk % 4;
        assert(data[i] == (lane == 1 ? chunk + 1 : lane == 2 ? chunk - 1 : chunk));
    }
    uint8_t unchanged[O2N_RAWGOB - O2N_RAWGOB_UNIT];
    memcpy(unchanged, data + 512 + O2N_RAWGOB_UNIT, sizeof(unchanged));
    data[512 + 32] = 99;
    data[512 + 64] = 42;
    assert(!o2n_rawgob_convert(data, 512, hash[0], 0, 0, o2n_rawgob_swap));
    assert(o2n_rawgob_convert(data + 512, 512, hash[1], 0, 0, o2n_rawgob_swap));
    assert(data[544] == 42 && data[576] == 99);
    assert(!memcmp(unchanged, data + 512 + O2N_RAWGOB_UNIT, sizeof(unchanged)));
    assert(!o2n_rawgob_convert(data + 512, 512, hash[1], 0, 0, o2n_rawgob_swap));
    memset(data, 0, 512);
    assert(!o2n_rawgob_convert(data, 512, hash[0], 0, 0, o2n_rawgob_swap));
    for (unsigned i = 0; i < O2N_RAWGOB_UNITS; i++) {
        assert(!hash[0][i]);
    }

    uint64_t used = 0;
    assert(o2n_rawgob_take(&used, 1, 65) == 0);
    assert(o2n_rawgob_take(&used, 1, 64) == 128);
    assert(o2n_rawgob_take(&used, 1, 4096) == -1);
    o2n_rawgob_free(&used, 0, 65);
    assert(o2n_rawgob_take(&used, 1, 128) == 0);
}

int main(void)
{
    conversion();
    assert(o2n_nvn_cmdmem(true, false, UINT32_MAX) == 2u << 20);
    assert(o2n_nvn_cmdmem(false, true, 0) == 256u << 10);
    assert(o2n_nvn_cmdmem(true, true, 65536) == 2u << 20);
    assert(o2n_nvn_cmdmem(false, true, 65537) == (512u << 10) + 4096);
    assert(o2n_nvn_cmdmem(true, true, 512u << 10) == 4u << 20);
    assert(o2n_nvn_cmdmem(false, true, UINT32_MAX) == 8u << 20);

    O2nNvnRangeBounds b;
    assert(!o2n_nvn_share_window(0) && !o2n_nvn_share_window(64));
    assert(!o2n_nvn_share_window(192) && !o2n_nvn_share_window(8192));
    assert(o2n_nvn_share_window(4096) == 4u << 20);
    uint64_t w = o2n_nvn_share_window(128);
    assert(o2n_nvn_share_bounds(w, 0x3f000, 65536, NVN_POOL_CPU_UNCACHED, &b));
    assert(b.lo == 0x20000 && b.hi == 0x60000);
    assert(!o2n_nvn_share_bounds(0, 0x40000, 4096, 0, &b));
    assert(!o2n_nvn_share_bounds(w, 0x40000, 69632, 0, &b));
    assert(!o2n_nvn_share_bounds(w, 0x40001, 4096, 0, &b));
    assert(!o2n_nvn_share_bounds(w, 0x40000, 4096, NVN_POOL_VIRTUAL, &b));
    assert(!o2n_nvn_share_bounds(w, UINT64_MAX - 4095, 4096, 0, &b));
    assert(o2n_nvn_cond_mode(0) == 3 && o2n_nvn_cond_mode(1) == 4);
    assert(!o2n_nvn_cond_mode(2) && !o2n_nvn_cond_mode(UINT32_MAX));
    puts("NVN P1/P2 passed");
    return 0;
}
