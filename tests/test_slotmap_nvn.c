/* Compile with -Iinclude. Exercise the runtime functions with a mock GPU. */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "o2n/slotmap.h"

#define O2N_NVN_HOST_TEST
#if defined(__aarch64__)
#include <time.h>
#if defined(__ARM_NEON)
#include <arm_neon.h>
#endif
static uint64_t g_raw_swap_ticks;
#define armGetSystemTick() ((uint64_t)clock())
#endif
#include "../src/runtime/nvn.c"

#define NVN_MAX_QUEUES 4
#define NVN_DIRTY_COMPUTE 2u
#define C0_RING_SIZE (2u << 20)
#define C0_CS_SIZE 0x500u
#define C2_SIZE 0xa00u
#define PUSH_SIZE 0x400u

typedef struct {
    unsigned rasterizerEnable, depthClampEnable, fillRectangleEnable, polygonSmoothEnableMask;
    unsigned provokingVertex, cullMode, polygonModeFront;
} DkRasterizerState;
typedef DkRasterizerState *DkCmdBuf;
enum { DkProvokingVertex_First, DkProvokingVertex_Last };
typedef struct {
    DkRasterizerState rast;
    unsigned dirty, provoking;
    bool rast_discard, depth_clamp;
} NvnReplayState;

static void dkCmdBufBindRasterizerState(DkCmdBuf cb, const DkRasterizerState *s)
{
    *cb = *s;
}

typedef unsigned *DkQueue;
typedef struct {
    DkQueue q;
    NvnReplayState rs;
} NvnQueueHost;
static struct {
    NvnQueueHost queues[NVN_MAX_QUEUES];
} g_nvn;
static struct {
    DkQueue q;
} g_big[2];

typedef struct {
    bool pending;
} DkFence;
typedef enum { DkResult_Success, DkResult_Fail, DkResult_Timeout } DkResult;
enum { O2N_STOP_NONE };
static struct { unsigned reason; } g_o2n_stop;
static DkResult observe_fence(DkResult r, unsigned kind)
{
    assert(kind == 3);
    return r;
}
static unsigned submits, signals, waits;
static bool stalled;
static uint32_t g_c0_ring_off;
static uint64_t g_c0_cs_slot, g_c2_cs_slot, g_push_cs_slot;

static void ring_submit(NvnQueueHost *q)
{
    assert(q->q);
    submits++;
}

static void ring_begin(NvnQueueHost *q)
{
    assert(q->q);
}

static bool dkQueueIsInErrorState(DkQueue q)
{
    return *q != 0;
}

static void dkQueueSignalFence(DkQueue q, DkFence *f, bool flush)
{
    assert(q && flush && !f->pending);
    f->pending = true;
    signals++;
}

static void dkQueueFlush(DkQueue q)
{
    assert(q);
}

static int dkFenceWait(DkFence *f, int64_t timeout)
{
    assert(timeout == 100000000);
    if (stalled) {
        return DkResult_Fail;
    }
    f->pending = false;
    waits++;
    return DkResult_Success;
}

#include "../src/runtime/nvn_wait_storage.h"
#include "../src/runtime/nvn_dk.c"

static void slots(void)
{
    enum { N = 65536 };
    uint64_t map[N / 64] = {0};
    assert(sizeof(map) == 8192 && o2n_slotmap_first(map, 0) == 0);
    for (uint32_t pass = 0; pass < 2; pass++) {
        for (uint32_t i = 0; i < N; i++) {
            assert(o2n_slotmap_first(map, N) == i);
            o2n_slotmap_take(map, i);
            o2n_slotmap_take(map, i);
        }
        assert(o2n_slotmap_first(map, N) == N);
        const uint32_t holes[] = {0, 63, 64, 1023, 1024, N - 1};
        for (unsigned i = 0; i < sizeof(holes) / sizeof(*holes); i++) {
            o2n_slotmap_free(map, holes[i]);
            o2n_slotmap_free(map, holes[i]);
        }
        for (unsigned i = 0; i < sizeof(holes) / sizeof(*holes); i++) {
            assert(o2n_slotmap_first(map, N) == holes[i]);
            o2n_slotmap_take(map, holes[i]);
        }
        assert(o2n_slotmap_first(map, N) == N);
        for (uint32_t i = N; i-- > 0;) {
            o2n_slotmap_free(map, i);
        }
    }
    map[0] = UINT64_MAX;
    map[1] = 3;
    assert(o2n_slotmap_first(map, 65) == 65);
}

