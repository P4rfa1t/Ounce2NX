/* The compute constant ring of src/runtime/nvn_dk.c against a GPU that runs
   behind: test_compute_ring.py cuts the ring's functions out of that file into
   ring_banks.inc and ring_binds.inc. Frames go round the ring many times; each
   dispatch keeps what the CPU wrote for it, and is checked against the ring's
   bytes once the CPU is LAG bytes of ring further on. */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "o2n/nvn_pack.h"

enum { DkStage_Vertex, DkStage_TessCtrl, DkStage_TessEval, DkStage_Geometry, DkStage_Fragment,
       DkStage_Compute, DkStage_MaxGraphics = DkStage_Compute };
enum { DkBarrier_None };
enum { DkInvalidateFlags_Shader = 1 };
typedef uint64_t DkGpuAddr;
typedef void *DkCmdBuf;
typedef struct { uint8_t *cpu; DkGpuAddr gpu; } Block, *DkMemBlock;
typedef struct { DkGpuAddr addr; uint32_t size; } DkBufExtents;
/* The part fences (cs_part_wait): no queue here has a deko3d queue and no
   list is ever submitted, so no part ever waits on one: all the work the GPU
   is behind on is in lists still open, which the fences do not cover. What
   keeps a slot from being written over is then the aging (C0_RING_OLD). */
typedef void *DkQueue;
typedef struct { int none; } DkFence;
enum { DkResult_Success };
static bool dkQueueIsInErrorState(DkQueue q) { (void)q; return false; }
static int dkFenceWait(DkFence *f, int64_t timeout)
{
    (void)f, (void)timeout;
    printf("test broken: a part waited on a fence\n");
    exit(2);
}
#define ONCE(...) ((void)0)
#define O2N_INFO(...) ((void)0)
#define NVN_STAGES 6u
#define NVN_MAX_QUEUES 8u
#ifndef O2N_PUSH_GROUP
#error "O2N_PUSH_GROUP: test_compute_ring.py passes src/runtime/nvn_priv.h's"
#endif
#define NVN_DIRTY_GFX 1u
#define NVN_DIRTY_COMPUTE 2u
typedef struct {
    uint64_t ssbo[NVN_STAGES][16][2], tex[NVN_STAGES][32], img[NVN_STAGES][8];
    uint32_t septex[NVN_STAGES][128], sepsamp[NVN_STAGES][128];
    uint16_t c2_lo[NVN_STAGES], c2_hi[NVN_STAGES];
    uint8_t push_cs[O2N_PUSH_GROUP];
    uint64_t c0_gpu;
    uint32_t c0_rows[DkStage_MaxGraphics + 1][16][4], c0_base_instance, dirty;
    uint8_t c0_valid[DkStage_MaxGraphics + 1];
} NvnReplayState;
typedef struct { int none; } NvnShader;
typedef struct { NvnReplayState rs; DkCmdBuf cb; DkQueue q; DkBufExtents bound; } NvnQueueHost;
static struct { NvnQueueHost queues[NVN_MAX_QUEUES]; } g_nvn;

static void *dkMemBlockGetCpuAddr(DkMemBlock m) { return m->cpu; }
static DkGpuAddr dkMemBlockGetGpuAddr(DkMemBlock m) { return m->gpu; }
static void dkCmdBufPushConstants(DkCmdBuf cb, DkGpuAddr a, uint32_t n, uint32_t off, uint32_t size,
                                  const void *d)
{
    (void)cb, (void)a, (void)n, (void)off, (void)size, (void)d;
}
static void dkCmdBufBarrier(DkCmdBuf cb, int b, uint32_t o) { (void)cb, (void)b, (void)o; }

#include "ring_banks.inc"

static void emit_bindings(DkCmdBuf cb, NvnReplayState *rs, bool compute, uint32_t qi)
{
    if (compute) {
        g_cs_owner = qi; /* as nvn_dk.c's emit_bindings */
        g_nvn.queues[qi].bound = push_stage(cb, rs, DkStage_Compute);
    }
}

#include "ring_binds.inc"

typedef struct {
    uint64_t at; /* g_c0_ring_total when it was replayed */
    DkBufExtents e;
    uint8_t want[0xA00];
    uint32_t bank;
} Job;
#define JOBS 8192u
static Job g_job[JOBS];
static uint32_t g_first, g_njob;
static uint64_t g_bad[4], g_ran[4];

