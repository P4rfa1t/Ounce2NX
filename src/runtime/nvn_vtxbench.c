/*
 * What the inputs of a vertex shader cost the GPU (nvn_bench.c times 1, 3
 * and 11 inputs of 16 bytes each with short shaders). Measured in the NVN
 * boot self-test with the diagnostics setting, on the runtime's deko3d
 * device (service thread).
 *
 * Every line draws the same VB_TRIS two-pixel triangles with the same vertex
 * shader (benchin_vsh.glsl), which uses the position alone. What changes is
 * the list of inputs in the shader's program header (words 6 to 9, a bit a
 * component): the GPU fetches and hands over what the header lists, whatever
 * the code reads. So the difference between two lines is the cost of the
 * inputs and nothing else.
 *
 *  - a stream for each input, as most models have them: 1, 2, 3 and 5;
 *  - the data of the 5 streams in one 28-byte vertex, as 5 inputs and as 2
 *    inputs of 16 and 12 bytes;
 *  - a 24-byte vertex of 4 inputs, and the same bytes as 2 inputs of 16 and
 *    8 bytes.
 *
 * So a line tells whether the GPU charges by the stream, by the input or by
 * the byte. Each is drawn as a list with 3 vertices of its own a triangle,
 * and as strips in list order whose triangles share theirs (about 1 a
 * triangle, as in a model), and each with none, one and two blocks of 128
 * multiply-adds in the shader: a cost that is gone with a long shader is
 * hidden behind it in a game too.
 */
#include <switch.h>

#include <deko3d.h>
#include <string.h>

#include "nvn_priv.h"
#include "o2n/log.h"

#include "benchconst_fsh_dksh.h"
#include "benchin_vsh_dksh.h"

#define VB_RT 64u
#define VB_CELLS 25u                  /* squares a strip */
#define VB_STRIP (2u * VB_CELLS + 2u) /* its vertices */
#define VB_STRIPS 200u
#define VB_TRIS (VB_STRIPS * VB_CELLS * 2u)
#define VB_OWN (3u * VB_TRIS) /* vertices of the list: first in each stream, the strips' after */
#define VB_VERTS (VB_OWN + VB_STRIPS * VB_STRIP)
#define VB_WORKS 3u /* blocks of work: 0, 1, 2 */
#define VB_REPEATS 3u
#define VB_WAIT_NS 2000000000ll
#define VB_CMD_SIZE 0x10000u
#define VB_CODE_SIZE 0x10000u

/* The streams: position, 4 streams of 4 bytes, the vertices of 28 and of 24
   bytes, which begin with the position. */
enum { VB_POS, VB_NRM, VB_TAN, VB_TEX, VB_COL, VB_28, VB_24, VB_STREAMS };
static const uint8_t k_stride[VB_STREAMS] = {12, 4, 4, 4, 4, 28, 24};
#define VB_BYTES (12u + 4u * 4u + 28u + 24u) /* a vertex in all streams */

/* The data block: the streams, the strips' indices, a uniform buffer for
   each amount of work, the reports. */
#define VB_UP(x) (((x) + 0xffu) & ~0xffu)
#define VB_IDX (VB_UP(VB_VERTS * VB_BYTES) + VB_STREAMS * 0x100u)
#define VB_UBO VB_UP(VB_IDX + VB_OWN * 4u)
#define VB_REP (VB_UBO + VB_WORKS * DK_UNIFORM_BUF_ALIGNMENT)
#define VB_DATA_SIZE ((VB_REP + 0x100u + 0xfffu) & ~0xfffu)

typedef struct {
    uint8_t loc, comps; /* the input and its components, x the lowest bit */
    uint8_t stream, off, size, type;
} VbIn;

typedef struct {
    const char *name;
    uint8_t n;
    VbIn in[5];
} VbKind;

#define POS(s) {0, 0x7, s, 0, DkVtxAttribSize_3x32, DkVtxAttribType_Float}
#define NRM(s, at) {1, 0x7, s, at, DkVtxAttribSize_10_10_10_2, DkVtxAttribType_Snorm}
#define TAN(s, at) {2, 0xf, s, at, DkVtxAttribSize_4x8, DkVtxAttribType_Snorm}
#define TEX(s, at) {8, 0x3, s, at, DkVtxAttribSize_2x16, DkVtxAttribType_Unorm}
#define COL(s, at) {12, 0xf, s, at, DkVtxAttribSize_4x8, DkVtxAttribType_Unorm}