static void constants(void)
{
    unsigned channels[4] = {0};
    NvnQueueHost *q = g_nvn.queues;
    q[0].q = &channels[0];
    q[1].q = &channels[1];
    g_big[0].q = &channels[2];
    q[2].q = &channels[3]; /* no dispatches, no fence */
    g_cs_readers[0] = g_cs_readers[1] = g_cs_readers[NVN_MAX_QUEUES] = true;
    uint64_t *ages[] = {&g_c0_cs_at, &g_c2_cs_at, &g_push_cs_at};
    uint32_t sizes[] = {C0_CS_SIZE, C2_SIZE, PUSH_SIZE};
    for (unsigned i = 0; i < 3; i++) {
        uint32_t off = cs_ring_take(sizes[i], ages[i]);
        assert(*ages[i] == g_c0_ring_total && !cs_slot_old(*ages[i]));
        g_cs_bound_at[0] = g_c0_ring_total;
        uint64_t other;
        cs_ring_take((128u << 10) - 256, &other);
        assert(!cs_slot_old(*ages[i]) && !cs_binds_due(q));
        cs_ring_take(256, &other);
        g_cs_bound_at[1] = g_c0_ring_total;
        assert(cs_slot_old(*ages[i]) && cs_binds_due(q) && !cs_binds_due(q + 1));
        assert(cs_ring_take(sizes[i], ages[i]) != off);
        assert(!cs_slot_old(*ages[i]));
    }
    uint64_t at;
    uint32_t worst = C0_CS_SIZE + C2_SIZE + PUSH_SIZE;
    cs_ring_take(C0_RING_HALF - g_c0_ring_off - worst, &at);
    assert(cs_ring_reserve(q) && !submits);
    cs_ring_take(worst, &at);
    assert(cs_ring_reserve(q) && g_c0_ring_off == C0_RING_HALF);
    assert(signals == 3 && !waits && submits == 1);
    g_cs_readers[1] = true;
    cs_ring_take(C0_RING_HALF - 256, &at);
    g_c0_cs_slot = g_c2_cs_slot = g_push_cs_slot = 1;
    q[0].rs.dirty = q[1].rs.dirty = 0;
    g_cs_bound_at[0] = g_cs_bound_at[1] = at;
    stalled = true;
    assert(!cs_ring_reserve(q));
    assert(g_c0_ring_off == C0_RING_SIZE - 256 && g_push_cs_slot && signals == 3);
    stalled = false;
    assert(cs_ring_reserve(q) && g_c0_ring_off == 0 && g_c0_ring_total == C0_RING_SIZE);
    assert(waits == 3 && signals == 4);
    assert(!g_c0_cs_slot && !g_c2_cs_slot && !g_push_cs_slot);
    assert(cs_binds_due(q) && cs_binds_due(q + 1));
    assert(cs_ring_take(PUSH_SIZE, &at) == 0 && at == C0_RING_SIZE + PUSH_SIZE);
}

static void rasterizer(void)
{
    NvnReplayState rs = {.rast = {.fillRectangleEnable = 1, .polygonSmoothEnableMask = 7,
                                  .polygonModeFront = 2, .cullMode = 3, .provokingVertex = 1},
                         .depth_clamp = true, .rast_discard = true};
    DkRasterizerState out;
    for (unsigned i = 0; i < 3; i++) {
        rs.provoking = i;
        rast_bind(&out, &rs);
        assert(!out.fillRectangleEnable && !out.polygonSmoothEnableMask);
        assert(out.depthClampEnable && !out.rasterizerEnable);
        assert(out.polygonModeFront == 2 && out.cullMode == 3);
        assert(out.provokingVertex == (i == 1 ? DkProvokingVertex_First : DkProvokingVertex_Last));
        assert(rs.rast.fillRectangleEnable && rs.rast.polygonSmoothEnableMask == 7);
    }
}

static _Alignas(16) uint8_t data[65536], expected[65536];

static void check_swap(size_t size)
{
    memcpy(expected, data, sizeof(data));
    bool diff = false;
    for (size_t i = 0; i + 128 <= size; i += 128) {
        for (size_t j = i + 32; j < i + 64; j++) {
            uint8_t tmp = expected[j];
            diff |= tmp != expected[j + 32];
            expected[j] = expected[j + 32];
            expected[j + 32] = tmp;
        }
    }
    assert(raw_swap(data, size) == diff);
    assert(!memcmp(expected, data, sizeof(data)));
}

static void swaps(void)
{
    memset(data, 0x55, sizeof(data));
    check_swap(sizeof(data));
    for (unsigned i = 32; i < 96; i++) {
        for (unsigned bit = 0; bit < 8; bit++) {
            data[i] ^= (uint8_t)(1u << bit);
            check_swap(128);
            data[i ^ 96u] = 0x55;
        }
    }
    for (unsigned i = 0; i < sizeof(data); i++) {
        data[i] = (uint8_t)(i * 37 + i / 128);
    }
    check_swap(0);
    check_swap(127);
    check_swap(sizeof(data) - 1);
    check_swap(sizeof(data));
}

int main(void)
{
    slots();
    constants();
    rasterizer();
    swaps();
    puts("NVN slotmap, compute ring, rasterizer and raw swap passed");
    return 0;
}