static void gpu_run(uint64_t lag)
{
    while (g_njob && g_c0_ring_total - g_job[g_first % JOBS].at >= lag) {
        const Job *j = &g_job[g_first % JOBS];
        g_ran[j->bank]++;
        g_bad[j->bank] += memcmp(g_c0_ring->cpu + (j->e.addr - g_c0_ring->gpu), j->want,
                                 j->e.size) != 0;
        g_first++;
        g_njob--;
    }
}

static void dispatch(DkBufExtents e, uint32_t bank)
{
    if (g_njob == JOBS || e.size > sizeof(g_job[0].want) || !e.addr) {
        printf("test broken\n");
        exit(2);
    }
    Job *j = &g_job[(g_first + g_njob++) % JOBS];
    j->at = g_c0_ring_total;
    j->e = e;
    j->bank = bank;
    memcpy(j->want, g_c0_ring->cpu + (e.addr - g_c0_ring->gpu), e.size);
}

int main(int argc, char **argv)
{
    const uint64_t lag = argc > 1 ? strtoull(argv[1], NULL, 0) : 0;
    const bool expect_bad = argc > 2;
    static Block ring;
    ring.cpu = calloc(1, C0_RING_SIZE);
    ring.gpu = 0x500000000ull;
    g_c0_ring = &ring;
    srand(1);
    NvnQueueHost *q1 = &g_nvn.queues[0], *q2 = &g_nvn.queues[1];
    NvnReplayState *a = &q1->rs, *b = &q2->rs;
    memset(a->push_cs, 0x5A, 0x74); /* a post pass's constants: the same every frame */
    memset(b->push_cs, 0x5A, 0x74);
    /* The last frames have no post pass: queue 2 is then the only queue that
       binds compute, so its bindings stay named (cs_bound_by) and only their
       age (C0_RING_OLD) has them sent again. While queue 1 binds every frame,
       queue 2 binds again at each dispatch anyway. */
    const uint32_t frames = 6000, smaa_frames = 4000;
    for (uint32_t f = 0; f < frames; f++) {
        /* Mesh draws: parameter blocks, some with storage tables of bank 0. */
        const uint32_t n = 150u + (uint32_t)rand() % 250u;
        for (uint32_t i = 0; i < n; i++) {
            const uint32_t off = cs_ring_take(0x100);
            memset(ring.cpu + off, rand() & 0x3F, 0x100);
            if (i % 16 == 0) {
                a->ssbo[5][i / 16 % 16][0] = (uint64_t)(uint32_t)rand() << 8;
                g_c0_want_groups[0] = i;
                dispatch(c0_stage(NULL, a, DkStage_Compute, 5), 0);
            }
            if (i == 40) {
                dispatch(c2_stage(NULL, a, DkStage_Compute, 5), 1); /* never changes */
            }
            if (i == 60) {
                /* Queue 2 dispatches again with nothing bound since its first time. */
                if (!f) {
                    b->dirty = NVN_DIRTY_COMPUTE;
                }
                if ((b->dirty & NVN_DIRTY_COMPUTE) || cs_binds_due(q2)) {
                    flush_bindings(q2, true);
                }
                dispatch(q2->bound, 3);
            }
            gpu_run(lag);
        }
        /* A post pass of three dispatches (SMAA in Zelda): bound anew, the
           same constants. */
        for (uint32_t i = 0; i < (f < smaa_frames ? 3u : 0u); i++) {
            a->dirty |= NVN_DIRTY_COMPUTE;
            if ((a->dirty & NVN_DIRTY_COMPUTE) || cs_binds_due(q1)) {
                flush_bindings(q1, true);
            }
            dispatch(q1->bound, 2);
        }
        gpu_run(lag);
    }
    const uint64_t all = g_bad[0] + g_bad[1] + g_bad[2] + g_bad[3], dark = g_bad[2] / 3;
    printf("lag %lu KiB, %u frames, %lu KiB a frame, %lu rounds: wrong constants: bank 0 %lu, bank 2 "
           "%lu, bank 24 %lu (about %lu frames, %.2f a round), queue 2's kept binding %lu\n",
           (unsigned long)(lag / 1024), frames, (unsigned long)(g_c0_ring_total / frames / 1024),
           (unsigned long)g_cs_round, (unsigned long)g_bad[0], (unsigned long)g_bad[1],
           (unsigned long)g_bad[2], (unsigned long)dark, (double)dark / (double)g_cs_round,
           (unsigned long)g_bad[3]);
    free(ring.cpu);
    if (expect_bad) {
        return 0;
    }
    if (all || !g_ran[0] || !g_ran[1] || !g_ran[2] || !g_ran[3]) {
        return 1;
    }
    printf("compute ring passed\n");
    return 0;
}
