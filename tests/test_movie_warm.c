#include <assert.h>
#include <stdint.h>

#include "o2n/commit_boot.h"
#include "o2n/log.h"
#include "o2n/slab.h"
#include "o2n/video_mem.h"

#define MIB (1u << 20)
#define FRAME (3u * MIB)

static uint8_t backing[O2N_VIDEO_SIDE_SIZE + O2N_SLAB_PAGE];
static size_t mapped;
static unsigned maps, unmaps;
static bool fail_unmap, fail_map_once;

void o2n_spin_yield(void)
{
}

void o2n_log(int level, const char *fmt, ...)
{
    (void)level;
    (void)fmt;
}

uint32_t o2n_commit_svc_map(uint64_t addr, uint64_t size)
{
    assert(!(addr % O2N_SLAB_PAGE) && size);
    maps++;
    if (fail_map_once) {
        fail_map_once = false;
        return 0x10801;
    }
    mapped += size;
    return 0;
}

uint32_t o2n_commit_svc_unmap(uint64_t addr, uint64_t size)
{
    assert(!(addr % O2N_SLAB_PAGE) && size && mapped >= size);
    unmaps++;
    if (fail_unmap) {
        return 1;
    }
    mapped -= size;
    return 0;
}

int main(void)
{
    uintptr_t base = ((uintptr_t)backing + O2N_SLAB_PAGE - 1) &
                     ~(uintptr_t)(O2N_SLAB_PAGE - 1);
    assert(o2n_video_mem_init(base));
    void *p[4];
    for (int i = 0; i < 4; i++) {
        p[i] = o2n_video_mem_alloc(FRAME);
        assert(p[i]);
    }
    assert(maps == 4 && mapped == 4 * FRAME);
    for (int i = 0; i < 3; i++) {
        assert(o2n_video_mem_warm_put(p[i], 1));
    }
    assert(!o2n_video_mem_warm_put(p[3], 1));
    assert(o2n_video_mem_free(p[3]));

    /* Reuse without a map or unmap. Active frames survive pressure. */
    void *active = o2n_video_mem_warm_take(FRAME, 2);
    assert(active && maps == 4 && unmaps == 1 && mapped == 3 * FRAME);
    assert(o2n_video_mem_warm_sweep(O2N_VIDEO_WARM_TTL_NS, false) == 0);
    assert(o2n_video_mem_warm_sweep(O2N_VIDEO_WARM_TTL_NS + 1, false) == 2 * FRAME);
    assert(!o2n_video_mem_warm_pending() && mapped == FRAME);
    assert(o2n_video_mem_warm_put(active, O2N_VIDEO_WARM_TTL_NS + 2));
    assert(o2n_video_mem_warm_sweep(0, true) == FRAME && mapped == 0);

    /* The byte limit also applies when the entry count is below its cap. */
    void *large = o2n_video_mem_alloc(8 * MIB);
    void *small = o2n_video_mem_alloc(2 * MIB);
    assert(large && small);
    assert(o2n_video_mem_warm_put(large, 10));
    assert(!o2n_video_mem_warm_put(small, 10));
    assert(o2n_video_mem_free(small));
    assert(!o2n_video_mem_warm_take(9 * MIB, 11));
    assert(!o2n_video_mem_warm_take(8 * MIB, 10 + O2N_VIDEO_WARM_TTL_NS));
    assert(!mapped && !o2n_video_mem_warm_pending());

    /* Failed unmaps retain their reservation and are retried, never reused. */
    void *failed = o2n_video_mem_alloc(FRAME);
    assert(failed && o2n_video_mem_warm_put(failed, 20));
    fail_unmap = true;
    assert(!o2n_video_mem_warm_sweep(0, true));
    assert(o2n_video_mem_warm_pending());
    assert(!o2n_video_mem_warm_take(FRAME, 21));
    fail_unmap = false;
    assert(o2n_video_mem_warm_sweep(22, false) == FRAME && !mapped);

    /* A failed map immediately evicts warm buffers and retries the map. */
    void *warm = o2n_video_mem_alloc(FRAME);
    assert(warm && o2n_video_mem_warm_put(warm, 30));
    fail_map_once = true;
    active = o2n_video_mem_alloc(FRAME);
    assert(active && !o2n_video_mem_warm_pending() && mapped == FRAME);
    assert(o2n_video_mem_free(active) && !mapped);
    return 0;
}
