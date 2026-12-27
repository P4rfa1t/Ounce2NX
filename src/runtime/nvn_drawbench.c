/*
 * What a change between two draws costs while a long pixel shader runs
 * (nvn_bench.c times the same changes with a short one, where the GPU has
 * nothing to wait for). Measured in the NVN boot self-test with the
 * diagnostics setting, on the runtime's deko3d device (service thread).
 *
 * Each batch is DB_DRAWS draws of a small mesh (DB_QUADS separate quads, about
 * a game's plant or stone) through benchdraw_vsh.glsl and benchdraw_fsh.glsl,
 * which have the size and the bindings of a game's material shaders. One kind
 * of change goes before every draw: nothing, a uniform buffer, texture
 * handles, a storage buffer, vertex state, all of them (a game's draw), the
 * marks of the draw_timing setting, or a full wait, which shows what a draw
 * costs when nothing overlaps.
 *
 * The meshes are drawn as a game draws its main pass after a depth pass: the
 * depth buffer already holds the pixels that may be seen and the test is
 * "equal". DB_QUADS - 1 quads of each mesh are hidden behind nothing drawn
 * (they fail the test everywhere) and one is seen, with 0, 4, 64 or 400
 * pixels: the 4 columns of a line.
 *
 * One log line a kind: nanoseconds a draw, the batch's time less the time of
 * an empty batch. A kind whose cost with 4 pixels is near the full wait's
 * makes the GPU finish the pixels before it goes on.
 */
#include <switch.h>

#include <deko3d.h>
#include <stdio.h>
#include <string.h>

#include "nvn_priv.h"
#include "o2n/log.h"
#include "o2n/passtime.h"

#include "benchconst_fsh_dksh.h"
#include "benchdraw_fsh_dksh.h"
#include "benchdraw_vsh_dksh.h"

#define DB_DRAWS 128u
#define DB_RT 256u
#define DB_CELL 32u /* pixels a side: one mesh a cell */
#define DB_CELLS ((DB_RT / DB_CELL) * (DB_RT / DB_CELL))
#define DB_QUADS 17u
#define DB_VERTS (4u * DB_QUADS)
#define DB_INDICES (6u * DB_QUADS)
#define DB_CLASSES 4u
#define DB_UBOS 7u
#define DB_TEXTURES 15u
#define DB_TEX_SIZE 64u
#define DB_WAIT_NS 2000000000ll
#define DB_CMD_SIZE (1u << 20)
#define DB_BLOCK DK_UNIFORM_BUF_ALIGNMENT /* 256 bytes: one draw's buffer */

/* third_party/deko3d (o2n-deko3d-zcull.patch): one 3D engine method. */
void o2nCmdBufSetMethod3D(DkCmdBuf obj, uint32_t method, uint32_t value);
#define M_PIPE_NOP 0x68Bu

typedef struct {
    float a[5][4];
} DbVertex;

/* The data block. Vertices: DB_CLASSES - 1 sets (0 pixels uses the first
   set and leaves the depth pass out), each DB_CELLS meshes. */
#define DB_SET_SIZE (DB_CELLS * DB_VERTS * (uint32_t)sizeof(DbVertex))
#define DB_VTX 0x0u
#define DB_IDX (((DB_CLASSES - 1u) * DB_SET_SIZE + 0xffu) & ~0xffu)
#define DB_IDX_SEEN (DB_IDX + DB_CELLS * DB_INDICES * 2u)
#define DB_RING ((DB_IDX_SEEN + DB_CELLS * 6u * 2u + 0xffu) & ~0xffu)
#define DB_IMGDESC (DB_RING + (DB_DRAWS + 16u) * DB_BLOCK)
#define DB_SMPDESC (DB_IMGDESC + 16u * (uint32_t)sizeof(DkImageDescriptor))
#define DB_MARKS ((DB_SMPDESC + (uint32_t)sizeof(DkSamplerDescriptor) + 0xffu) & ~0xffu)
#define DB_TS (DB_MARKS + DB_DRAWS * 48u)
#define DB_DATA_SIZE ((DB_TS + 0x100u + 0xfffu) & ~0xfffu)

