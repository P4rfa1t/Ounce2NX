/* Link as for test_oom_reserve.c, plus commit.c, codec.c and -llz4. */
#include <assert.h>
#include <lz4.h>
#include <stdio.h>
#include <string.h>

#include "o2n/codec.h"
#include "o2n/config.h"
#include "o2n/reclaim.h"
#include "o2n/zram.h"

#define MIB (1ull << 20)
#define CHUNK 65536u
static O2nGameInfo game;
static uint8_t raw[CHUNK], packed[CHUNK], restored[CHUNK];
static LZ4_stream_t stream;
static uint32_t record;
static size_t bytes;

static void parse(const char *path, const char *lines)
{
    FILE *f = fopen(path, "wb");
    assert(f && fputs("title_id = 1\n", f) >= 0 && fputs(lines, f) >= 0);
    assert(!fclose(f) && o2n_game_info_load(&game, path));
}

static uint32_t restore(uint64_t addr)
{
    assert(addr == MIB);
    if (record == O2N_ZREC_BUSY) {
        return O2N_COMMIT_RC_LIMIT;
    }
    assert(o2n_lz4_decompress(packed, bytes, restored, CHUNK) == CHUNK);
    record = 0;
    return 0;
}

static uint32_t unexpected_map(uint64_t addr, uint64_t size)
{
    (void)addr;
    (void)size;
    assert(0 && "must restore rather than zero-map");
    return 1;
}

static void check_restore(void)
{
    O2nCommit c = {0};
    uint64_t bitmap = 1, failed = 0;
    assert(o2n_commit_init(&c, MIB, CHUNK, 16, &bitmap, unexpected_map));
    assert(!c.limit && !c.zrec);
    c.limit = CHUNK;
    c.zrec = &record;
    c.zin = restore;
    for (size_t i = 0; i < CHUNK; ++i) {
        raw[i] = (uint8_t)(i % 61);
    }
    bytes = LZ4_compress_fast_extState(&stream, (const char *)raw, (char *)packed,
                                       CHUNK, CHUNK * 3 / 4 - 2, 2);
    assert(bytes);
    record = O2N_ZREC_BUSY;
    assert(o2n_commit_try_range(&c, MIB + 1, 1, &failed) == O2N_COMMIT_RC_LIMIT);
    assert(failed == MIB && record == O2N_ZREC_BUSY);
    record = 1;
    assert(o2n_commit_unmapped(&c, MIB, 1) == CHUNK);
    assert(!o2n_commit_try_range(&c, MIB + CHUNK - 1, 1, &failed));
    assert(!record && !memcmp(raw, restored, CHUNK));
    assert(!o2n_commit_unmapped(&c, MIB, 1));
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    parse(argv[1], "");
    assert(!game.gpu_cold && !game.memory_pack_early && game.memory_pack_card_below == 128);
    parse(argv[1], "gpu_cold=on\nmemory_pack_early=on\nram_compression=off\n");
    assert(game.gpu_cold && game.memory_pack_early && !game.ram_compression);
    parse(argv[1], "gpu_cold=off\nmemory_pack_early=off\nram_compression=on\n");
    assert(!game.gpu_cold && !game.memory_pack_early && game.ram_compression);
    parse(argv[1], "memory_pack_early=2048\ngpu_cold=bad\n");
    assert(game.resilience_bad_line == 2 && !game.memory_pack_early);
    parse(argv[1], "gpu_cold=yes\n");
    assert(game.resilience_bad_line == 2 && !game.gpu_cold);
    assert(!o2n_pack_early_due(false, MIB, UINT64_MAX));
    assert(!o2n_pack_early_due(true, 2048 * MIB, UINT64_MAX));
    assert(!o2n_pack_early_due(true, MIB, 499999999));
    assert(o2n_pack_early_due(true, 2048 * MIB - 1, 500000000));
    assert(!o2n_pack_scan_due(false, MIB, 0, true, 512 * MIB, false));
    assert(!o2n_pack_scan_due(true, 512 * MIB, 0, true, 512 * MIB, false));
    assert(o2n_pack_scan_due(true, 511 * MIB, 0, true, 512 * MIB, false));
    assert(!o2n_pack_scan_due(true, MIB, 99999999, true, 512 * MIB, true));
    assert(o2n_pack_scan_due(true, MIB, 100000000, true, 512 * MIB, true));
    assert(!o2n_pack_scan_due(true, MIB, 100000000, false, 512 * MIB, true));
    for (unsigned mask = 0; mask < 128; ++mask) {
        bool ok = o2n_gpu_cold_pressure(!(mask & 1), 192 * MIB - !(mask & 2)) &&
                  o2n_gpu_cold_allowed(O2N_GPU_COLD_MIN - !!(mask & 4), 300 - !!(mask & 8),
                                       mask & 16, mask & 32, !(mask & 64));
        assert(ok == !mask);
    }
    assert(!o2n_gpu_cold_allowed(O2N_GPU_COLD_MIN, 300, -1, false, true));
    assert(O2N_ZRAM_PRESSURE == 48 * MIB && O2N_GB_FAULT_RESERVE == 16 * MIB);
    check_restore();
    puts("wave3b_mem: ok");
    return 0;
}
