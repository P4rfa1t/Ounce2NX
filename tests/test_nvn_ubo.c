/* Compile with the deko3d headers and -Isrc/runtime. */
#include <assert.h>
#include <string.h>
#include "o2n/nvn_pack.h"
#include "nvn_ubo.h"
#include "nvn_ring.h"

static unsigned phase, barriers;
static unsigned char gpu[0x40000];
static unsigned char cmd;
#define CMD ((DkCmdBuf)&cmd)

void dkCmdBufBarrier(DkCmdBuf cb, DkBarrier mode, uint32_t flags)
{
    assert(cb == CMD && mode == DkBarrier_Full);
    barriers++;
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
    assert(cb == CMD && (phase == 1 || phase == 2) && !(dst & 255));
    memcpy(gpu + dst, gpu + src, n);
    phase = 2;
}

void dkCmdBufPushData(DkCmdBuf cb, DkGpuAddr addr, const void *data, uint32_t n)
{
    assert(cb == CMD && phase == 1);
    memcpy(gpu + addr, data, n);
    phase = 2;
}

void dkCmdBufPushConstants(DkCmdBuf cb, DkGpuAddr addr, uint32_t extent, uint32_t off,
                           uint32_t n, const void *data)
{
    assert(cb == CMD && !phase && !(addr & 255) && off + n <= extent);
    memcpy(gpu + addr + off, data, n);
}

static bool stage_one(DkBufExtents *e, DkGpuAddr dst)
{
    bool pending = false;
    bool copied = o2n_ubo_stage_copy(CMD, e, dst, &pending);
    o2n_ubo_stage_finish(CMD, pending);
    return copied;
}

static void test_batch(void)
{
    uint32_t pos = 0, off = UINT32_MAX;
    assert(o2n_ubo_ring_take(&pos, 512, 17, true, &off) && off == 0 && pos == 256);
    assert(o2n_ubo_ring_take(&pos, 512, 256, false, &off) && off == 256 && pos == 512);
    assert(!o2n_ubo_ring_take(&pos, 512, 1, false, &off) && pos == 512);
    assert(o2n_ubo_ring_take(&pos, 512, 1, true, &off) && off == 0 && pos == 256);
    assert(!o2n_ubo_ring_take(&pos, 512, 513, true, &off));
    assert(!o2n_ubo_ring_take(NULL, 512, 1, true, &off));

    DkBufExtents first = {0x1010, 17}, second = {0x1120, 32};
    gpu[first.addr] = 12;
    gpu[second.addr] = 97;
    bool pending = false;
    unsigned before = barriers;
    assert(!o2n_ubo_stage_copy(NULL, &first, 0x20000, &pending) && !pending);
    assert(!o2n_ubo_stage_copy(CMD, NULL, 0x20000, &pending) && !pending);
    assert(o2n_ubo_stage_copy(CMD, &first, 0x20000, &pending));
    assert(o2n_ubo_stage_copy(CMD, &second, 0x20100, &pending));
    o2n_ubo_stage_finish(CMD, pending);
    assert(!phase && barriers == before + 2);
    assert(gpu[first.addr] == 12 && gpu[second.addr] == 97);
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
        assert(stage_one(&e, 0x20000));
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
    test_batch();
    test_pressure();
    uint64_t extent[2] = {0};
    assert(o2n_ubo_slot_bit(O2N_PACK_CBUF_GAME, O2N_PACK_CBUF_GAME) == 1);
    assert(o2n_ubo_slot_bit(O2N_PACK_CBUF_GAME + 15, O2N_PACK_CBUF_GAME) == 0x8000);
    assert(!o2n_ubo_slot_bit(O2N_PACK_CBUF_GAME - 1, O2N_PACK_CBUF_GAME));
    assert(!o2n_ubo_slot_bit(O2N_PACK_CBUF_GAME + 16, O2N_PACK_CBUF_GAME));
    assert(o2n_ubo_slot_bit(O2N_PACK_SBUF_FROM_UBO + 1, O2N_PACK_SBUF_FROM_UBO) == 2);
    assert(!o2n_ubo_slot_bit(O2N_SBUF_NONE, O2N_PACK_SBUF_FROM_UBO));
    assert(!o2n_ubo_shadow_set(NULL, 0x1000, 16));
    assert(!o2n_ubo_shadow_set(extent, 0, 0));
    assert(o2n_ubo_shadow_set(extent, 0x1010, 16));
    assert(!o2n_ubo_shadow_set(extent, 0x1010, 16));
    assert(o2n_ubo_shadow_set(extent, 0x1010, UINT64_C(1) << 32));
    assert(extent[0] == 0x1010 && extent[1] == (UINT64_C(1) << 32));
    assert(o2n_ubo_shadow_set(extent, 0x1000, UINT64_C(1) << 32));
    assert(o2n_ubo_shadow_set(extent, 0, 0));
    assert(!extent[0] && !extent[1]);
    uint32_t word = 0x12345678;
    for (unsigned skew = 0; skew < 256; skew += 16) {
        unsigned src = 0x1000 + skew;
        memset(gpu, 0, sizeof(gpu));
        o2n_ubo_update(CMD, src, 0x100, 12, sizeof(word), &word);
        assert(!phase && !memcmp(gpu + src + 12, &word, sizeof(word)));
        DkBufExtents e = {src, 32};
        gpu[src + 32] = 99;
        assert(stage_one(&e, 0x20000));
        assert(!phase && e.addr == 0x20000 && e.size == 256 && !gpu[e.addr + 32]);
        assert(!memcmp(gpu + e.addr, gpu + src, 32));
        gpu[src] = 42;
        e = (DkBufExtents){src, 0x10000};
        gpu[src + 0xffff] = 17;
        assert(stage_one(&e, 0x20000));
        assert(!phase && e.size == 65536 && gpu[e.addr] == 42 && gpu[e.addr + 65535] == 17);
        assert(!stage_one(&e, 0));
        assert(!stage_one(&e, 0x30040));
        e.size++;
        assert(!stage_one(&e, 0x30000));
    }
    return 0;
}