enum {
    K_NONE,
    K_WAIT,
    K_NOP,
    K_VS_UBO,
    K_PS_UBO,
    K_PS_UBO_SAME,
    K_PS_UBO_4TH,
    K_PS_UBO_UNREAD,
    K_PS_UBO7,
    K_PS_TEX1,
    K_PS_TEX15,
    K_PS_TEX15_SAME,
    K_VS_TEX1,
    K_PS_SBUF,
    K_PUSH_PS,
    K_PUSH_VS,
    K_PUSH_NONE,
    K_VTX,
    K_BASE,
    K_STATE,
    K_PS_SWITCH,
    K_GAME,
    K_GAME_SAME,
    K_MARKS,
    K_GAME_MARKS,
    K_COUNT
};

static const char *const k_kind[K_COUNT] = {
    [K_NONE] = "no change",
    [K_WAIT] = "a full wait",
    [K_NOP] = "a pipe no-op",
    [K_VS_UBO] = "vertex uniform buffer",
    [K_PS_UBO] = "pixel uniform buffer",
    [K_PS_UBO_SAME] = "pixel uniform buffer, the same again",
    [K_PS_UBO_4TH] = "pixel uniform buffer, every 4th draw",
    [K_PS_UBO_UNREAD] = "pixel uniform buffer the shader does not read",
    [K_PS_UBO7] = "7 pixel uniform buffers",
    [K_PS_TEX1] = "pixel texture",
    [K_PS_TEX15] = "15 pixel textures",
    [K_PS_TEX15_SAME] = "15 pixel textures, the same again",
    [K_VS_TEX1] = "vertex texture (not read)",
    [K_PS_SBUF] = "pixel storage buffer",
    [K_PUSH_PS] = "16 bytes written into a pixel uniform buffer",
    [K_PUSH_VS] = "16 bytes written into a vertex uniform buffer",
    [K_PUSH_NONE] = "16 bytes written into a buffer nothing reads",
    [K_VTX] = "vertex buffer and layout",
    [K_BASE] = "base vertex",
    [K_STATE] = "rasterizer, colour and depth state",
    [K_PS_SWITCH] = "other pixel shader of the same length",
    [K_GAME] = "all bindings",
    [K_GAME_SAME] = "all bindings, the same again",
    [K_MARKS] = "draw_timing's marks",
    [K_GAME_MARKS] = "all bindings and draw_timing's marks",
};

typedef struct {
    DkMemBlock code, data, img, cmd;
    DkQueue q;
    DkCmdBuf cb;
} DbRes;

typedef struct {
    DkCmdBuf cb;
    DkGpuAddr data;
    DkImageView *colour, *depth;
    const DkShader *vs, *ps, *ps2, *ps_const;
    DkVtxAttribState attr[5];
    DkVtxBufferState buf;
    DkRasterizerState rs;
    DkColorState cs;
    DkColorWriteState cws, cws_off;
    DkDepthStencilState ds_write, ds_equal;
} DrawBench;

static uint32_t db_up(uint32_t v, uint32_t a)
{
    return (v + a - 1) & ~(a - 1);
}

static void db_release(DbRes *r)
{
    if (r->q) {
        dkQueueDestroy(r->q);
    }
    if (r->cb) {
        dkCmdBufDestroy(r->cb);
    }
    DkMemBlock *mb[4] = {&r->cmd, &r->img, &r->data, &r->code};
    for (unsigned i = 0; i < 4; i++) {
        if (*mb[i]) {
            dkMemBlockDestroy(*mb[i]);
        }
    }
}

/* One quad of x0..x0+w by y0..y0+h pixels at depth z. */
static void db_quad(DbVertex *v, float x0, float y0, float w, float h, float z)
{
    const float px = 2.0f / (float)DB_RT;
    for (uint32_t i = 0; i < 4; i++) {
        const float x = x0 + ((i & 1u) ? w : 0.0f), y = y0 + ((i & 2u) ? h : 0.0f);
        v[i].a[0][0] = x * px - 1.0f;
        v[i].a[0][1] = y * px - 1.0f;
        v[i].a[0][2] = z;
        v[i].a[0][3] = 1.0f;
        for (uint32_t k = 1; k < 5; k++) {
            for (uint32_t c = 0; c < 4; c++) {
                v[i].a[k][c] = 0.125f * (float)(k + c) + (i == 3 ? 0.25f : 0.0f);
            }
        }
    }
}

