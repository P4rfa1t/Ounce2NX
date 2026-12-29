/* Link with src/common/gpu_cold_pool.c and -llz4. */
#include "o2n/gpu_cold_pool.h"
#include "o2n/cold.h"
#include "o2n/reclaim.h"

#include <assert.h>
#include <string.h>

#define SIZE (16u << 20)
#define CHUNK O2N_GPU_COLD_CHUNK

static O2nGpuColdCounts counts[2];
static O2nGpuColdSlot slots[O2N_GPU_COLD_SLOTS];
static O2nGpuColdTable table = {.counts = counts, .count = 2, .slots = slots};
static O2nGpuColdScratch scratch;
static uint8_t memory[SIZE], expected[SIZE], compressed[8u << 20];
static bool resident = true, staged, oom, fail_write, fail_release, fail_publish;
static unsigned reads, aborts;

static bool fetch(void *ctx, size_t offset, void *dst)
{
    assert(ctx == memory && resident && offset <= SIZE - CHUNK && !(offset % CHUNK));
    memcpy(dst, memory + offset, CHUNK);
    reads++;
    return true;
}

static bool release(void *ctx)
{
    assert(ctx == memory && resident);
    if (fail_release) {
        return false;
    }
    memset(memory, 0, SIZE);
    resident = false;
    return true;
}

static bool allocate(void *ctx, size_t size)
{
    assert(ctx == memory && !resident && !staged && size == SIZE);
    staged = !oom;
    return staged;
}

static bool upload(void *ctx, size_t offset, const void *src)
{
    assert(ctx == memory && staged && !resident && offset <= SIZE - CHUNK);
    memcpy(memory + offset, src, CHUNK);
    return !fail_write || offset < SIZE / 2;
}

static bool publish(void *ctx)
{
    assert(ctx == memory && staged && !resident);
    if (fail_publish) {
        return false;
    }
    staged = false;
    resident = true;
    return true;
}

static void rollback(void *ctx)
{
    assert(ctx == memory && staged && !resident);
    memset(memory, 0, SIZE);
    staged = false;
    aborts++;
}

static uint64_t milliseconds(void *ctx)
{
    static uint64_t clock;
    assert(ctx == memory);
    return clock += 7;
}

static void test_descriptor_hint(void)
{
    const uintptr_t addr = 0x2000, other = 0x3000;
    const uint64_t a = o2n_gpu_cold_target(1, 1), b = o2n_gpu_cold_target(2, 2);
    O2nGpuColdSlot *hint = NULL;
    o2n_gpu_cold_begin(&table, 1, 1);
    o2n_gpu_cold_begin(&table, 2, 2);
    assert(!o2n_gpu_cold_find_hint(&table, addr, &hint));
    o2n_gpu_cold_register(&table, 1, addr, a);
    O2nGpuColdSlot *found = o2n_gpu_cold_find_hint(&table, addr, &hint);
    assert(found && found == hint && found->target == a);
    o2n_gpu_cold_register(&table, 1, addr, b);
    assert(o2n_gpu_cold_find_hint(&table, addr, &hint)->target == b);
    o2n_gpu_cold_register(&table, 1, addr, 0);
    assert(!o2n_gpu_cold_find_hint(&table, addr, &hint));
    o2n_gpu_cold_register(&table, 2, other, a);
    assert(o2n_gpu_cold_find_hint(&table, other, &hint)->target == a);
    o2n_gpu_cold_register(&table, 1, addr, b);
    assert(o2n_gpu_cold_find_hint(&table, addr, &hint)->target == b);
    o2n_gpu_cold_finalize(&table, 1);
    assert(!o2n_gpu_cold_find_hint(&table, addr, &hint));
    o2n_gpu_cold_finalize(&table, 2);
    memset(slots, 0, sizeof(slots));
    memset(counts, 0, sizeof(counts));
    table.revision = table.incomplete = 0;
}