static const VbKind k_kind[] = {
    {"1 stream", 1, {POS(VB_POS)}},
    {"2 streams", 2, {POS(VB_POS), NRM(VB_NRM, 0)}},
    {"3 streams", 3, {POS(VB_POS), NRM(VB_NRM, 0), TAN(VB_TAN, 0)}},
    {"5 streams",
     5,
     {POS(VB_POS), NRM(VB_NRM, 0), TAN(VB_TAN, 0), TEX(VB_TEX, 0), COL(VB_COL, 0)}},
    {"28-byte vertices, 5 inputs",
     5,
     {POS(VB_28), NRM(VB_28, 12), TAN(VB_28, 16), TEX(VB_28, 20), COL(VB_28, 24)}},
    /* With the position's bits fetched as integers the shader reads them as
       the floats they are: the same triangles. */
    {"28-byte vertices, the same bytes as 2 inputs",
     2,
     {{0, 0xf, VB_28, 0, DkVtxAttribSize_4x32, DkVtxAttribType_Uint},
      {1, 0x7, VB_28, 16, DkVtxAttribSize_3x32, DkVtxAttribType_Uint}}},
    {"24-byte vertices, position", 1, {POS(VB_24)}},
    {"24-byte vertices, 4 inputs",
     4,
     {POS(VB_24),
      NRM(VB_24, 12),
      {3, 0xf, VB_24, 16, DkVtxAttribSize_4x8, DkVtxAttribType_Uint},
      {4, 0x3, VB_24, 20, DkVtxAttribSize_2x8, DkVtxAttribType_Uint}}},
    {"24-byte vertices, the same bytes as 2 inputs",
     2,
     {{0, 0xf, VB_24, 0, DkVtxAttribSize_4x32, DkVtxAttribType_Uint},
      {1, 0x3, VB_24, 16, DkVtxAttribSize_2x32, DkVtxAttribType_Uint}}},
};
#define VB_KINDS (sizeof(k_kind) / sizeof(k_kind[0]))

typedef struct {
    DkMemBlock code, data, img, cmd;
    DkQueue q;
    DkCmdBuf cb;
    DkGpuAddr gpu;
    uint8_t *cpu;
    uint32_t at[VB_STREAMS]; /* the streams in the data block */
    DkImageView view;
    DkShader vs[VB_KINDS]; /* one program, a header a kind */
    DkShader ps;
    uint32_t e0;
} VtxBench;

static void vb_release(VtxBench *b)
{
    if (b->q) {
        dkQueueDestroy(b->q);
    }
    if (b->cb) {
        dkCmdBufDestroy(b->cb);
    }
    DkMemBlock mb[4] = {b->cmd, b->img, b->data, b->code};
    for (unsigned i = 0; i < 4; i++) {
        if (mb[i]) {
            dkMemBlockDestroy(mb[i]);
        }
    }
}

/* Vertex i of every stream, at x, y. The other data is the same for all: the
   normal +z, the tangent +x, any texture coordinate and colour. */
static void vb_vertex(const VtxBench *b, uint32_t i, float x, float y)
{
    const float pos[3] = {x, y, 0.5f};
    const uint32_t rest[4] = {511u << 20, 0x7f00007fu, 0x40008000u, 0x80402010u};
    for (uint32_t s = 0; s < VB_STREAMS; s++) {
        uint8_t *v = b->cpu + b->at[s] + i * k_stride[s];
        if (k_stride[s] == 4) {
            memcpy(v, &rest[s - VB_NRM], 4);
        } else {
            memcpy(v, pos, 12);
            memcpy(v + 12, rest, k_stride[s] - 12u);
        }
    }
}

/* VB_STRIPS rows of VB_CELLS two-pixel squares, each square two triangles:
   as a list with vertices of its own a corner, and as shared vertices with
   their index list. Then the uniform buffers (benchin_vsh.glsl). */