/* The meshes (quad 0 the one that is seen, of 2, 8 or 20 pixels a side; the
   others 6 by 6 pixels, nearer, over the rest of the cell), their indices,
   and the uniform buffer blocks: vector 0 all 0, the others 0.5. */
static void db_fill(uint8_t *p)
{
    static const float side[DB_CLASSES - 1u] = {2.0f, 8.0f, 20.0f};
    for (uint32_t set = 0; set < DB_CLASSES - 1u; set++) {
        for (uint32_t c = 0; c < DB_CELLS; c++) {
            const float x = (float)((c % (DB_RT / DB_CELL)) * DB_CELL);
            const float y = (float)((c / (DB_RT / DB_CELL)) * DB_CELL);
            DbVertex *v = (DbVertex *)(p + DB_VTX + set * DB_SET_SIZE) + c * DB_VERTS;
            db_quad(v, x + 4.0f, y + 4.0f, side[set], side[set], 0.75f);
            for (uint32_t k = 1; k < DB_QUADS; k++) {
                db_quad(v + k * 4u, x + (float)(((k - 1u) % 4u) * 8u) + 1.0f,
                        y + (float)(((k - 1u) / 4u) * 8u) + 1.0f, 6.0f, 6.0f, 0.25f);
            }
        }
    }
    uint16_t *idx = (uint16_t *)(p + DB_IDX), *seen = (uint16_t *)(p + DB_IDX_SEEN);
    static const uint8_t corner[6] = {0, 1, 2, 2, 1, 3};
    for (uint32_t c = 0; c < DB_CELLS; c++) {
        for (uint32_t k = 0; k < DB_INDICES; k++) {
            idx[c * DB_INDICES + k] = (uint16_t)(c * DB_VERTS + (k / 6u) * 4u + corner[k % 6u]);
        }
        for (uint32_t k = 0; k < 6; k++) {
            seen[c * 6u + k] = (uint16_t)(c * DB_VERTS + corner[k]);
        }
    }
    float *u = (float *)(p + DB_RING);
    for (uint32_t i = 0; i < (DB_DRAWS + 16u) * DB_BLOCK / 4u; i++) {
        u[i] = i % (DB_BLOCK / 4u) < 4u ? 0.0f : 0.5f;
    }
}

/* Block i of the uniform buffer ring. */
static DkBufExtents db_block(const DrawBench *b, uint32_t i)
{
    return (DkBufExtents){b->data + DB_RING + (i % (DB_DRAWS + 16u)) * DB_BLOCK, DB_BLOCK};
}

static void db_ubos(const DrawBench *b, DkStage st, uint32_t n, uint32_t i)
{
    DkBufExtents e[DB_UBOS];
    for (uint32_t k = 0; k < n; k++) {
        e[k] = db_block(b, i + k);
    }
    dkCmdBufBindUniformBuffers(b->cb, st, 0, e, n);
}

static void db_textures(const DrawBench *b, DkStage st, uint32_t n, uint32_t i)
{
    DkResHandle h[DB_TEXTURES];
    for (uint32_t k = 0; k < n; k++) {
        h[k] = dkMakeTextureHandle((i + k) % 16u, 0);
    }
    dkCmdBufBindTextures(b->cb, st, 0, h, n);
}

static void db_layout(const DrawBench *b, uint32_t set)
{
    dkCmdBufBindVtxAttribState(b->cb, b->attr, 5);
    dkCmdBufBindVtxBufferState(b->cb, &b->buf, 1);
    dkCmdBufBindVtxBuffer(b->cb, 0, b->data + DB_VTX + set * DB_SET_SIZE, DB_SET_SIZE);
}

