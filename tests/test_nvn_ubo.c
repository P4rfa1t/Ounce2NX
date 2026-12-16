/* Compile with the deko3d headers and -Isrc/runtime. */
#include <assert.h>
#include <string.h>
#include "nvn_ubo.h"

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

int main(void)
{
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
