/* Compile with the deko3d headers and -Isrc/runtime. */
#include <assert.h>
#include <string.h>
#include "nvn_ubo.h"
#include "nvn_ring.h"

static unsigned phase;
static unsigned char gpu[0x40000];

void dkCmdBufBarrier(DkCmdBuf cb, DkBarrier mode, uint32_t flags)
{
    assert(!cb && mode == DkBarrier_Full);
    if (!phase) {
        assert(!flags);
        phase = 1;
    } else {
        assert(phase == 2 && flags == DkInvalidateFlags_Shader);
        phase = 0;
    }
}

void dkCmdBufCopyBuffer(DkCmdBuf cb, DkGpuAddr src, DkGpuAddr dst, uint32_t n)
{
    assert(!cb && phase == 1 && !(dst & 255));
    memcpy(gpu + dst, gpu + src, n);
    phase = 2;
}

void dkCmdBufPushData(DkCmdBuf cb, DkGpuAddr addr, const void *data, uint32_t n)
{
    assert(!cb && phase == 1);
    memcpy(gpu + addr, data, n);
    phase = 2;
}

void dkCmdBufPushConstants(DkCmdBuf cb, DkGpuAddr addr, uint32_t extent, uint32_t off,
                           uint32_t n, const void *data)
{
    assert(!cb && !phase && !(addr & 255) && off + n <= extent);
    memcpy(gpu + addr + off, data, n);
}

/* Four secondary queues pinned behind a dependency, plus the draw
   queue. Reserve the transfer buffer and UBO before the spill budget. */
static void test_pressure(void)
{
    const unsigned transfer = 24u << 20;
    const unsigned stage = DK_UNIFORM_BUF_MAX_SIZE;
    unsigned used[4][128] = {{0}};
    unsigned arena = transfer + stage + (16 + 4 * 4) * (1u << 20);
    unsigned base = arena;
    gpu[0x1010] = 42;
    for (unsigned frame = 0; frame < 3155; frame++) {
        DkBufExtents e = {0x1010, 32};
        assert(o2n_ubo_stage(NULL, &e, 0x20000));
        assert(gpu[e.addr] == 42 && !phase);
        if (frame < 16) {
            continue;
        }
        for (unsigned q = 0; q < 4; q++) {
            unsigned j = 0;
            while (j < 128 && !o2n_ring_room(used[q][j], false, false, true)) {
                j++;
            }
            assert(j < 128);
            if (!used[q][j]) {
                arena += O2N_RING_BLOCK;
            }
            assert(used[q][j] == ((frame - 16) % 64) * O2N_RING_START);
            used[q][j] += O2N_RING_START;
            assert(!o2n_ring_room(used[q][j], true, true, true));
            assert(!o2n_ring_room(used[q][j], false, false, false));
        }
    }
    assert(arena - base == 4 * 50 * O2N_RING_BLOCK);
    assert(o2n_ring_room(O2N_RING_BLOCK, false, true, false) == O2N_RING_BLOCK);
    assert(!o2n_ring_completed(0, 0));
    assert(!o2n_ring_completed(260, 260));
    assert(o2n_ring_completed(259, 260));
    assert(o2n_ring_completed(UINT32_MAX, 2));
}

int main(void)
{
    test_pressure();
    uint32_t word = 0x12345678;
    for (unsigned skew = 0; skew < 256; skew += 16) {
        unsigned src = 0x1000 + skew;
        memset(gpu, 0, sizeof(gpu));
        o2n_ubo_update(NULL, src, 0x100, 12, sizeof(word), &word);
        assert(!phase && !memcmp(gpu + src + 12, &word, sizeof(word)));
        DkBufExtents e = {src, 32};
        gpu[src + 32] = 99;
        assert(o2n_ubo_stage(NULL, &e, 0x20000));
        assert(!phase && e.addr == 0x20000 && e.size == 256 && !gpu[e.addr + 32]);
        assert(!memcmp(gpu + e.addr, gpu + src, 32));
        gpu[src] = 42;
        e = (DkBufExtents){src, 0x10000};
        gpu[src + 0xffff] = 17;
        assert(o2n_ubo_stage(NULL, &e, 0x20000));
        assert(!phase && e.size == 65536 && gpu[e.addr] == 42 && gpu[e.addr + 65535] == 17);
        assert(!o2n_ubo_stage(NULL, &e, 0));
        assert(!o2n_ubo_stage(NULL, &e, 0x30040));
        e.size++;
        assert(!o2n_ubo_stage(NULL, &e, 0x30000));
    }
    return 0;
}
