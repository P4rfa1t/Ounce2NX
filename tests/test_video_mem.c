#include <assert.h>
#include <stdint.h>

#include "o2n/commit_boot.h"
#include "o2n/log.h"
#include "o2n/slab.h"
#include "o2n/video_mem.h"

#if defined(__SWITCH__) || defined(O2N_TEST_VIDEO_RETRY)
#include "o2n/reclaim.h"
#endif

#define MIB (1u << 20)
#define PAGE O2N_SLAB_PAGE

/* Align inside the allocation even on hosts with limited object alignment. */
static uint8_t backing[120u * MIB + O2N_VIDEO_SIDE_SIZE + PAGE];
static uint8_t *g_gpu_backing, *g_video_backing;
static O2nSlab g_gpu;
static bool g_pages[O2N_VIDEO_SIDE_SIZE / PAGE];
static size_t g_bytes;
static bool g_fail_map, g_fail_unmap;
static bool g_alloc_during_unmap;
static void *g_concurrent_alloc;

#if defined(__SWITCH__) || defined(O2N_TEST_VIDEO_RETRY)
O2nCommit g_o2n_commit;
static unsigned g_map_calls, g_oom_maps, g_reserve_calls, g_wait_calls;
static uint32_t g_oom_rc;
static bool g_reserve_available;

uint64_t o2n_reclaim_release_reserve(uint64_t want)
{
    assert(want == 0);
    g_reserve_calls++;
    if (g_reserve_available) {
        g_reserve_available = false;
        return 16 * MIB;
    }
    return 0;
}

bool o2n_commit_oom_wait(O2nCommit *c)
{
    assert(c == &g_o2n_commit);
    g_wait_calls++;
    return false; /* early wakes must still consume a retry */
}
#endif

void o2n_spin_yield(void)
{
}

void o2n_log(int level, const char *fmt, ...)
{
    (void)level;
    (void)fmt;
}

static void set_mapping(uint64_t addr, uint64_t size, bool mapped)
{
    uint64_t off = addr - (uintptr_t)g_video_backing;
    assert(off < O2N_VIDEO_SIDE_SIZE && size <= O2N_VIDEO_SIDE_SIZE - off);
    assert(size && size % PAGE == 0 && off % PAGE == 0);
    for (size_t i = off / PAGE; i < (off + size) / PAGE; i++) {
        assert(g_pages[i] != mapped);
        g_pages[i] = mapped;
    }
    if (mapped) {
        g_bytes += size;
    } else {
        g_bytes -= size;
    }
}

uint32_t o2n_commit_svc_map(uint64_t addr, uint64_t size)
{
#if defined(__SWITCH__) || defined(O2N_TEST_VIDEO_RETRY)
    g_map_calls++;
    if (g_oom_maps) {
        g_oom_maps--;
        return g_oom_rc;
    }
#endif
    if (g_fail_map) {
        return 1;
    }
    set_mapping(addr, size, true);
    return 0;
}

uint32_t o2n_commit_svc_unmap(uint64_t addr, uint64_t size)
{
    if (g_fail_unmap) {
        return 1;
    }
    if (g_alloc_during_unmap) {
        g_alloc_during_unmap = false;
        g_concurrent_alloc = o2n_video_mem_alloc(PAGE);
    }
    set_mapping(addr, size, false);
    return 0;
}

static void arena_tail(void)
{
    /* Reproduce the previous 80 -> 120 -> 112 MiB committed sequence. */
    assert(o2n_slab_init(&g_gpu, g_gpu_backing, 80 * MIB));
    assert(o2n_slab_alloc(&g_gpu, PAGE, 72 * MIB) == g_gpu_backing);
    assert(o2n_slab_grow(&g_gpu, 112 * MIB));
    void *decode = o2n_slab_alloc(&g_gpu, PAGE, 32 * MIB);
    assert(decode == g_gpu_backing + 72 * MIB);
    assert(o2n_slab_alloc(&g_gpu, PAGE, 4 * MIB) == g_gpu_backing + 104 * MIB);
    assert(o2n_slab_grow(&g_gpu, 120 * MIB));
    assert(!o2n_slab_owns(&g_gpu, (void *)((uintptr_t)g_gpu_backing - 1)));
    assert(o2n_slab_owns(&g_gpu, g_gpu_backing));
    assert(o2n_slab_owns(&g_gpu, g_gpu_backing + 120 * MIB - 1));
    assert(!o2n_slab_owns(&g_gpu, g_gpu_backing + 120 * MIB));
    void *frames = o2n_slab_alloc(&g_gpu, PAGE, 8 * MIB);
    assert(frames);
    o2n_slab_free(&g_gpu, decode);
    o2n_slab_free(&g_gpu, frames);
    assert(o2n_slab_trim(&g_gpu, 8 * MIB) == 112 * MIB);
    assert(!o2n_slab_owns(&g_gpu, g_gpu_backing + 112 * MIB));

    /* With isolated decode buffers, a GPU allocation made mid-playback fits
       below 80 MiB. One decoder can close while another retains frames. */
    assert(o2n_slab_init(&g_gpu, g_gpu_backing, 80 * MIB));
    assert(o2n_slab_alloc(&g_gpu, PAGE, 72 * MIB) == g_gpu_backing);
    decode = o2n_video_mem_alloc(32 * MIB);
    assert(decode == g_video_backing);
    assert(o2n_slab_alloc(&g_gpu, PAGE, 4 * MIB) == g_gpu_backing + 72 * MIB);
    frames = o2n_video_mem_alloc(8 * MIB);
    assert(frames && !o2n_slab_owns(&g_gpu, frames));
    assert(g_bytes == 40 * MIB);
    /* An allocation on another decoder cannot reuse an in-flight unmap. */
    g_alloc_during_unmap = true;
    assert(o2n_video_mem_free(decode));
    assert(g_concurrent_alloc == g_video_backing + 40 * MIB);
    assert(o2n_video_mem_free(g_concurrent_alloc));
    assert(g_bytes == 8 * MIB);
    decode = o2n_video_mem_alloc(32 * MIB);
    assert(decode == g_video_backing);
    assert(o2n_video_mem_free(decode));
    assert(o2n_video_mem_free(frames));
    assert(g_bytes == 0);
    assert(o2n_slab_trim(&g_gpu, 8 * MIB) == 80 * MIB);
    assert(g_gpu.in_use == 76 * MIB);
}