static void vb_fill(VtxBench *b)
{
    uint32_t at = 0;
    for (uint32_t s = 0; s < VB_STREAMS; s++) {
        b->at[s] = at;
        at = VB_UP(at + VB_VERTS * k_stride[s]);
    }
    const float sz = 4.0f / (float)VB_RT;
    const uint32_t rows = VB_RT / 2u - 1u;
    uint32_t *idx = (uint32_t *)(b->cpu + VB_IDX);
    uint32_t own = 0;
    for (uint32_t s = 0; s < VB_STRIPS; s++) {
        const uint32_t first = VB_OWN + s * VB_STRIP;
        const float x0 = -1.0f + sz * (float)(1u + (s / rows) % (rows - VB_CELLS + 1u));
        const float y0 = -1.0f + sz * (float)(1u + s % rows);
        for (uint32_t i = 0; i < VB_STRIP; i++) {
            const uint32_t col = i / 2u;
            vb_vertex(b, first + i, x0 + sz * (float)col, y0 + ((i & 1u) ? sz : 0.0f));
        }
        for (uint32_t c = 0; c < VB_CELLS; c++) {
            const uint32_t a = 2u * c, corner[6] = {a, a + 2u, a + 1u, a + 2u, a + 3u, a + 1u};
            for (uint32_t j = 0; j < 6; j++, own++) {
                const uint32_t v = corner[j], col = v / 2u;
                idx[own] = first + v;
                vb_vertex(b, own, x0 + sz * (float)col, y0 + ((v & 1u) ? sz : 0.0f));
            }
        }
    }
    for (int32_t w = 0; w < (int32_t)VB_WORKS; w++) {
        float u[12];
        for (uint32_t i = 0; i < 12; i++) {
            u[i] = i < 4 ? 0.5f : i < 8 ? 0.25f : 0.0f;
        }
        uint8_t *p = b->cpu + VB_UBO + (uint32_t)w * DK_UNIFORM_BUF_ALIGNMENT;
        memcpy(p, u, sizeof(u));
        memcpy(p + sizeof(u), &w, sizeof(w));
    }
}

/* Copies a module's code to *at and initialises its shader; with kind, the
   program header there lists that kind's inputs. */
static bool vb_shader(const VtxBench *b, const uint8_t *mod, uint32_t size, uint32_t *at,
                      const VbKind *kind, DkShader *sh)
{
    uint32_t h[6], entry;
    if (size < sizeof(h)) {
        return false;
    }
    memcpy(h, mod, sizeof(h));
    if (h[0] != 0x48534B44u || (uint64_t)h[2] + h[3] > size || (uint64_t)h[4] + 8u > h[2]) {
        return false;
    }
    memcpy(&entry, mod + h[4] + 4u, sizeof(entry));
    if ((uint64_t)entry + 0x50u > h[3] ||
        (uint64_t)*at + h[3] + DK_SHADER_CODE_UNUSABLE_SIZE > VB_CODE_SIZE) {
        return false;
    }
    uint8_t *code = (uint8_t *)dkMemBlockGetCpuAddr(b->code) + *at;
    memcpy(code, mod + h[2], h[3]);
    if (kind) {
        uint32_t inputs[4] = {0};
        for (uint32_t i = 0; i < kind->n; i++) {
            const uint32_t loc = kind->in[i].loc;
            inputs[loc / 8u] |= (uint32_t)kind->in[i].comps << (loc % 8u * 4u);
        }
        memcpy(code + entry + 6u * 4u, inputs, sizeof(inputs));
    }
    DkShaderMaker sm;
    dkShaderMakerDefaults(&sm, b->code, *at);
    sm.control = mod;
    dkShaderInitialize(sh, &sm);
    *at = (*at + h[3] + DK_SHADER_CODE_ALIGNMENT - 1u) & ~(DK_SHADER_CODE_ALIGNMENT - 1u);
    return dkShaderIsValid(sh);
}

