#include <assert.h>
#include <stdio.h>
#include <string.h>

#define O2N_NVN_HOST_TEST
#define O2N_NVN_RANGE_TEST
#include "../src/runtime/nvn_priv.h"
#include "o2n/rawgob.h"

static bool mapped_dummy(uint64_t addr)
{
    return addr == 0x100002000ull;
}

static void dummy_descriptors(void)
{
    const uint64_t dummy = 0x100002000ull;
    uint32_t tic[8] = {0, (uint32_t)dummy, (uint32_t)(dummy >> 32)};
    assert(!o2n_nvn_replay_bad_tic(false, dummy, tic, 0, mapped_dummy));
    assert(o2n_nvn_replay_bad_tic(true, dummy, tic, 0, mapped_dummy));
    assert(!o2n_nvn_dummy_store(false, dummy, dummy));
    assert(o2n_nvn_dummy_store(true, dummy, dummy));
    assert(o2n_nvn_replay_bad_tic(false, dummy, NULL, 0, mapped_dummy));
}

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

static void whole_pool_address(void)
{
    uint32_t state = 0, pending = 0;

    assert(!nvn_pool_address_ready(&state, &pending));
    /* A live window at offset zero still cannot provide the pool base. */
    assert(o2n_nvn_range_covers((O2nNvnRangeBounds){0, 0x60000},
                                (O2nNvnRangeBounds){0, 0x20000}, 1));
    assert(!o2n_nvn_range_covers((O2nNvnRangeBounds){0, 0x60000},
                                 (O2nNvnRangeBounds){0, 0x200000}, 1));
    state = 2;
    assert(!nvn_pool_address_ready(&state, &pending));
    state = 1;
    assert(nvn_pool_address_ready(&state, &pending));
    pending = 1;
    assert(!nvn_pool_address_ready(&state, &pending));
}

static void bc_integer_views(void)
{
    assert(o2n_nvn_format(0x49)->image == DkImageFormat_R_BC4_Unorm);
    assert(o2n_nvn_format(0x2c)->image == DkImageFormat_RGBA16_Uint);
    assert(o2n_nvn_format(0x17)->image == DkImageFormat_RG32_Uint);
    assert(o2n_nvn_format(0x4b)->image == DkImageFormat_RG_BC5_Unorm);
    assert(o2n_nvn_format(0x2f)->image == DkImageFormat_RGBA32_Uint);

    NvnView view = {.set = NVN_VIEW_FORMAT | NVN_VIEW_LEVELS, .format = 0x2c, .nlevels = 1};
    O2nBcBlockView blocks = o2n_nvn_bc_integer_view(0x49, &view, 256, 256);
    assert(blocks.bytes == 8 && blocks.width == 64 && blocks.height == 64);
    assert(blocks.bytes * blocks.width * blocks.height == 32768);
    blocks = o2n_nvn_bc_integer_view(0x49, &view, 255, 257);
    assert(blocks.bytes == 8 && blocks.width == 64 && blocks.height == 65);

    for (unsigned level = 1; level <= 8; level++) {
        view.base_level = level;
        blocks = o2n_nvn_bc_integer_view(0x49, &view, 256, 256);
        unsigned side = level < 6 ? 64u >> level : 1;
        assert(blocks.bytes == 8 && blocks.width == side && blocks.height == side);
    }
    view.base_level = 1;
    assert(!o2n_nvn_bc_integer_view(0x49, &view, 12, 256).bytes);
    view.base_level = 32;
    assert(!o2n_nvn_bc_integer_view(0x49, &view, 256, 256).bytes);
    view.base_level = 0;
    view.set |= NVN_VIEW_LAYERS | NVN_VIEW_TARGET;
    view.target = NVN_TARGET_2D_ARRAY;
    assert(!o2n_nvn_bc_integer_view(0x49, &view, 256, 256).bytes);
    view.target = NVN_TARGET_2D;
    view.min_layer = 1;
    assert(!o2n_nvn_bc_integer_view(0x49, &view, 256, 256).bytes);
    view.min_layer = 0;
    assert(!o2n_nvn_bc_integer_view(0x41, &view, 256, 256).bytes);
    assert(!o2n_nvn_bc_integer_view(0x4b, &view, 256, 256).bytes);
    view.format = 0x2f;
    assert(!o2n_nvn_bc_integer_view(0x49, &view, 256, 256).bytes);
    blocks = o2n_nvn_bc_integer_view(0x4b, &view, 400, 240);
    assert(blocks.bytes == 16 && blocks.width == 100 && blocks.height == 60);

    for (unsigned level = 1; level <= 7; level++) {
        view.base_level = level;
        blocks = o2n_nvn_bc_integer_view(0x4b, &view, 128, 128);
        unsigned side = level < 5 ? 32u >> level : 1;
        assert(blocks.bytes == 16 && blocks.width == side && blocks.height == side);
    }
}

static void address_failures(void)
{
    O2nPoolFailureBucket bucket = {0};
    assert(o2n_nvn_pool_failure_first(&bucket, 10, 21, 7336, "epoch", 0x1759));
    assert(o2n_nvn_pool_failure_first(&bucket, 11, 21, 7336, "epoch", 0x1759));
    assert(o2n_nvn_pool_failure_first(&bucket, 10, 22, 7336, "epoch", 0x1759));
    assert(o2n_nvn_pool_failure_first(&bucket, 10, 21, 7337, "epoch", 0x1759));
    assert(o2n_nvn_pool_failure_first(&bucket, 10, 21, 7336, "hole", 0x1759));
    assert(o2n_nvn_pool_failure_first(&bucket, 10, 21, 7336, "epoch", 1));
    char reason[] = "epoch";
    assert(!o2n_nvn_pool_failure_first(&bucket, 10, 21, 7336, reason, 0x1759));
}