/* Every binding of a game's draw, with the values of draw i. */
static void db_game(const DrawBench *b, uint32_t set, uint32_t i)
{
    db_ubos(b, DkStage_Vertex, 4, i);
    db_ubos(b, DkStage_Fragment, DB_UBOS, i);
    dkCmdBufBindStorageBuffer(b->cb, DkStage_Fragment, 0, db_block(b, i).addr, DB_BLOCK);
    db_textures(b, DkStage_Fragment, DB_TEXTURES, i);
    db_layout(b, set);
    dkCmdBufBindIdxBuffer(b->cb, DkIdxFormat_Uint16, b->data + DB_IDX);
}

static void db_marks(const DrawBench *b, uint32_t i)
{
    const DkGpuAddr at = b->data + DB_MARKS + i * 48u;
    dkCmdBufReportCounter(b->cb, DkCounter_Timestamp, at);
    dkCmdBufReportCounter(b->cb, DkCounter_VertexShaderInvocations, at + 16u);
    dkCmdBufReportCounter(b->cb, DkCounter_FragmentShaderInvocations, at + 32u);
}

/* The change of kind k before draw i. */
static void db_change(const DrawBench *b, unsigned k, uint32_t set, uint32_t i)
{
    static const float half[4] = {0.5f, 0.5f, 0.5f, 0.5f};
    DkCmdBuf cb = b->cb;
    switch (k) {
    case K_WAIT:
        dkCmdBufBarrier(cb, DkBarrier_Primitives, 0);
        break;
    case K_NOP:
        o2nCmdBufSetMethod3D(cb, M_PIPE_NOP, 0);
        break;
    case K_VS_UBO:
        db_ubos(b, DkStage_Vertex, 1, i);
        break;
    case K_PS_UBO:
        db_ubos(b, DkStage_Fragment, 1, i);
        break;
    case K_PS_UBO_SAME:
        db_ubos(b, DkStage_Fragment, 1, 0);
        break;
    case K_PS_UBO_4TH:
        if (i % 4u == 0) {
            db_ubos(b, DkStage_Fragment, 1, i);
        }
        break;
    case K_PS_UBO_UNREAD: {
        const DkBufExtents e = db_block(b, i);
        dkCmdBufBindUniformBuffer(cb, DkStage_Fragment, DB_UBOS, e.addr, e.size);
        break;
    }
    case K_PS_UBO7:
        db_ubos(b, DkStage_Fragment, DB_UBOS, i);
        break;
    case K_PS_TEX1:
        db_textures(b, DkStage_Fragment, 1, i);
        break;
    case K_PS_TEX15:
        db_textures(b, DkStage_Fragment, DB_TEXTURES, i);
        break;
    case K_PS_TEX15_SAME:
        db_textures(b, DkStage_Fragment, DB_TEXTURES, 0);
        break;
    case K_VS_TEX1:
        db_textures(b, DkStage_Vertex, 1, i);
        break;
    case K_PS_SBUF:
        dkCmdBufBindStorageBuffer(cb, DkStage_Fragment, 0, db_block(b, i).addr, DB_BLOCK);
        break;
    case K_PUSH_PS: /* the blocks bound at the start: 0 to 6; the last vector */
        dkCmdBufPushConstants(cb, db_block(b, DB_UBOS - 1u).addr, DB_BLOCK, 0xf0, 16, half);
        break;
    case K_PUSH_VS: /* the vertex stage's alone: block 16 (db_state) */
        dkCmdBufPushConstants(cb, db_block(b, 16).addr, DB_BLOCK, 0xf0, 16, half);
        break;
    case K_PUSH_NONE:
        dkCmdBufPushConstants(cb, db_block(b, 32).addr, DB_BLOCK, 0xf0, 16, half);
        break;
    case K_VTX:
        db_layout(b, set);
        break;
    case K_STATE:
        dkCmdBufBindRasterizerState(cb, &b->rs);
        dkCmdBufBindColorState(cb, &b->cs);
        dkCmdBufBindColorWriteState(cb, &b->cws);
        dkCmdBufBindDepthStencilState(cb, &b->ds_equal);
        break;
    case K_PS_SWITCH: {
        const DkShader *ps = (i & 1u) ? b->ps2 : b->ps;
        dkCmdBufBindShaders(cb, DkStageFlag_Fragment, &ps, 1);
        break;
    }
    case K_GAME:
    case K_GAME_MARKS:
        db_game(b, set, i);
        break;
    case K_GAME_SAME:
        db_game(b, set, 0);
        break;
    default:
        break;
    }
    if (k == K_MARKS || k == K_GAME_MARKS) {
        db_marks(b, i);
    }
}