/* The state of a kind's draws. */
static void vb_state(const VtxBench *b, uint32_t kind, uint32_t work)
{
    static const DkViewport vp = {0.0f, 0.0f, (float)VB_RT, (float)VB_RT, 0.0f, 1.0f};
    static const DkScissor sc = {0, 0, VB_RT, VB_RT};
    const VbKind *k = &k_kind[kind];
    DkCmdBuf cb = b->cb;
    DkRasterizerState rs;
    DkColorState cs;
    DkColorWriteState cws;
    DkDepthStencilState ds;
    dkRasterizerStateDefaults(&rs);
    rs.cullMode = DkFace_None;
    dkColorStateDefaults(&cs);
    dkColorWriteStateDefaults(&cws);
    dkDepthStencilStateDefaults(&ds);
    ds.depthTestEnable = false;
    ds.depthWriteEnable = false;
    dkCmdBufBindRenderTarget(cb, &b->view, NULL);
    dkCmdBufSetViewports(cb, 0, &vp, 1);
    dkCmdBufSetScissors(cb, 0, &sc, 1);
    dkCmdBufBindRasterizerState(cb, &rs);
    dkCmdBufBindColorState(cb, &cs);
    dkCmdBufBindColorWriteState(cb, &cws);
    dkCmdBufBindDepthStencilState(cb, &ds);
    const DkShader *sh[2] = {&b->vs[kind], &b->ps};
    dkCmdBufBindShaders(cb, DkStageFlag_GraphicsMask, sh, 2);
    dkCmdBufBindUniformBuffer(cb, DkStage_Vertex, 0,
                              b->gpu + VB_UBO + work * DK_UNIFORM_BUF_ALIGNMENT,
                              DK_UNIFORM_BUF_ALIGNMENT);
    /* Locations 0 to 15; those the kind has no input for stay unset. */
    DkVtxAttribState at[16];
    for (uint32_t i = 0; i < 16; i++) {
        at[i] = (DkVtxAttribState){.isFixed = 1, .size = DkVtxAttribSize_1x32,
                                   .type = DkVtxAttribType_Float};
    }
    for (uint32_t i = 0; i < k->n; i++) {
        at[k->in[i].loc] = (DkVtxAttribState){.bufferId = k->in[i].stream, .offset = k->in[i].off,
                                              .size = k->in[i].size, .type = k->in[i].type};
    }
    DkVtxBufferState st[VB_STREAMS];
    DkBufExtents ext[VB_STREAMS];
    for (uint32_t i = 0; i < VB_STREAMS; i++) {
        st[i] = (DkVtxBufferState){k_stride[i], 0};
        ext[i] = (DkBufExtents){b->gpu + b->at[i], VB_VERTS * k_stride[i]};
    }
    dkCmdBufBindVtxAttribState(cb, at, 16);
    dkCmdBufBindVtxBufferState(cb, st, VB_STREAMS);
    dkCmdBufBindVtxBuffers(cb, 0, ext, VB_STREAMS);
    dkCmdBufBindIdxBuffer(cb, DkIdxFormat_Uint32, b->gpu + VB_IDX);
}

/* One draw of the triangles, as a list or as strips: the fastest of
   VB_REPEATS in picoseconds (0: it failed), *runs its vertex shader runs. */
static uint64_t vb_time(const VtxBench *b, uint32_t kind, uint32_t work, bool strips,
                        uint64_t *runs)
{
    volatile uint64_t *rep = (volatile uint64_t *)(b->cpu + VB_REP);
    const DkGpuAddr at = b->gpu + VB_REP;
    uint64_t best = 0;
    for (uint32_t r = 0; r < VB_REPEATS; r++) {
        for (uint32_t i = 0; i < 8; i++) {
            rep[i] = 0;
        }
        dkCmdBufClear(b->cb);
        dkCmdBufAddMemory(b->cb, b->cmd, 0, VB_CMD_SIZE);
        vb_state(b, kind, work);
        dkCmdBufBarrier(b->cb, DkBarrier_Full, 0);
        dkCmdBufReportCounter(b->cb, DkCounter_VertexShaderInvocations, at);
        dkCmdBufReportCounter(b->cb, DkCounter_Timestamp, at + 16u);
        if (strips) {
            dkCmdBufDrawIndexed(b->cb, DkPrimitive_Triangles, VB_OWN, 1, 0, 0, 0);
        } else {
            dkCmdBufDraw(b->cb, DkPrimitive_Triangles, VB_OWN, 1, 0, 0);
        }
        dkCmdBufBarrier(b->cb, DkBarrier_Full, 0);
        dkCmdBufReportCounter(b->cb, DkCounter_Timestamp, at + 32u);
        dkCmdBufReportCounter(b->cb, DkCounter_VertexShaderInvocations, at + 48u);
        dkQueueSubmitCommands(b->q, dkCmdBufFinishList(b->cb));
        DkFence done;
        dkQueueSignalFence(b->q, &done, true);
        dkQueueFlush(b->q);
        if (dkFenceWait(&done, VB_WAIT_NS) != DkResult_Success ||
            o2n_nvn_dk_errors() != b->e0) {
            O2N_ERR("gfx vertex bench: %s: the GPU work did not finish (deko3d errors %u)",
                    k_kind[kind].name, o2n_nvn_dk_errors() - b->e0);
            return 0;
        }
        /* A report is the value, then the time in ticks of 614.4 a
           microsecond (nvn_bench.c). */
        const uint64_t ps = (rep[5] - rep[3]) * 625000u / 384u;
        if (!best || ps < best) {
            best = ps;
        }
        *runs = rep[6] - rep[0];
    }
    return best;
}

