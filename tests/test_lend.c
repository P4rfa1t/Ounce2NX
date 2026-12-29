/* Link with src/common/commit.c. Mock the mapper, including partial
   chunks at the boundaries of isolated transfer memory. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>

typedef uint32_t Handle, u32;
typedef struct {
    uint64_t addr, size;
    uint32_t type, attr, perm;
} MemoryInfo;
enum {
    MemType_Unmapped, MemType_ModuleCodeStatic, MemType_ModuleCodeMutable,
    MemType_ThreadLocal, MemType_Heap, Perm_Rw
};

static uint64_t mapped, unmapped, shown;

uint32_t o2n_loader_self(uint32_t *rc)
{
    *rc = 0;
    return 1;
}

void o2n_log(int level, const char *fmt, ...)
{
    (void)level;
    (void)fmt;
    assert(0);
}

static uint32_t svcQueryMemory(MemoryInfo *mi, u32 *pi, uint64_t addr)
{
    (void)mi;
    (void)pi;
    (void)addr;
    assert(0);
    return 1;
}

static void svcSleepThread(uint64_t ns)
{
    (void)ns;
    assert(0);
}

#define GAME 0x500000ull
#define BACK 0x200000ull
#define CHUNK 0x10000ull

static uint32_t svcMapProcessCodeMemory(Handle h, uint64_t g, uint64_t b, uint64_t n)
{
    assert(h == 1 && g - GAME == b - BACK);
    shown += n;
    return 0;
}

static uint32_t svcUnmapProcessCodeMemory(Handle h, uint64_t g, uint64_t b, uint64_t n)
{
    assert(h == 1 && g - GAME == b - BACK && n <= shown);
    shown -= n;
    return 0;
}

static uint32_t svcSetProcessMemoryPermission(Handle h, uint64_t g, uint64_t n, uint32_t perm)
{
    assert(h == 1 && g >= GAME && n && perm == Perm_Rw);
    return 0;
}

uint32_t o2n_commit_svc_map(uint64_t addr, uint64_t n)
{
    assert(addr >= BACK && (addr + n <= BACK + 0x9000 || addr >= BACK + 0x29000));
    mapped += n;
    return 0;
}

uint32_t o2n_commit_svc_unmap(uint64_t addr, uint64_t n)
{
    assert(addr >= BACK + 3 * CHUNK);
    unmapped += n;
    return 0;
}

#include "../src/runtime/lend.c"
#include "../src/runtime/heapalias.c"
#include "nvn_range.h"

/* The alias path of o2n_lazy_map_owned in commit_boot.c. */
static uint32_t lazy_map_owned(uint64_t addr, uint64_t size)
{
    return o2n_commit_map_owned(&g_o2n_commit, addr, size, o2n_heap_map);
}

static void gpu_window(void)
{
    /* Replay the offset drift of a full 20 MiB image. The GPU needs
       every page in the block, even when the first page is lent. */
    const uint64_t bytes = 20ull << 20, drift = 0x11f000;
    const uint64_t pool = GAME + 0x37a000;
    g_lent_n = 1;
    g_o2n_lent = bytes;
    g_lent[0].lo = pool - drift;
    g_lent[0].hi = pool - drift + bytes;
    assert(o2n_lend_has(pool, 1) && !o2n_lend_has(pool, bytes));
    assert(o2n_lend_edge(pool, pool + bytes) == pool + bytes - drift);
    g_lent[0].lo = pool;
    g_lent[0].hi = pool + bytes;
    assert(o2n_lend_has(pool, bytes) && !o2n_lend_edge(pool, pool + bytes));
    assert(!o2n_heap_map(pool, bytes) && !mapped && !shown);
    uint32_t rc;
    assert(!o2n_heap_lend(pool, bytes, &rc) && rc == O2N_HEAP_RC_REFUSED);

    O2nNvnRangeBounds window = {0, 2 * CHUNK}, seed = {CHUNK, CHUNK + 0x1000};
    O2nNvnRangeBounds r = o2n_nvn_lend_window(pool - CHUNK, window, seed);
    assert(r.lo == seed.lo && r.hi == seed.hi);
    r = o2n_nvn_lend_window(pool, window, seed);
    assert(r.lo == window.lo && r.hi == window.hi);
    seed.lo -= 0x1000;
    r = o2n_nvn_lend_window(pool - CHUNK, window, seed);
    assert(o2n_lend_edge(pool - CHUNK + r.lo, pool - CHUNK + r.hi) == pool);
}

int main(void)
{
    const uint64_t mib = 1ull << 20;
    const uint64_t size = 96 * mib;
    assert(transfer_fits(GAME, size, GAME, size));
    assert(transfer_fits(GAME, size, GAME - CHUNK, size + CHUNK));
    assert(!transfer_fits(GAME, size, GAME, size - 4096));
    assert(!transfer_fits(GAME + 1, size, GAME, size + CHUNK));
    assert(!transfer_fits(GAME, size, GAME + CHUNK, size));
    assert(!transfer_fits(UINT64_MAX - 4095, size, UINT64_MAX - 4095, size));
    assert(!lend_budget(100 * mib, 101 * mib));
    assert(!lend_budget(467 * mib, 337 * mib));
    assert(lend_budget(467 * mib, 336 * mib) == 2 * mib);
    assert(lend_budget(467 * mib, 50 * mib) == 288 * mib);
    assert(o2n_heap_alias_setup(GAME, BACK, 32ull << 20));
    gpu_window();
    o2n_heap_alias_off();
    uint64_t bits = 0;
    uint32_t records[4] = {0};
    O2nCommit *c = &g_o2n_commit;
    assert(o2n_heap_alias_setup(GAME, BACK, 4 * CHUNK));
    assert(o2n_commit_init(c, GAME, 4 * CHUNK, 16, &bits, lazy_map_owned));
    c->limit = 4 * CHUNK;
    c->zrec = records;
    g_lent[0].lo = GAME + 0x9000;
    g_lent[0].hi = GAME + 0x29000;
    g_lent_n = 1;
    g_o2n_lent = 2 * CHUNK;
    assert(!o2n_commit_range(c, GAME, 3 * CHUNK));
    assert(mapped == CHUNK && shown == mapped && bits == 7);
    assert(o2n_heap_unmap(GAME, 4 * CHUNK) == O2N_HEAP_RC_REFUSED);
    for (uint32_t i = 0; i < 3; i++) {
        assert(o2n_commit_drop(c, GAME + i * CHUNK, o2n_heap_unmap) == O2N_HEAP_RC_REFUSED);
    }
    assert(!unmapped && bits == 7 && shown == mapped);
    records[3] = 42;
    assert(lazy_map_owned(GAME + 3 * CHUNK, CHUNK) == O2N_COMMIT_RC_AGAIN);
    assert(records[3] == 42 && mapped == CHUNK && c->map_again == 1);
    records[3] = 0;
    assert(!o2n_commit_range(c, GAME + 3 * CHUNK, CHUNK));
    assert(!o2n_commit_drop(c, GAME + 3 * CHUNK, o2n_heap_unmap));
    assert(unmapped == CHUNK && bits == 7 && shown == CHUNK);
    puts("lend: mixed chunks, drop exclusion and compression ownership passed");
    return 0;
}