/* The targets, the depth pass (the quads that are seen) and every state the
   batch's draws need. */
static void db_state(const DrawBench *b, uint32_t cls, bool long_ps)
{
    static const DkViewport vp = {0.0f, 0.0f, (float)DB_RT, (float)DB_RT, 0.0f, 1.0f};
    static const DkScissor sc = {0, 0, DB_RT, DB_RT};
    DkCmdBuf cb = b->cb;
    const uint32_t set = cls ? cls - 1u : 0;
    dkCmdBufBindRenderTarget(cb, b->colour, b->depth);
    dkCmdBufSetViewports(cb, 0, &vp, 1);
    dkCmdBufSetScissors(cb, 0, &sc, 1);
    dkCmdBufBindRasterizerState(cb, &b->rs);
    dkCmdBufBindColorState(cb, &b->cs);
    dkCmdBufBindColorWriteState(cb, &b->cws);
    dkCmdBufBindDepthStencilState(cb, &b->ds_write);
    dkCmdBufClearColorFloat(cb, 0, DkColorMask_RGBA, 0.5f, 0.5f, 0.5f, 0.5f);
    dkCmdBufClearDepthStencil(cb, true, 1.0f, 0, 0);
    dkCmdBufBindImageDescriptorSet(cb, b->data + DB_IMGDESC, 16);
    dkCmdBufBindSamplerDescriptorSet(cb, b->data + DB_SMPDESC, 1);
    dkCmdBufBarrier(cb, DkBarrier_Full, DkInvalidateFlags_Descriptors);
    db_game(b, set, 0);
    /* Not the pixel stage's blocks: K_PUSH_VS writes one of these. */
    db_ubos(b, DkStage_Vertex, 4, 16);
    if (cls) {
        const DkShader *z[2] = {b->vs, b->ps_const};
        dkCmdBufBindColorWriteState(cb, &b->cws_off);
        dkCmdBufBindShaders(cb, DkStageFlag_GraphicsMask, z, 2);
        dkCmdBufBindIdxBuffer(cb, DkIdxFormat_Uint16, b->data + DB_IDX_SEEN);
        dkCmdBufDrawIndexed(cb, DkPrimitive_Triangles, DB_CELLS * 6u, 1, 0, 0, 0);
        dkCmdBufBindIdxBuffer(cb, DkIdxFormat_Uint16, b->data + DB_IDX);
        dkCmdBufBindColorWriteState(cb, &b->cws);
    }
    const DkShader *sh[2] = {b->vs, long_ps ? b->ps : b->ps_const};
    dkCmdBufBindShaders(cb, DkStageFlag_GraphicsMask, sh, 2);
    dkCmdBufBindDepthStencilState(cb, &b->ds_equal);
}

/* The batch of kind k (K_COUNT: empty) between two timestamps; pixels: the
   pixel shader's runs, counted (NULL: not wanted). Its time in ticks, 0 when
   the GPU work did not finish. */