/* False: the queue may still run, its memory is not freed. */
static bool vb_measure(const VtxBench *b)
{
    O2N_INFO("gfx vertex bench: %u triangles a draw, a vertex shader with 0, 128 and 256 "
             "multiply-adds (the 3 numbers): ps a run with 3 runs a triangle, then ps a triangle "
             "in strips",
             VB_TRIS);
    for (uint32_t k = 0; k < VB_KINDS; k++) {
        uint64_t t[2][VB_WORKS], runs[2] = {0};
        for (uint32_t i = 0; i < 2u * VB_WORKS; i++) {
            const uint32_t s = i / VB_WORKS, w = i % VB_WORKS;
            t[s][w] = vb_time(b, k, w, s != 0, &runs[s]);
            if (!t[s][w]) {
                return false;
            }
            t[s][w] /= s ? VB_TRIS : VB_OWN;
        }
        O2N_INFO("gfx vertex bench: %s: %lu %lu %lu ps a run (%lu runs); in strips %lu %lu %lu ps "
                 "a triangle (%lu runs)",
                 k_kind[k].name, (unsigned long)t[0][0], (unsigned long)t[0][1],
                 (unsigned long)t[0][2], (unsigned long)runs[0], (unsigned long)t[1][0],
                 (unsigned long)t[1][1], (unsigned long)t[1][2], (unsigned long)runs[1]);
    }
    return true;
}

void o2n_nvn_vertex_bench(DkDevice dev)
{
    const u64 t0 = armGetSystemTick();
    static VtxBench b; /* off the service thread's stack */
    memset(&b, 0, sizeof(b));
    DkMemBlockMaker mm;
    dkMemBlockMakerDefaults(&mm, dev, VB_CODE_SIZE);
    mm.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached | DkMemBlockFlags_Code;
    b.code = o2n_nvn_memblock(&mm);
    dkMemBlockMakerDefaults(&mm, dev, VB_DATA_SIZE);
    b.data = b.code ? o2n_nvn_memblock(&mm) : NULL;
    dkMemBlockMakerDefaults(&mm, dev, VB_CMD_SIZE);
    b.cmd = b.data ? o2n_nvn_memblock(&mm) : NULL;
    DkImageLayoutMaker lm;
    dkImageLayoutMakerDefaults(&lm, dev);
    lm.flags = DkImageFlags_UsageRender;
    lm.format = DkImageFormat_RGBA8_Unorm;
    lm.dimensions[0] = lm.dimensions[1] = VB_RT;
    DkImageLayout lay;
    dkImageLayoutInitialize(&lay, &lm);
    const uint32_t img = (uint32_t)dkImageLayoutGetSize(&lay) + DK_MEMBLOCK_ALIGNMENT - 1u;
    dkMemBlockMakerDefaults(&mm, dev, img & ~(DK_MEMBLOCK_ALIGNMENT - 1u));
    mm.flags = DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image;
    b.img = b.cmd ? o2n_nvn_memblock(&mm) : NULL;
    if (!b.img) {
        O2N_ERR("gfx vertex bench: memory blocks (data 0x%x): failed", VB_DATA_SIZE);
        vb_release(&b);
        return;
    }
    b.e0 = o2n_nvn_dk_errors();
    b.gpu = dkMemBlockGetGpuAddr(b.data);
    b.cpu = dkMemBlockGetCpuAddr(b.data);
    DkImage im;
    dkImageInitialize(&im, &lay, b.img, 0);
    dkImageViewDefaults(&b.view, &im);
    uint32_t at = 0;
    bool ok = vb_shader(&b, benchconst_fsh_dksh, benchconst_fsh_dksh_size, &at, NULL, &b.ps);
    for (uint32_t k = 0; ok && k < VB_KINDS; k++) {
        ok = vb_shader(&b, benchin_vsh_dksh, benchin_vsh_dksh_size, &at, &k_kind[k], &b.vs[k]);
    }
    DkQueueMaker qm;
    dkQueueMakerDefaults(&qm, dev);
    b.q = ok ? dkQueueCreate(&qm) : NULL;
    DkCmdBufMaker cbm;
    dkCmdBufMakerDefaults(&cbm, dev);
    b.cb = b.q ? dkCmdBufCreate(&cbm) : NULL;
    if (!b.cb || o2n_nvn_dk_errors() != b.e0) {
        O2N_ERR("gfx vertex bench: shaders, queue or command buffer: failed");
        vb_release(&b);
        return;
    }
    vb_fill(&b);
    if (!vb_measure(&b)) {
        return;
    }
    vb_release(&b);
    O2N_INFO("gfx vertex bench: done in %lu ms",
             (unsigned long)(armTicksToNs(armGetSystemTick() - t0) / 1000000ULL));
}