int main(void)
{
    test_descriptor_hint();
    assert(!o2n_cold_fenced(5, 5, 9, 9)); /* armed before the last use */
    assert(!o2n_cold_fenced(5, 6, 9, 8));
    assert(o2n_cold_fenced(5, 6, 9, 9));
    assert(!o2n_gpu_cold_partial(0x21, 144ull << 20, 16, 0, false));
    assert(!o2n_gpu_cold_partial(0x21, 86ull << 20, 22016, 86ull << 20, false));
    assert(!o2n_gpu_cold_partial(0x64, SIZE, 16, SIZE, true));
    assert(!o2n_gpu_cold_partial(0x21, SIZE, 16, 0, true));
    assert(!o2n_gpu_cold_partial(0x21, SIZE, 0, SIZE, true));
    assert(o2n_gpu_cold_partial(0x21, SIZE, SIZE / 4096, SIZE, true));
    assert(!o2n_gpu_cold_partial(0x21, SIZE, SIZE / 4096 + 1, SIZE, true));
    assert(o2n_gpu_cold_partial(0x21, SIZE, 16, SIZE, true));
    assert(!o2n_gpu_cold_allowed(SIZE - 1, 300, 0, false, true));
    assert(o2n_gpu_cold_allowed(32ull << 20, 300, 0, false, true));
    assert(o2n_gpu_cold_allowed(SIZE, 300, 0, false, true));
    assert(!o2n_gpu_cold_allowed(SIZE, 299, 0, false, true));
    assert(!o2n_gpu_cold_allowed(SIZE, 300, -1, false, true));
    assert(!o2n_gpu_cold_allowed(SIZE, 300, 1, false, true));
    assert(!o2n_gpu_cold_allowed(SIZE, 300, 0, true, true));
    assert(!o2n_gpu_cold_allowed(SIZE, 300, 0, false, false));
    O2nColdSample sample = {.bytes = SIZE, .pages = 16, .texture_bytes = SIZE, .flags = 0x21,
                            .known = true, .tracked = true, .fenced = true, .idle = 300};
    assert(!o2n_gpu_cold_blockers(sample));
    for (unsigned mask = 0; mask < 1024; mask++) {
        O2nColdSample s = sample;
        if (mask & O2N_COLD_FLAGS) s.flags = 0xe2;
        if (mask & O2N_COLD_BACKING) s.pages = 0;
        if (mask & O2N_COLD_UNTRACKED) s.tracked = false;
        if (mask & O2N_COLD_TEXTURE) s.active = true;
        if (mask & O2N_COLD_DESC) s.descriptors = true;
        if (mask & O2N_COLD_MAPPED) s.mapped = true;
        if (mask & O2N_COLD_WRITE) s.writable = true;
        if (mask & O2N_COLD_FENCE) s.fenced = false;
        if (mask & O2N_COLD_RECENT) s.idle--;
        if (mask & O2N_COLD_UNKNOWN_DESC) s.live = -1;
        assert(o2n_gpu_cold_blockers(s) == mask);
        bool prior = s.known && s.tracked && !s.active && !s.descriptors && !s.mapped &&
                     o2n_gpu_cold_partial(s.flags, s.bytes, s.pages, s.texture_bytes, true) &&
                     o2n_gpu_cold_allowed(s.bytes, s.idle, s.live, s.writable, s.fenced);
        assert(prior == !mask);
    }
    sample.live = 3;
    assert(o2n_gpu_cold_blockers(sample) == O2N_COLD_DESC);
    o2n_gpu_cold_begin(&table, 1, 1);
    o2n_gpu_cold_begin(&table, 2, 2);
    uint64_t a = o2n_gpu_cold_target(1, 1), b = o2n_gpu_cold_target(2, 2);
    O2nGpuColdGate gate = {.flags = 0x21, .bytes = SIZE, .resident = true, .fenced = true,
                           .exclusive = true, .intercepted = true, .idle_frames = 180};
    O2nGpuColdOps ops = {memory, fetch, release, allocate, upload, publish, rollback, milliseconds};
    O2nGpuColdStats stats = {0};
    O2nGpuColdStore store = {.data = compressed, .capacity = sizeof(compressed), .stats = &stats};
    assert(!o2n_gpu_cold_register(&table, 1, 32, a));
    assert(o2n_gpu_cold_register(&table, 1, 32, a) == a);
    assert(!o2n_gpu_cold_register(&table, 2, 64, a));
    assert(o2n_gpu_cold_live(&table, a) == 2);
    assert(o2n_gpu_cold_register(&table, 1, 32, b) == a);
    assert(o2n_gpu_cold_live(&table, b) == 1);
    assert(o2n_gpu_cold_register(&table, 1, 32, 0) == b);
    assert(!o2n_gpu_cold_live(&table, b));
    assert(!o2n_gpu_cold_register(&table, 1, 32, a));
    o2n_gpu_cold_finalize(&table, 1);
    gate.live = o2n_gpu_cold_live(&table, a);
    assert(gate.live == 1 && (uint32_t)counts[0].overwritten == 2);
    assert((uint32_t)counts[1].overwritten == 1);
    assert(!o2n_gpu_cold_save(&store, &gate, &ops, &scratch) && !reads);
    o2n_gpu_cold_finalize(&table, 2);
    assert(!o2n_gpu_cold_live(&table, a));
    assert(!o2n_gpu_cold_register(&table, 1, 32, a));
    o2n_gpu_cold_begin(&table, 3, 1);
    o2n_gpu_cold_finalize(&table, 1);
    assert(!o2n_gpu_cold_live(&table, o2n_gpu_cold_target(3, 1)));
    table.incomplete = 1;
    gate.live = o2n_gpu_cold_live(&table, a);
    assert(gate.live == -1 && o2n_gpu_cold_blocker(&gate));
    gate.live = 0;
    assert(!o2n_gpu_cold_blocker(&gate));
    O2nGpuColdGate bad = gate;
    bad.bytes -= CHUNK;
    assert(o2n_gpu_cold_blocker(&bad));
    const uint32_t excluded[] = {0xa1, 0xe2, 0x22, 0x24, 0x61};
    for (unsigned i = 0; i < sizeof(excluded) / sizeof(excluded[0]); i++) {
        bad = gate;
        bad.flags = excluded[i];
        assert(o2n_gpu_cold_blocker(&bad));
        assert(!o2n_gpu_cold_partial(bad.flags, SIZE, 16, SIZE, true));
    }
    bad = gate;
    bad.idle_frames--;
    assert(o2n_gpu_cold_blocker(&bad));
    bad = gate;
    bad.fenced = false;
    assert(o2n_gpu_cold_blocker(&bad));
    bad = gate;
    bad.intercepted = false;
    assert(o2n_gpu_cold_blocker(&bad));
    bad = gate;
    bad.writable = true;
    assert(o2n_gpu_cold_blocker(&bad));
    bad = gate;
    bad.exclusive = false;
    assert(o2n_gpu_cold_blocker(&bad));

    uint32_t x = 12345;
    for (unsigned i = 0; i < SIZE; i++) {
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        memory[i] = (uint8_t)x;
    }
    assert(!o2n_gpu_cold_probe(&ops, SIZE, &scratch) && reads == 8);
    assert(!o2n_gpu_cold_save(&store, &gate, &ops, &scratch) && stats.probe_skips == 1);
    for (unsigned i = 0; i < SIZE; i++) {
        if (i % CHUNK >= CHUNK / 8) {
            memory[i] = (uint8_t)((i / CHUNK) ^ (i % 8));
        }
    }
    memcpy(expected, memory, SIZE);
    assert(o2n_gpu_cold_probe(&ops, SIZE, &scratch) && reads == 24);
    store.capacity = CHUNK;
    assert(!o2n_gpu_cold_save(&store, &gate, &ops, &scratch));
    assert(!store.used && resident && !memcmp(memory, expected, SIZE));
    store.capacity = sizeof(compressed);
    fail_release = true;
    assert(!o2n_gpu_cold_save(&store, &gate, &ops, &scratch) && resident && !store.used);
    fail_release = false;
    assert(o2n_gpu_cold_save(&store, &gate, &ops, &scratch));
    size_t saved = store.used;
    assert(!resident && saved && saved < SIZE / 4 && store.original == SIZE);
    assert(stats.compressed == 1 && stats.original_bytes == SIZE);
    assert(stats.compressed_bytes == saved && stats.saved_bytes == SIZE - saved);
    oom = true;
    assert(!o2n_gpu_cold_restore(&store, &ops, &scratch) && !staged && !resident);
    oom = false;
    fail_write = true;
    assert(!o2n_gpu_cold_restore(&store, &ops, &scratch) && aborts == 1);
    fail_write = false;
    fail_publish = true;
    assert(!o2n_gpu_cold_restore(&store, &ops, &scratch) && aborts == 2);
    fail_publish = false;
    assert(store.used == saved && !resident && !staged);
    store.used--;
    assert(!o2n_gpu_cold_restore(&store, &ops, &scratch) && aborts == 3);
    store.used++;
    assert(o2n_gpu_cold_restore(&store, &ops, &scratch));
    assert(stats.restored == 1 && !stats.saved_bytes && stats.restore_ms_max == 7);
    assert(resident && !store.used && !memcmp(memory, expected, SIZE));
    return 0;
}