static uint64_t db_run(const DrawBench *b, const DbRes *r, unsigned k, uint32_t cls, bool long_ps,
                       uint32_t e0, uint64_t *pixels)
{
    DkCmdBuf cb = b->cb;
    const uint32_t set = cls ? cls - 1u : 0;
    volatile uint64_t *ts = (volatile uint64_t *)((uint8_t *)dkMemBlockGetCpuAddr(r->data) + DB_TS);
    memset((void *)ts, 0, 64);
    dkCmdBufClear(cb);
    dkCmdBufAddMemory(cb, r->cmd, 0, DB_CMD_SIZE);
    db_state(b, cls, long_ps);
    dkCmdBufBarrier(cb, DkBarrier_Full, 0);
    if (pixels) {
        dkCmdBufReportCounter(cb, DkCounter_FragmentShaderInvocations, b->data + DB_TS + 32u);
    }
    dkCmdBufReportCounter(cb, DkCounter_Timestamp, b->data + DB_TS);
    for (uint32_t i = 0; k < K_COUNT && i < DB_DRAWS; i++) {
        const uint32_t cell = i % DB_CELLS;
        db_change(b, k, set, i);
        if (k == K_BASE) {
            dkCmdBufDrawIndexed(cb, DkPrimitive_Triangles, DB_INDICES, 1, 0,
                                (int32_t)(cell * DB_VERTS), 0);
        } else {
            dkCmdBufDrawIndexed(cb, DkPrimitive_Triangles, DB_INDICES, 1, cell * DB_INDICES, 0, 0);
        }
    }
    dkCmdBufBarrier(cb, DkBarrier_Full, 0);
    dkCmdBufReportCounter(cb, DkCounter_Timestamp, b->data + DB_TS + 16u);
    if (pixels) {
        dkCmdBufReportCounter(cb, DkCounter_FragmentShaderInvocations, b->data + DB_TS + 48u);
    }
    dkQueueSubmitCommands(r->q, dkCmdBufFinishList(cb));
    DkFence done;
    dkQueueSignalFence(r->q, &done, true);
    dkQueueFlush(r->q);
    DkResult wr = dkFenceWait(&done, DB_WAIT_NS);
    if (wr != DkResult_Success || o2n_nvn_dk_errors() != e0) {
        O2N_ERR("gfx draw bench: %s: the GPU work did not finish (wait %d, deko3d errors %u)",
                k < K_COUNT ? k_kind[k] : "empty batch", wr, o2n_nvn_dk_errors() - e0);
        return 0;
    }
    if (pixels) {
        *pixels = ts[6] - ts[4];
    }
    return ts[1] && ts[3] > ts[1] ? ts[3] - ts[1] : 0;
}

/* Kind k's line: nanoseconds a draw for each pixel class, the better of two
   runs. False when the GPU work did not finish. */
static bool db_line(const DrawBench *b, const DbRes *r, unsigned k, bool long_ps, uint32_t e0,
                    uint64_t empty)
{
    uint32_t ns[DB_CLASSES];
    for (uint32_t c = 0; c < DB_CLASSES; c++) {
        uint64_t best = 0;
        for (unsigned pass = 0; pass < 2; pass++) {
            const uint64_t t = db_run(b, r, k, c, long_ps, e0, NULL);
            if (!t) {
                return false;
            }
            best = !best || t < best ? t : best;
        }
        ns[c] = (uint32_t)(o2n_gpu_ticks_to_ns(best > empty ? best - empty : 0) / DB_DRAWS);
    }
    O2N_INFO("gfx draw bench: %s%s: %u %u %u %u", k_kind[k],
             long_ps ? "" : " (short pixel shader)", ns[0], ns[1], ns[2], ns[3]);
    return true;
}

/* A module's code at `at` in the code block. */
static bool db_shader(DkMemBlock code, const uint8_t *mod, uint32_t size, uint32_t *at,
                      DkShader *sh)
{
    uint32_t h[4];
    if (size < sizeof(h)) {
        return false;
    }
    memcpy(h, mod, sizeof(h));
    if (h[0] != 0x48534B44u || (uint64_t)h[2] + h[3] > size || !h[3]) {
        return false;
    }
    memcpy((uint8_t *)dkMemBlockGetCpuAddr(code) + *at, mod + h[2], h[3]);
    DkShaderMaker sm;
    dkShaderMakerDefaults(&sm, code, *at);
    sm.control = mod;
    dkShaderInitialize(sh, &sm);
    *at = db_up(*at + h[3], DK_SHADER_CODE_ALIGNMENT);
    return dkShaderIsValid(sh);
}

