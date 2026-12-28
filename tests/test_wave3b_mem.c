/* Link as for test_oom_reserve.c, plus commit.c, codec.c and -llz4. */
#include <assert.h>
#include <lz4.h>
#include <stdio.h>
#include <string.h>

#include "o2n/codec.h"
#include "o2n/config.h"
#include "o2n/reclaim.h"
#include "o2n/mem_wait.h"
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

static void shadow_metrics(void)
{
    O2nPressureSample s = {0};
    o2n_pressure_sample(&s, 1, 300 * MIB, 64 * MIB, false, false);
    assert(s.state == O2N_PRESSURE_WATCH && s.peak_hint == 64 * MIB);
    o2n_pressure_sample(&s, 2, 300 * MIB, 0, false, true);
    o2n_pressure_sample(&s, 3, 150 * MIB, 0, false, false);
    assert(s.state == O2N_PRESSURE_TIGHT && s.samples[O2N_PRESSURE_TIGHT] == 2);
    o2n_pressure_sample(&s, 4, 300 * MIB, 0, false, false);
    assert(s.state == O2N_PRESSURE_RECOVER);
    o2n_pressure_sample(&s, 5, 300 * MIB, 0, true, false);
    assert(s.state == O2N_PRESSURE_WATCH);
    o2n_pressure_sample(&s, 6, 300 * MIB, 0, false, false);
    o2n_pressure_sample(&s, 19200005, 300 * MIB, 0, false, false);
    assert(s.state == O2N_PRESSURE_RECOVER);
    o2n_pressure_sample(&s, 19200006, 300 * MIB, 0, false, false);
    assert(s.state == O2N_PRESSURE_NORMAL);
    O2nReadLatency h = {0};
    uint64_t n;
    assert(!o2n_read_latency_p95(&h, &n) && !n);
    for (unsigned i = 0; i < 19; ++i) {
        o2n_read_latency_add(&h, 4000001);
    }
    o2n_read_latency_add(&h, 9000000000ull);
    assert(o2n_read_latency_p95(&h, &n) == 8 && n == 20);
    o2n_read_latency_add(&h, 9000000000ull);
    assert(o2n_read_latency_p95(&h, &n) == UINT32_MAX && n == 21);
}

int main(int argc, char **argv)
{
    shadow_metrics();
    assert(argc == 2);
    parse(argv[1], "");
    assert(!game.gpu_cold && !game.memory_pack_early && game.memory_pack_card_below == 128);
    assert(!game.gpu_cold_pools && !game.gpu_late_textures);
    assert(!game.queue_scratch_kib);
    parse(argv[1], "gpu_queue_scratch_kib=128\n");
    assert(game.queue_scratch_kib == 128 && !game.mem_bad_line);
    parse(argv[1], "gpu_queue_scratch_kib=8\ngpu_queue_scratch_kib=0\n");
    assert(!game.queue_scratch_kib && !game.mem_bad_line);
    parse(argv[1], "gpu_queue_scratch_kib=129\n");
    assert(!game.queue_scratch_kib && game.mem_bad_line == 2);
    parse(argv[1], "gpu_cold_pools=on\ngpu_late_textures=on\n");
    assert(game.gpu_cold_pools && game.gpu_late_textures && !game.gpu_cold);
    parse(argv[1], "gpu_cold_pools=off\ngpu_late_textures=bad\n");
    assert(!game.gpu_cold_pools && !game.gpu_late_textures && game.resilience_bad_line == 3);
    parse(argv[1], "gpu_cold_pools=yes\ngpu_late_textures=off\n");
    assert(!game.gpu_cold_pools && !game.gpu_late_textures && game.resilience_bad_line == 2);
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
    assert(!o2n_pack_early_due(true, 350 * MIB, 499999999));
    assert(!o2n_pack_early_due(true, MIB, 249999999));
    assert(o2n_pack_early_due(true, MIB, 250000000));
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
