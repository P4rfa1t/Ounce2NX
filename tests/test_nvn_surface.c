#include "o2n/gfx.h"
#include "o2n/nvn_ops.h"
#include <assert.h>
#include <stdio.h>

int main(void)
{
    O2nBarrierState s = {2, 7, 0, true};
    assert(o2n_nvn_barrier_redundant(&s, 2, 7));
    assert(o2n_nvn_barrier_redundant(&s, 2, 5));
    assert(!o2n_nvn_barrier_redundant(&s, 3, 5));
    assert(!o2n_nvn_barrier_redundant(&s, 2, 8));
    s.last_barrier_mode = O2N_BARRIER_FULL;
    const unsigned state[] = {OP_SCISSORS, OP_UBO, OP_VBUF, OP_BLEND, OP_VIEWPORTS,
                              OP_DEPTH_STENCIL, OP_STATE, OP_PUSH_CONST, OP_BARRIER};
    for (unsigned i = 0; i < sizeof(state) / sizeof(*state); i++) {
        s.work_since_barrier |= o2n_nvn_barrier_work(state[i], true);
        assert(o2n_nvn_barrier_redundant(&s, O2N_BARRIER_FRAGMENTS, 1));
    }
    const unsigned hazard[] = {OP_DRAW, OP_DRAW_IDX, OP_DISPATCH, OP_COPY_T2T, OP_COPY_B2T,
                               OP_COPY_T2B, OP_COPY_BUF, OP_CLEAR_COLOR, OP_CLEAR_DS,
                               OP_STATE, OP_WAIT, OP_FENCE, OP_RESOLVE, OP_UPDATE_UBO};
    for (unsigned i = 0; i < sizeof(hazard) / sizeof(*hazard); i++) {
        O2nBarrierState after = s;
        after.work_since_barrier |= o2n_nvn_barrier_work(hazard[i], false);
        assert(!o2n_nvn_barrier_redundant(&after, O2N_BARRIER_FRAGMENTS, 1));
    }
    assert(o2n_game_barrier_keeps(OP_SCISSORS, false));
    assert(o2n_game_barrier_keeps(OP_UBO, false));
    assert(o2n_game_barrier_keeps(OP_BLEND, false));
    assert(o2n_game_barrier_keeps(OP_STATE, true));
    assert(!o2n_game_barrier_keeps(OP_STATE, false));
    assert(!o2n_game_barrier_keeps(OP_UPDATE_UBO, false));
    assert(!o2n_game_barrier_keeps(OP_CLEAR_COLOR, false));
    assert(!o2n_game_barrier_keeps(OP_DISPATCH, false));
    assert(o2n_nvn_barrier_redundant(&s, O2N_BARRIER_PRIMITIVES, 5));
    assert(!o2n_nvn_barrier_redundant(&s, O2N_BARRIER_TILES, 5));
    s.last_inval_flags |= O2N_BARRIER_INV_L2;
    assert(!o2n_nvn_barrier_redundant(&s, O2N_BARRIER_FULL, O2N_BARRIER_INV_L2));
    for (unsigned bit = O2N_WORK_DRAW; bit <= O2N_WORK_OTHER; bit <<= 1) {
        s.work_since_barrier = bit;
        assert(!o2n_nvn_barrier_redundant(&s, 2, 7));
    }
    s = (O2nBarrierState){0};
    assert(!o2n_nvn_barrier_redundant(&s, 0, 0));
    assert(o2n_nvn_own_room(65536, 65536, 131072, (128ull << 20) + 65536));
    assert(!o2n_nvn_own_room(65536, 65536, 131072, (128ull << 20) + 65535));
    assert(!o2n_nvn_own_room(65536, 65537, 131072, UINT64_MAX));
    assert(!o2n_nvn_own_room(65536, 0, 0, UINT64_MAX));
    static const unsigned supported[] = {
        10, 11, 12, 17, 18, 19, 20, 21, 22, 23, 24,
        37, 38, 39, 40, 41, 42, 43, 44, 45, 46, 47, 48,
        49, 50, 51, 52, 53, 54, 55, 56, 61, 62, 63,
        109, 110, 111, 112, 113, 114, 115, 116, 117, 118, 119, 120,
        153, 154, 155, 156
    };
    for (unsigned f = 0; f < 256; f++) {
        bool ok = false;
        for (unsigned i = 0; i < sizeof(supported) / sizeof(*supported); i++) {
            ok |= supported[i] == f;
        }
        assert(o2n_nvn_compression_format(f) == ok);
    }
    assert(o2n_nvn_compression_block(65536, 65536, 65536, 131072, false));
    assert(!o2n_nvn_compression_block(65536, 65536, 65536, 131072, true));
    assert(!o2n_nvn_compression_block(65536, 65536, 0, 131072, false));
    assert(!o2n_nvn_compression_block(0, 65536, 0, 131072, false));
    assert(o2n_nvn_compression_fits(65536, 65536, 131072, 65536, 65536));
    assert(!o2n_nvn_compression_fits(512, 65536, 131072, 65536, 65536));
    assert(!o2n_nvn_compression_fits(0, 512, 131072, 65536, 65536));
    assert(!o2n_nvn_compression_fits(UINT64_MAX - 7, 16, UINT64_MAX, 16, 8));
    assert(!o2n_nvn_compression_fits(0, 16, 16, 16, 0));
    assert(o2n_nvn_zcull_reuse(true, true, 42, 42, 2, 2));
    assert(!o2n_nvn_zcull_reuse(false, true, 42, 42, 2, 2));
    assert(!o2n_nvn_zcull_reuse(true, false, 42, 42, 2, 2));
    assert(!o2n_nvn_zcull_reuse(true, true, 42, 43, 2, 2));
    assert(!o2n_nvn_zcull_reuse(true, true, 42, 42, 3, 2));

    /* Enumerate every coverage pattern in an eight-unit texture. */
    for (unsigned mask = 0; mask < 256; mask++) {
        unsigned seen = mask;
        for (uint64_t at = 0; at < 8;) {
            uint64_t covered = at, limit = 8;
            for (int i = 7; i >= 0; i--) {
                if (mask & (1u << i)) {
                    o2n_nvn_swap_gap(at, i, i + 1, &covered, &limit);
                }
            }
            if (covered > at) {
                at = covered;
            } else {
                assert(at < limit);
                for (; at < limit; at++) {
                    assert(!(seen & (1u << at)));
                    seen |= 1u << at;
                }
            }
        }
        assert(seen == 255);
    }
    puts("NVN compression bounds, ZCull reuse and tiled aliases passed");
    return 0;
}