static void db_measure(const DrawBench *b, DbRes *r, uint32_t e0)
{
    uint64_t px[DB_CLASSES] = {0};
    for (uint32_t c = 0; c < DB_CLASSES; c++) {
        if (!db_run(b, r, K_NONE, c, true, e0, &px[c])) {
            return; /* the queue may still run: its memory is not freed */
        }
    }
    db_run(b, r, K_COUNT, 0, true, e0, NULL);
    const uint64_t empty = db_run(b, r, K_COUNT, 0, true, e0, NULL);
    if (!empty) {
        return;
    }
    O2N_INFO("gfx draw bench: %u draws of %u triangles a batch, a pixel shader of %u bytes; "
             "pixels shaded a draw: %lu %lu %lu %lu; the lines give ns a draw for each",
             DB_DRAWS, DB_INDICES / 3u, (unsigned)benchdraw_fsh_dksh_size,
             (unsigned long)(px[0] / DB_DRAWS), (unsigned long)(px[1] / DB_DRAWS),
             (unsigned long)(px[2] / DB_DRAWS), (unsigned long)(px[3] / DB_DRAWS));
    for (unsigned k = 0; k < K_COUNT; k++) {
        if (!db_line(b, r, k, true, e0, empty)) {
            return;
        }
    }
    static const uint8_t with_short[] = {K_NONE, K_WAIT, K_PS_UBO, K_PS_TEX15, K_GAME};
    for (unsigned i = 0; i < sizeof(with_short); i++) {
        if (!db_line(b, r, with_short[i], false, e0, empty)) {
            return;
        }
    }
    db_release(r);
}