static void failures(void)
{
    assert(!o2n_video_mem_free(g_gpu_backing));
    assert(!o2n_video_mem_alloc(0));
    assert(!o2n_video_mem_alloc(O2N_VIDEO_SIDE_SIZE + 1));
    g_fail_map = true;
    assert(!o2n_video_mem_alloc(PAGE + 1) && g_bytes == 0);
    g_fail_map = false;
    void *p = o2n_video_mem_alloc(PAGE + 1);
    assert(p == g_video_backing && g_bytes == 2 * PAGE);
    g_fail_unmap = true;
    assert(o2n_video_mem_free(p) && g_bytes == 2 * PAGE);
    g_fail_unmap = false;
    void *next = o2n_video_mem_alloc(1);
    assert(next == g_video_backing + 2 * PAGE);
    assert(o2n_video_mem_free(next) && g_bytes == 2 * PAGE);
}

#if defined(__SWITCH__) || defined(O2N_TEST_VIDEO_RETRY)
static void oom_retries(void)
{
    g_map_calls = g_reserve_calls = g_wait_calls = 0;
    g_oom_rc = O2N_COMMIT_RC_LIMIT;
    g_oom_maps = 2;
    g_reserve_available = true;
    void *p = o2n_video_mem_alloc(3 * MIB);
    assert(p == g_video_backing && g_bytes == 3 * MIB);
    assert(g_map_calls == 3 && g_reserve_calls == 2 && g_wait_calls == 1);
    assert(o2n_video_mem_free(p) && g_bytes == 0);

    g_map_calls = g_reserve_calls = g_wait_calls = 0;
    g_oom_rc = O2N_COMMIT_RC_NOMEM;
    g_oom_maps = 17;
    assert(!o2n_video_mem_alloc(PAGE + 1) && g_bytes == 0);
    assert(g_map_calls == 17 && g_reserve_calls == 16 && g_wait_calls == 16);

    /* The failed run is available to a later allocation. Non-OOM errors
       still fail after one attempt and do not request reclaim. */
    g_fail_map = true;
    assert(!o2n_video_mem_alloc(PAGE + 1) && g_bytes == 0);
    assert(g_map_calls == 18 && g_reserve_calls == 16 && g_wait_calls == 16);
    g_fail_map = false;
    p = o2n_video_mem_alloc(PAGE + 1);
    assert(p == g_video_backing && g_bytes == 2 * PAGE);
    assert(o2n_video_mem_free(p) && g_bytes == 0);
}
#endif

static void arena_bounds(void)
{
    uint8_t *base = g_gpu_backing + PAGE;
    assert(!o2n_slab_owns(&g_gpu, base));
    assert(o2n_slab_start(&g_gpu, base, PAGE + 1));
    assert(!o2n_slab_owns(&g_gpu, NULL));
    assert(!o2n_slab_free(&g_gpu, base - 1));
    assert(o2n_slab_owns(&g_gpu, base));
    assert(o2n_slab_owns(&g_gpu, base + PAGE - 1));
    assert(!o2n_slab_owns(&g_gpu, base + PAGE));
    assert(o2n_slab_grow(&g_gpu, 2 * PAGE));
    void *block = o2n_slab_alloc(&g_gpu, PAGE, 2 * PAGE);
    assert(block == base);
    assert(o2n_slab_trim(&g_gpu, PAGE) == 2 * PAGE);
    assert(o2n_slab_owns(&g_gpu, base + 2 * PAGE - 1));
    assert(!o2n_slab_free(&g_gpu, base + 2 * PAGE));
    assert(o2n_slab_free(&g_gpu, block));
    assert(o2n_slab_owns(&g_gpu, base + PAGE));
    assert(!o2n_slab_trim(&g_gpu, PAGE));
    assert(!o2n_slab_owns(&g_gpu, base));
}

int main(void)
{
    g_gpu_backing = (void *)(((uintptr_t)backing + PAGE - 1) & ~(uintptr_t)(PAGE - 1));
    g_video_backing = g_gpu_backing + 120u * MIB;
    arena_bounds();
    assert(!o2n_video_mem_alloc(PAGE));
    assert(o2n_video_mem_init((uintptr_t)g_video_backing));
    arena_tail();
#if defined(__SWITCH__) || defined(O2N_TEST_VIDEO_RETRY)
    oom_retries();
#endif
    failures();
    return 0;
}