static void empty_windows(void)
{
    const uint64_t window = 1ull << NVN_RANGE_SHIFT;
    O2nNvnRangeBounds bytes = {window, 2 * window};
    O2nPremapPins pins = {0};
    O2nNvnRangeUsers users = {0};
    assert(!o2n_nvn_winrel_begin(&pins, bytes, users, false, false));
    assert(!o2n_nvn_winrel_begin(&pins, bytes, users, true, true)); /* retained descriptor */
    o2n_nvn_range_ref(&users, bytes, bytes, true);
    assert(!o2n_nvn_winrel_begin(&pins, bytes, users, false, true));
    o2n_nvn_range_ref(&users, bytes, bytes, false);
    users.has_buf = true;
    assert(!o2n_nvn_winrel_begin(&pins, bytes, users, false, true));
    users.has_buf = false;
    unsigned pin = o2n_nvn_pin(&pins, bytes.hi - 1, 1);
    assert(pin < O2N_NVN_PREMAP_COUNT);
    assert(!o2n_nvn_winrel_begin(&pins, bytes, users, false, true));
    assert(!pins.unmapping);
    o2n_nvn_unpin(&pins, pin);
    pin = o2n_nvn_pin(&pins, bytes.hi, 1);
    assert(pin < O2N_NVN_PREMAP_COUNT);
    assert(o2n_nvn_winrel_begin(&pins, bytes, users, false, true));
    assert(o2n_nvn_pin(&pins, bytes.lo, 1) == O2N_NVN_PREMAP_COUNT);
    o2n_nvn_winrel_end(&pins);
    assert(!pins.unmapping && !o2n_nvn_pinned(&pins, bytes.lo, window));
    assert(o2n_nvn_pinned(&pins, bytes.hi, 1));
    o2n_nvn_unpin(&pins, pin);
}

static void unlink_windows(void)
{
    const uint64_t w = 1ull << NVN_RANGE_SHIFT, base = 0x100000000ull;
    NvnRange neighbor = {.lo = 0, .hi = w};
    NvnRange e = {.lo = w, .hi = 2 * w + 4096, .window = true, .next = &neighbor};
    NvnRange *head = &e, *win[] = {&neighbor, &e, &e};
    O2nNvnWindowPins escaped = {0}, *pins[3] = {0};
    O2nPremapPins physical = {0};
    bool busy = false;
    assert(!nvn_winrel_unlink(&head, win, 3, pins, &physical, base, false, &busy));
    win[2] = &neighbor;
    assert(!nvn_winrel_unlink(&head, win, 3, pins, &physical, base, true, &busy));
    assert(win[2] == &neighbor);
    win[2] = &e;
    o2n_nvn_window_pin(&escaped, 2 * w, 1, 0x800000);
    pins[2] = &escaped;
    assert(!nvn_winrel_unlink(&head, win, 3, pins, &physical, base, true, &busy));
    pins[2] = NULL;
    unsigned pin = o2n_nvn_pin(&physical, base + e.hi - 1, 2);
    assert(pin < O2N_NVN_PREMAP_COUNT);
    assert(!nvn_winrel_unlink(&head, win, 3, pins, &physical, base, true, &busy));
    assert(head == &e && win[1] == &e && win[2] == &e && !busy && !physical.unmapping);
    o2n_nvn_unpin(&physical, pin);
    assert(nvn_winrel_unlink(&head, win, 3, pins, &physical, base, true, &busy));
    assert(head == &neighbor && win[0] == &neighbor && !win[1] && !win[2]);
    assert(busy && !physical.unmapping); /* physical hold survives until driver teardown */
    NvnWinrelStats stats = {0};
    nvn_winrel_complete(&stats, &busy, e.hi - e.lo, true);
    assert(!busy && stats.count == 1 && stats.bytes == w + 4096);
    busy = true;
    nvn_winrel_complete(&stats, &busy, w, false);
    assert(busy && stats.count == 1 && stats.bytes == w + 4096);
    assert(!nvn_winrel_unlink(&head, win, 3, pins, &physical, base, true, &busy));
}

int main(void)
{
    dummy_descriptors();
    empty_windows();
    unlink_windows();
    conversion();
    whole_pool_address();
    address_failures();
    bc_integer_views();
    assert(o2n_nvn_cmdmem(true, false, UINT32_MAX, 8) == 2u << 20);
    assert(o2n_nvn_cmdmem(false, true, 0, 8) == 256u << 10);
    assert(o2n_nvn_cmdmem(true, true, 65536, 8) == 2u << 20);
    assert(o2n_nvn_cmdmem(false, true, 65537, 8) == (512u << 10) + 4096);
    assert(o2n_nvn_cmdmem(true, true, 512u << 10, 8) == 4u << 20);
    assert(o2n_nvn_cmdmem(false, true, UINT32_MAX, 8) == 8u << 20);
    assert(o2n_nvn_cmdmem(false, true, UINT32_MAX, 0) == 256u << 10);
    assert(o2n_nvn_cmdmem(false, true, 512u << 10, 2) == 1u << 20);
    assert(o2n_nvn_cmdmem(false, true, 512u << 10, 16) == 8u << 20);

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