void o2n_nvn_draw_bench(DkDevice dev)
{
    const u64 t0 = armGetSystemTick();
    DbRes r = {0};
    DkMemBlockMaker mm;
    dkMemBlockMakerDefaults(&mm, dev,
                            db_up(2u * benchdraw_fsh_dksh_size + benchdraw_vsh_dksh_size +
                                      benchconst_fsh_dksh_size + 4u * DK_SHADER_CODE_ALIGNMENT +
                                      DK_SHADER_CODE_UNUSABLE_SIZE,
                                  DK_MEMBLOCK_ALIGNMENT));
    mm.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached | DkMemBlockFlags_Code;
    r.code = o2n_nvn_memblock(&mm);
    dkMemBlockMakerDefaults(&mm, dev, DB_DATA_SIZE);
    r.data = r.code ? o2n_nvn_memblock(&mm) : NULL;
    dkMemBlockMakerDefaults(&mm, dev, DB_CMD_SIZE);
    r.cmd = r.data ? o2n_nvn_memblock(&mm) : NULL;

    /* The colour and depth targets and the texture every handle names. */
    DkImageLayout lay[3];
    uint32_t at[3], img_size = 0;
    for (unsigned i = 0; i < 3; i++) {
        DkImageLayoutMaker lm;
        dkImageLayoutMakerDefaults(&lm, dev);
        lm.flags = DkImageFlags_UsageRender;
        lm.format = i == 1 ? DkImageFormat_ZF32 : DkImageFormat_RGBA8_Unorm;
        lm.dimensions[0] = lm.dimensions[1] = i == 2 ? DB_TEX_SIZE : DB_RT;
        dkImageLayoutInitialize(&lay[i], &lm);
        at[i] = db_up(img_size, dkImageLayoutGetAlignment(&lay[i]));
        img_size = at[i] + (uint32_t)dkImageLayoutGetSize(&lay[i]);
    }
    dkMemBlockMakerDefaults(&mm, dev, db_up(img_size, DK_MEMBLOCK_ALIGNMENT));
    mm.flags = DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image;
    r.img = r.cmd ? o2n_nvn_memblock(&mm) : NULL;
    if (!r.img) {
        O2N_ERR("gfx draw bench: memory blocks (data 0x%x): failed", DB_DATA_SIZE);
        db_release(&r);
        return;
    }
    const uint32_t e0 = o2n_nvn_dk_errors();
    DkImage im[3];
    DkImageView view[3];
    for (unsigned i = 0; i < 3; i++) {
        dkImageInitialize(&im[i], &lay[i], r.img, at[i]);
        dkImageViewDefaults(&view[i], &im[i]);
    }
    DkShader vs, ps, ps2, pc;
    uint32_t code_at = 0;
    const bool ok =
        db_shader(r.code, benchdraw_vsh_dksh, benchdraw_vsh_dksh_size, &code_at, &vs) &&
        db_shader(r.code, benchdraw_fsh_dksh, benchdraw_fsh_dksh_size, &code_at, &ps) &&
        db_shader(r.code, benchdraw_fsh_dksh, benchdraw_fsh_dksh_size, &code_at, &ps2) &&
        db_shader(r.code, benchconst_fsh_dksh, benchconst_fsh_dksh_size, &code_at, &pc);
    DkQueueMaker qm;
    dkQueueMakerDefaults(&qm, dev);
    r.q = ok ? dkQueueCreate(&qm) : NULL;
    DkCmdBufMaker cbm;
    dkCmdBufMakerDefaults(&cbm, dev);
    r.cb = r.q ? dkCmdBufCreate(&cbm) : NULL;
    if (!r.cb || o2n_nvn_dk_errors() != e0) {
        O2N_ERR("gfx draw bench: shaders, queue or command buffer: failed");
        db_release(&r);
        return;
    }

    uint8_t *cpu = dkMemBlockGetCpuAddr(r.data);
    memset(cpu, 0, DB_DATA_SIZE);
    db_fill(cpu);
    DkImageDescriptor id;
    dkImageDescriptorInitialize(&id, &view[2], false, false);
    for (uint32_t i = 0; i < 16; i++) {
        memcpy(cpu + DB_IMGDESC + i * sizeof(id), &id, sizeof(id));
    }
    DkSampler smp;
    dkSamplerDefaults(&smp);
    smp.minFilter = smp.magFilter = DkFilter_Linear;
    DkSamplerDescriptor sd;
    dkSamplerDescriptorInitialize(&sd, &smp);
    memcpy(cpu + DB_SMPDESC, &sd, sizeof(sd));

    static DrawBench b; /* off the service thread's stack */
    memset(&b, 0, sizeof(b));
    b.cb = r.cb;
    b.data = dkMemBlockGetGpuAddr(r.data);
    b.colour = &view[0];
    b.depth = &view[1];
    b.vs = &vs;
    b.ps = &ps;
    b.ps2 = &ps2;
    b.ps_const = &pc;
    for (uint32_t a = 0; a < 5; a++) {
        b.attr[a] = (DkVtxAttribState){.bufferId = 0, .isFixed = 0, .offset = a * 16u,
                                       .size = DkVtxAttribSize_4x32,
                                       .type = DkVtxAttribType_Float, .isBgra = 0};
    }
    b.buf = (DkVtxBufferState){sizeof(DbVertex), 0};
    dkRasterizerStateDefaults(&b.rs);
    b.rs.cullMode = DkFace_None;
    dkColorStateDefaults(&b.cs);
    dkColorWriteStateDefaults(&b.cws);
    b.cws_off = b.cws;
    dkColorWriteStateSetMask(&b.cws_off, 0, 0);
    dkDepthStencilStateDefaults(&b.ds_write);
    b.ds_write.depthTestEnable = true;
    b.ds_write.depthWriteEnable = true;
    b.ds_write.depthCompareOp = DkCompareOp_Always;
    b.ds_equal = b.ds_write;
    b.ds_equal.depthWriteEnable = false;
    b.ds_equal.depthCompareOp = DkCompareOp_Equal;

    /* The texture: one clear. */
    dkCmdBufAddMemory(r.cb, r.cmd, 0, DB_CMD_SIZE);
    static const DkScissor ts = {0, 0, DB_TEX_SIZE, DB_TEX_SIZE};
    dkCmdBufBindRenderTarget(r.cb, &view[2], NULL);
    dkCmdBufSetScissors(r.cb, 0, &ts, 1);
    dkCmdBufClearColorFloat(r.cb, 0, DkColorMask_RGBA, 0.25f, 0.5f, 0.25f, 0.5f);
    dkCmdBufBarrier(r.cb, DkBarrier_Full, DkInvalidateFlags_Image | DkInvalidateFlags_L2Cache);
    dkQueueSubmitCommands(r.q, dkCmdBufFinishList(r.cb));
    dkQueueWaitIdle(r.q);

    db_measure(&b, &r, e0);
    O2N_INFO("gfx draw bench: done in %lu ms",
             (unsigned long)(armTicksToNs(armGetSystemTick() - t0) / 1000000ULL));
}
