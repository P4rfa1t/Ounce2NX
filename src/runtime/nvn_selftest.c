/*
 * NVN layer self-test (launcher thread, before game entry): the path a game
 * frame takes, without the display. Through the runtime's own NVN table
 * (o2n_nvn_lookup, as the game gets it): a device, a memory pool, a queue,
 * a linear render target, a command buffer that clears it, a submit, a sync
 * wait, and the cleared pixel read back by the CPU. Everything is finalized
 * and the deko3d device is closed again, so the game's own window origin and
 * depth modes apply to the device it gets.
 */

#include <switch.h>

#include <malloc.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "benchconst_fsh_dksh.h"
#include "depthcopy_fsh_dksh.h"
#include "upscale_vsh_dksh.h"
#include "nvn_priv.h"
#include "o2n/arena.h"
#include "o2n/commit_boot.h"
#include "o2n/config.h"
#include "o2n/gate.h"
#include "o2n/gfx.h"
#include "o2n/giveback.h"
#include "o2n/log.h"
#include "o2n/nvn_fmt.h"
#include "o2n/nvn_pack.h"
#include "o2n/nvn_vmap.h"

/* Service thread, once per device. The two 64 KiB image slots are disjoint
   even for depth mappings. Both CE transfers run in separate submissions
   from the graphics copy, including when the destination is immediately drawn to. */
enum { PROBE_W = 128, PROBE_H = 32, PROBE_CMD = 16384 };

/* Device lifetime. Replay uses the pair and orientation tested here. */
static DkShader copy_shaders[3];
static bool copy_flip_y;

static bool copy_probe_shaders(DkMemBlock code, DkShader shaders[3])
{
    const uint8_t *mod[] = {upscale_vsh_dksh, benchconst_fsh_dksh, depthcopy_fsh_dksh};
    const size_t size[] = {upscale_vsh_dksh_size, benchconst_fsh_dksh_size,
                           depthcopy_fsh_dksh_size};
    for (unsigned i = 0; i < 3; i++) {
        O2nDkshHeader hdr;
        if (size[i] < sizeof(hdr)) {
            return false;
        }
        memcpy(&hdr, mod[i], sizeof(hdr));
        uint32_t off = i * 16384;
        if (hdr.magic != O2N_DKSH_MAGIC || !hdr.code_size ||
            (uint64_t)hdr.control_size + hdr.code_size > size[i] ||
            hdr.code_size > 16384 - DK_SHADER_CODE_UNUSABLE_SIZE) {
            return false;
        }
        memcpy((uint8_t *)dkMemBlockGetCpuAddr(code) + off, mod[i] + hdr.control_size,
               hdr.code_size);
        DkShaderMaker sm;
        dkShaderMakerDefaults(&sm, code, off);
        sm.control = mod[i];
        dkShaderInitialize(&shaders[i], &sm);
        if (!dkShaderIsValid(&shaders[i])) {
            return false;
        }
    }
    return true;
}

static void copy_triangle(DkCmdBuf cb, const DkImageRect *dr, bool copy)
{
    DkRasterizerState rast;
    dkRasterizerStateDefaults(&rast);
    rast.cullMode = DkFace_None;
    rast.depthClampEnable = false;
    dkCmdBufBindRasterizerState(cb, &rast);
    DkColorWriteState no_color = {0};
    dkCmdBufBindColorWriteState(cb, &no_color);
    dkCmdBufBindVtxAttribState(cb, NULL, 0);
    dkCmdBufBindVtxBufferState(cb, NULL, 0);
    DkDepthStencilState ds;
    dkDepthStencilStateDefaults(&ds);
    ds.depthTestEnable = ds.depthWriteEnable = true;
    ds.depthCompareOp = copy ? DkCompareOp_Always : DkCompareOp_Less;
    dkCmdBufBindDepthStencilState(cb, &ds);
    /* Constant viewport depth works with both clip-space conventions. */
    DkViewport vp = {dr->x, dr->y, dr->width, dr->height,
                     copy ? 0.0f : 0.5f, copy ? 1.0f : 0.5f};
    DkScissor sc = {dr->x, dr->y, dr->width, dr->height};
    DkViewportSwizzle sw = {DkSwizzle_PositiveX,
                            copy && copy_flip_y ? DkSwizzle_NegativeY : DkSwizzle_PositiveY,
                            DkSwizzle_PositiveZ, DkSwizzle_PositiveW};
    dkCmdBufSetViewportSwizzles(cb, 0, &sw, 1);
    dkCmdBufSetViewports(cb, 0, &vp, 1);
    dkCmdBufSetScissors(cb, 0, &sc, 1);
    dkCmdBufBindShaders(cb, DkStageFlag_GraphicsMask,
                       (const DkShader *[]){&copy_shaders[0], &copy_shaders[copy ? 2 : 1]}, 2);
    dkCmdBufDraw(cb, DkPrimitive_Triangles, 3, 1, 0, 0);
}

/* PushData records the descriptors in command order. The full barrier
   after each draw protects this queue's next reuse of the same 64 bytes. */
void nvn_depth_copy_draw(DkCmdBuf cb, DkGpuAddr scratch, const DkImage *src,
                         const DkImage *dst, const DkImageRect *dr)
{
    DkImageView sv, dv;
    dkImageViewDefaults(&sv, src);
    dkImageViewDefaults(&dv, dst);
    /* tic_generate.cpp selects R for native ZF32 with the default depth source. */
    struct {
        DkImageDescriptor image;
        DkSamplerDescriptor sampler;
    } descriptors;
    _Static_assert(sizeof(descriptors) == 64, "depth descriptor slice");
    dkImageDescriptorInitialize(&descriptors.image, &sv, false, false);
    DkSampler smp;
    dkSamplerDefaults(&smp);
    smp.minFilter = smp.magFilter = DkFilter_Nearest;
    smp.mipFilter = DkMipFilter_None;
    smp.wrapMode[0] = smp.wrapMode[1] = smp.wrapMode[2] = DkWrapMode_ClampToEdge;
    smp.compareEnable = false;
    dkSamplerDescriptorInitialize(&descriptors.sampler, &smp);
    dkCmdBufPushData(cb, scratch, &descriptors, sizeof(descriptors));
    dkCmdBufBarrier(cb, DkBarrier_Full, DkInvalidateFlags_Descriptors | DkInvalidateFlags_Image);
    dkCmdBufBindImageDescriptorSet(cb, scratch, 1);
    dkCmdBufBindSamplerDescriptorSet(cb, scratch + sizeof(descriptors.image), 1);
    dkCmdBufBindTexture(cb, DkStage_Fragment, 0, dkMakeTextureHandle(0, 0));
    dkCmdBufBindRenderTargets(cb, NULL, 0, &dv);
    DkColorState color;
    dkColorStateDefaults(&color);
    dkCmdBufBindColorState(cb, &color);
    DkMultisampleState ms;
    dkMultisampleStateDefaults(&ms);
    dkCmdBufBindMultisampleState(cb, &ms);
    dkCmdBufSetSampleMask(cb, 0xffff);
    copy_triangle(cb, dr, true);
    dkCmdBufBarrier(cb, DkBarrier_Full, DkInvalidateFlags_Image | DkInvalidateFlags_Zcull);
}

static bool copy_probe_submit(DkQueue queue, DkCmdBuf cb, uint32_t errors)
{
    dkCmdBufBarrier(cb, DkBarrier_Full, DkInvalidateFlags_L2Cache);
    dkQueueSubmitCommands(queue, dkCmdBufFinishList(cb));
    dkQueueWaitIdle(queue);
    return !dkQueueIsInErrorState(queue) && errors == o2n_nvn_dk_errors();
}

static bool probe_error(uint32_t format, const char *step)
{
    O2N_ERR("NVN self-test: %s fmt=0x%x failed at %s",
            format == NVN_FORMAT_DEPTH32F ? "3D depth copy" : "2D SrcCopy", format, step);
    return false;
}

bool o2n_nvn_copy_probe(DkDevice dev, DkQueue queue, DkCmdBuf cb, DkMemBlock image,
                        DkMemBlock data, DkMemBlock code, uint32_t format,
                        const char *volatile *stage)
{
    uint32_t errors = o2n_nvn_dk_errors();
    bool depth = format == NVN_FORMAT_DEPTH32F;
    if (depth) {
        copy_flip_y = false;
    }
    if (!o2n_nvn_copy_format(format)) {
        return probe_error(format, "format");
    }
    *stage = "shader initialization";
    if (depth && (!code || !copy_probe_shaders(code, copy_shaders) || errors != o2n_nvn_dk_errors())) {
        return probe_error(format, code ? "shader initialization" : "code allocation");
    }
    *stage = "2D render layout";
    DkImageLayoutMaker lm;
    dkImageLayoutMakerDefaults(&lm, dev);
    lm.type = DkImageType_2D;
    lm.format = o2n_nvn_format(format)->image;
    lm.flags = DkImageFlags_Usage2DEngine | DkImageFlags_UsageRender;
    lm.dimensions[0] = PROBE_W;
    lm.dimensions[1] = PROBE_H;
    DkImageLayout layout;
    dkImageLayoutInitialize(&layout, &lm);
    uint32_t bw, bh, bpp = o2n_dk_format_block(lm.format, &bw, &bh);
    uint32_t bytes = PROBE_W * PROBE_H * bpp;
    if (errors != o2n_nvn_dk_errors() || !dkImageLayoutGetSize(&layout) ||
        dkImageLayoutGetSize(&layout) > 65536 || dkImageLayoutGetAlignment(&layout) > 65536) {
        return probe_error(format, "2D render layout");
    }
    bool rgba16f = format == NVN_FORMAT_RGBA16F;
    if (!bpp || bw != 1 || bh != 1 ||
        (rgba16f ? bpp != 8 || lm.format != DkImageFormat_RGBA16_Float : bpp > 4) ||
        (format == NVN_FORMAT_R16F && lm.format != DkImageFormat_R16_Float) ||
        (depth && lm.format != DkImageFormat_ZF32)) {
        return probe_error(format, "format mapping");
    }
    if (dkMemBlockGetSize(image) < 131072 || dkMemBlockGetSize(data) < PROBE_CMD + 2 * bytes + 128) {
        return probe_error(format, "storage size");
    }
    DkImage img[2];
    DkImageView view[2];
    *stage = "destination mapping";
    dkImageInitialize(&img[1], &layout, image, 65536);
    dkImageViewDefaults(&view[1], &img[1]);
    if (errors != o2n_nvn_dk_errors() || !dkImageGetGpuAddr(&img[1]) ||
        dkImageGetGpuAddr(&img[1]) == DK_GPU_ADDR_INVALID) {
        return probe_error(format, "destination mapping");
    }
    uint8_t *src = (uint8_t *)dkMemBlockGetCpuAddr(data) + PROBE_CMD;
    uint8_t *dst = src + bytes;
    DkCopyBuf upload = {dkMemBlockGetGpuAddr(data) + PROBE_CMD, 0, 0};
    DkCopyBuf readback = {upload.addr + bytes, 0, 0};
    /* The same CE release/acquire as replay. Keep the semaphore and
       its scratch word outside the command and staging ranges. */
    DkGpuAddr sem = readback.addr + bytes;
    uint32_t seq = 0;
    memset(dst + bytes, 0, 16);
    DkImageRect area = {0, 0, 0, PROBE_W, PROBE_H, 1};
    if (depth) {
        for (unsigned i = 0; i < PROBE_W * PROBE_H; i++) {
            /* Include low mantissa bits that an 8/16-bit round trip loses. */
            ((float *)src)[i] = (float)((i * 7919u) & 0xffffffu) / 16777216.0f;
        }
        ((float *)src)[1] = 1.0f;
        ((float *)src)[2] = 0.5f;
    } else if (format == NVN_FORMAT_R16F) {
        /* Include NaNs, subnormals and signed zero. Any canonicalization
           must fail the raw copy test. */
        for (unsigned i = 0; i < PROBE_W * PROBE_H; i++) {
            ((uint16_t *)src)[i] = (uint16_t)(i * 7919u);
        }
        ((uint16_t *)src)[1] = 0x8000;
    } else if (rgba16f) {
        static const uint16_t special[] = {
            0x0000, 0x8000, 0x0001, 0x03ff, 0x3c00, 0xbc00,
            0x3555, 0xc123, 0x7c00, 0xfc00, 0x7e01, 0xfe55,
        };
        uint16_t *half = (uint16_t *)src;
        for (unsigned i = 0; i < PROBE_W * PROBE_H; i++) {
            for (unsigned c = 0; c < 4; c++) {
                half[4 * i + c] = (uint16_t)(i * (7919u + 2 * c) + c * 16381u);
            }
        }
        memcpy(half, special, sizeof(special));
    } else {
        /* Every channel covers all bytes (including 40/80/c0), with
           different rows across GOBs. */
        for (unsigned i = 0; i < PROBE_W * PROBE_H; i++) {
            for (unsigned c = 0; c < bpp; c++) {
                src[i * bpp + c] = (uint8_t)(i * (2 * c + 1) + 37 * c + 17 * (i >> 8));
            }
        }
    }
    /* Exercise two exactly representable nearest steps, including 3/4.
       Use real smaller layouts, not a crop with the full-size tile height.
       Each pass starts with an independent upload and a poisoned output. */
    static const unsigned widths[] = {PROBE_W, PROBE_W / 2, PROBE_W * 3 / 4};
    for (unsigned pass = 0; pass < (depth ? 3u : 1u); pass++) {
        DkImageRect sr = area;
        sr.width = lm.dimensions[0] = widths[pass];
        sr.height = lm.dimensions[1] = widths[pass] * PROBE_H / PROBE_W;
        *stage = "source layout";
        dkImageLayoutInitialize(&layout, &lm);
        if (errors != o2n_nvn_dk_errors() || !dkImageLayoutGetSize(&layout) ||
            dkImageLayoutGetSize(&layout) > 65536 || dkImageLayoutGetAlignment(&layout) > 65536) {
            return probe_error(format, "source layout");
        }
        *stage = "source mapping";
        dkImageInitialize(&img[0], &layout, image, 0);
        dkImageViewDefaults(&view[0], &img[0]);
        if (errors != o2n_nvn_dk_errors() || !dkImageGetGpuAddr(&img[0]) ||
            dkImageGetGpuAddr(&img[0]) == DK_GPU_ADDR_INVALID) {
            return probe_error(format, "source mapping");
        }
        for (unsigned i = 0; i < bytes; i++) {
            dst[i] = ~src[i];
        }
        *stage = "CE upload";
        dkCmdBufClear(cb);
        dkCmdBufAddMemory(cb, data, 0, PROBE_CMD);
        __asm__ volatile("dsb st" ::: "memory");
        o2n_dkCmdBufEngineSync(cb, sem, ++seq, true);
        dkCmdBufCopyBufferToImage(cb, &upload, &view[0], &sr, 0);
        dkCmdBufCopyBufferToImage(cb, &readback, &view[1], &area, 0);
        o2n_dkCmdBufEngineSync(cb, sem, ++seq, false);
        if (!copy_probe_submit(queue, cb, errors)) {
            return probe_error(format, "CE upload");
        }
        /* A control draw isolates shader, viewport and depth state failures
           from Zcull coherence after a successful raw copy. */
        enum { RAW, CONTROL, LESS };
        for (unsigned test = RAW; test <= (depth ? LESS : RAW); test++) {
            const char *step = test == RAW ? "raw" : test == CONTROL ? "control" : "Zcull/Less";
retry_orientation:
            *stage = step;
            dkCmdBufClear(cb);
            dkCmdBufAddMemory(cb, data, 0, PROBE_CMD);
            if (depth) {
                dkCmdBufTiledCacheOp(cb, DkTiledCacheOp_Disable);
            }
            if (test != RAW) {
                /* Prime Zcull to reject all fragments. No CE between clear,
                   the graphics copy and the depth-tested draw. */
                dkCmdBufBindRenderTargets(cb, NULL, 0, &view[1]);
                dkCmdBufClearDepthStencil(cb, true, test == CONTROL ? 1.0f : 0.0f, 0, 0);
            }
            dkCmdBufBarrier(cb, DkBarrier_Full, DkInvalidateFlags_Image);
            if (depth && test != CONTROL) {
                nvn_depth_copy_draw(cb, sem + 64, &img[0], &img[1], &area);
            } else if (!depth) {
                nvn_copy_blit(cb, format, &img[0], &img[1], &sr, &area);
                dkCmdBufBarrier(cb, DkBarrier_Full,
                                DkInvalidateFlags_Image | DkInvalidateFlags_Zcull);
            }
            if (test != RAW) {
                copy_triangle(cb, &area, false);
            }
            if (!copy_probe_submit(queue, cb, errors)) {
                O2N_ERR("NVN self-test: %s fmt=0x%x %ux%u %s submit failed",
                        depth ? "3D depth copy" : "2D SrcCopy", format, sr.width, sr.height, step);
                return false;
            }
            *stage = "CE readback";
            memset(dst, 0xff, bytes);
            dkCmdBufClear(cb);
            dkCmdBufAddMemory(cb, data, 0, PROBE_CMD);
            __asm__ volatile("dsb st" ::: "memory");
            o2n_dkCmdBufEngineSync(cb, sem, ++seq, true);
            dkCmdBufCopyImageToBuffer(cb, &view[1], &area, &readback, 0);
            o2n_dkCmdBufEngineSync(cb, sem, ++seq, false);
            if (!copy_probe_submit(queue, cb, errors)) {
                O2N_ERR("NVN self-test: %s fmt=0x%x %ux%u %s CE readback failed",
                        depth ? "3D depth copy" : "2D SrcCopy", format, sr.width, sr.height, step);
                return false;
            }
            if (rgba16f) {
                if (memcmp(src, dst, bytes)) {
                    return probe_error(format, "bit-exact readback");
                }
                return true;
            }
            for (unsigned i = 0; i < PROBE_W * PROBE_H; i++) {
                unsigned x = (2 * (i % PROBE_W) + 1) * sr.width / (2 * PROBE_W);
                unsigned y = (2 * (i / PROBE_W) + 1) * sr.height / (2 * PROBE_H);
                uint32_t expected = 0, actual = 0;
                memcpy(&expected, src + (y * sr.width + x) * bpp, bpp);
                memcpy(&actual, dst + i * bpp, bpp);
                /* All test depths are nonnegative finite IEEE floats. */
                if (test == CONTROL || (test == LESS && expected > 0x3f000000u)) {
                    expected = 0x3f000000u;
                }
                if (actual != expected) {
                    /* Retry only a mirrored first row. The selected orientation
                       must pass every pixel at every size on this device. */
                    if (depth && !pass && test == RAW && !i && !copy_flip_y &&
                        !memcmp(&actual, src + (PROBE_H - 1) * PROBE_W * bpp, bpp)) {
                        copy_flip_y = true;
                        goto retry_orientation;
                    }
                    O2N_ERR("NVN self-test: %s fmt=0x%x %ux%u -> %ux%u %s at %u,%u "
                            "expected=%08x got=%08x", depth ? "3D depth copy" : "2D SrcCopy",
                            format, sr.width, sr.height,
                            PROBE_W, PROBE_H, step,
                            i % PROBE_W, i / PROBE_W, expected, actual);
                    return false;
                }
            }
        }
    }
    return true;
}

#define POOL_SIZE (1u << 20)
#define CMD_OFF (512u << 10)
#define CMD_SIZE (64u << 10)
#define CTL_SIZE 4096u
#define TEX_W 64
#define TEX_H 64
#define TEXEL_OFF (256u << 10)
#define TEXEL_W 16
/* The finalized-before-submit test: its render target and command memory. */
#define FINI_TEX_OFF (64u << 10)
#define FINI_CMD_OFF (CMD_OFF + CMD_SIZE)
#define FINI_CMD_SIZE (16u << 10)
/* Up to 32 compute tests with their file reads and writes. */
#define CSTEST_RPC_MS 120000u
/* The virtual pool test (vpool_test): two pages of physical memory, a
   readback area and command memory in the self-test's pool. */
#define VP_PAGE 0x10000u
#define VP_SIZE (2 * VP_PAGE)
#define VP_RB_OFF (768u << 10)
#define VP_RB_SIZE 0x2000u
#define VP_CMD_OFF (832u << 10)
#define VP_CMD_SIZE 0x4000u
#define VP_TEX_W 16
/* Reference textures in the self-test's own pool (the texel test's area,
   done by then; depth textures need 64 KiB alignment): colour, depth. */
#define VP_REF_OFF TEXEL_OFF
#define VP_REF_BYTES (VP_TEX_W * VP_TEX_W * 4)

typedef struct {
    _Alignas(16) uint8_t b[256];
} Blob; /* storage for an NVN object (sizes are within these bounds) */

#define FN(name, ret, ...)                                                                         \
    ret (*name)(__VA_ARGS__) = (ret(*)(__VA_ARGS__))o2n_nvn_lookup(#name);                         \
    if (!name) {                                                                                   \
        O2N_ERR("NVN self-test: %s missing", #name);                                               \
        return false;                                                                              \
    }

typedef struct {
    void *queue, *sync, *pool, *cmd;
    uint8_t *mem;
    uint32_t recordings;
    void (*add_cmd)(void *, const void *, int64_t, size_t);
    void (*begin)(void *);
    uint64_t (*end)(void *);
    void (*submit)(void *, int, const uint64_t *);
    void (*fence)(void *, void *, int, int);
    void (*flush)(void *);
    int (*wait)(const void *, uint64_t);
    void (*invalidate)(void *, int64_t, size_t);
} VpRec;

static void vp_begin(VpRec *r)
{
    memset(r->mem + VP_RB_OFF, 0, VP_RB_SIZE);
    armDCacheFlush(r->mem + VP_RB_OFF, VP_RB_SIZE);
    r->add_cmd(r->cmd, r->pool, VP_CMD_OFF + r->recordings * VP_CMD_SIZE, VP_CMD_SIZE);
    r->recordings++;
    r->begin(r->cmd);
}

/* Whether the n bytes at readback offsets a and b match (after vp_run);
   *got: the first word of a that does not. */
static bool vp_same(const VpRec *r, uint32_t a, uint32_t b, uint32_t n, uint32_t *got)
{
    const uint32_t *pa = (const uint32_t *)(r->mem + VP_RB_OFF + a);
    const uint32_t *pb = (const uint32_t *)(r->mem + VP_RB_OFF + b);
    for (uint32_t i = 0; i < n / 4; i++) {
        if (pa[i] != pb[i]) {
            *got = pa[i];
            return false;
        }
    }
    return true;
}

/* Ends the recording, runs it, and checks that word i of the n bytes of the
   readback area from off, masked with mask, is w + i * step. */
static bool vp_run(VpRec *r, uint32_t off, uint32_t n, uint32_t w, uint32_t step, uint32_t mask,
                   uint32_t *got)
{
    uint64_t h = r->end(r->cmd);
    if (!h) {
        return false;
    }
    r->submit(r->queue, 1, &h);
    r->fence(r->queue, r->sync, 0, 1);
    r->flush(r->queue);
    int wr = r->wait(r->sync, 2000000000ull);
    r->invalidate(r->pool, VP_RB_OFF, VP_RB_SIZE);
    const uint32_t *p = (const uint32_t *)(r->mem + VP_RB_OFF + off);
    *got = p[0];
    if (wr != NVN_SYNC_ALREADY_SIGNALED && wr != NVN_SYNC_CONDITION_SATISFIED) {
        return false;
    }
    for (uint32_t i = 0; i < n / 4; i++) {
        if ((p[i] & mask) != w + i * step) {
            *got = p[i];
            return false;
        }
    }
    return true;
}

/* Virtual memory pools (nvn_vpool.c) the way a game uses them: a physical
   pool, a virtual pool, its second page of physical memory mapped at its
   start and read by a GPU copy, then unmapped and the first page mapped at
   its second page, and a block-linear texture made in the virtual pool on
   that page and copied out, with the pools' flags the game's (no CPU access,
   compressible) and every word of a page its own (page tag | word index, so a
   page kind that moves data shows: generic pages move a linear page's words).
   Buffer reads must give the words in order, the texture what the same
   texture over the same words in the self-test's own pool gives. The verdict
   decides whether games' virtual pools get GPU page mappings (g_nvn_vp_mode).
   Then a depth texture on the same page, which gets the pool's depth range
   and the depth kind there, against the same depth texture in the self-test's
   pool: *rk_ok decides whether depth textures get their kind
   (g_nvn_vp_rekind). Last the colour texture is copied out again, which must
   still read the same (*alias_ok: colour pages keep their kind). */
static bool vpool_test(void *dev, void *queue, void *sync, void *pool, uint8_t *mem,
                       const char **step, uint32_t *got, bool *rk_ok, const char **rk_step,
                       uint32_t *rk_got, bool *alias_ok, bool *dsame, uint32_t *dgot)
{
    FN(nvnMemoryPoolBuilderSetDefaults, void, void *);
    FN(nvnMemoryPoolBuilderSetDevice, void, void *, void *);
    FN(nvnMemoryPoolBuilderSetFlags, void, void *, int);
    FN(nvnMemoryPoolBuilderSetStorage, void, void *, void *, size_t);
    FN(nvnMemoryPoolInitialize, bool, void *, const void *);
    FN(nvnMemoryPoolFinalize, void, void *);
    FN(nvnMemoryPoolGetBufferAddress, uint64_t, const void *);
    FN(nvnMemoryPoolMapVirtual, bool, void *, int, const void *);
    FN(nvnMemoryPoolInvalidateMappedRange, void, void *, int64_t, size_t);
    FN(nvnQueueSubmitCommands, void, void *, int, const uint64_t *);
    FN(nvnQueueFenceSync, void, void *, void *, int, int);
    FN(nvnQueueFlush, void, void *);
    FN(nvnSyncWait, int, const void *, uint64_t);
    FN(nvnCommandBufferInitialize, bool, void *, void *);
    FN(nvnCommandBufferFinalize, void, void *);
    FN(nvnCommandBufferAddCommandMemory, void, void *, const void *, int64_t, size_t);
    FN(nvnCommandBufferAddControlMemory, void, void *, void *, size_t);
    FN(nvnCommandBufferBeginRecording, void, void *);
    FN(nvnCommandBufferEndRecording, uint64_t, void *);
    FN(nvnCommandBufferCopyBufferToBuffer, void, void *, uint64_t, uint64_t, size_t, int);
    FN(nvnCommandBufferCopyTextureToBuffer, void, void *, const void *, const void *,
       const NvnCopyRegion *, uint64_t, int);
    FN(nvnTextureBuilderSetDefaults, void, void *);
    FN(nvnTextureBuilderSetDevice, void, void *, void *);
    FN(nvnTextureBuilderSetFormat, void, void *, int);
    FN(nvnTextureBuilderSetSize2D, void, void *, int, int);
    FN(nvnTextureBuilderSetStorage, void, void *, const void *, int64_t);
    FN(nvnTextureBuilderGetStorageSize, size_t, const void *);
    FN(nvnTextureBuilderGetStorageClass, int, const void *);
    FN(nvnTextureInitialize, bool, void *, const void *);
    FN(nvnTextureFinalize, void, void *);

    static Blob ppool, ppoolb, vpool, vpoolb, vcmd, vtex, vtexb, vdep, vref, vrefd;
    bool ok = false, have_p = false, have_v = false, have_c = false, have_t = false,
         have_d = false, have_r = false, have_rd = false;
    *rk_ok = false;
    *rk_step = "not reached";
    *rk_got = 0;
    *alias_ok = false;
    *dsame = false;
    *dgot = 0;
    uint8_t *pm = memalign(VP_PAGE, VP_SIZE);
    void *vctl = malloc(CTL_SIZE);
    *step = "memory";
    if (!pm || !vctl) {
        goto out;
    }
    for (uint32_t i = 0; i < VP_SIZE / 4; i++) {
        ((uint32_t *)pm)[i] = (i < VP_PAGE / 4 ? 0x11000000u : 0x22000000u) | (i % (VP_PAGE / 4));
    }
    armDCacheFlush(pm, VP_SIZE);
    /* The reference textures' storage holds the same words as the page the
       virtual pool's textures lie on. */
    memcpy(mem + VP_REF_OFF, pm, VP_PAGE);
    memcpy(mem + VP_REF_OFF + VP_PAGE, pm, VP_PAGE);
    armDCacheFlush(mem + VP_REF_OFF, 2 * VP_PAGE);

    *step = "physical pool";
    nvnMemoryPoolBuilderSetDefaults(&ppoolb);
    nvnMemoryPoolBuilderSetDevice(&ppoolb, dev);
    nvnMemoryPoolBuilderSetFlags(&ppoolb, NVN_POOL_PHYSICAL | NVN_POOL_CPU_NO_ACCESS |
                                              NVN_POOL_GPU_NO_ACCESS | NVN_POOL_COMPRESSIBLE);
    nvnMemoryPoolBuilderSetStorage(&ppoolb, pm, VP_SIZE);
    if (!(have_p = nvnMemoryPoolInitialize(&ppool, &ppoolb))) {
        goto out;
    }
    *step = "virtual pool";
    nvnMemoryPoolBuilderSetDefaults(&vpoolb);
    nvnMemoryPoolBuilderSetDevice(&vpoolb, dev);
    nvnMemoryPoolBuilderSetFlags(&vpoolb, NVN_POOL_VIRTUAL | NVN_POOL_CPU_NO_ACCESS |
                                              NVN_POOL_GPU_CACHED | NVN_POOL_COMPRESSIBLE);
    nvnMemoryPoolBuilderSetStorage(&vpoolb, NULL, VP_SIZE);
    if (!(have_v = nvnMemoryPoolInitialize(&vpool, &vpoolb))) {
        goto out;
    }
    *step = "GPU range";
    uint64_t va = nvnMemoryPoolGetBufferAddress(&vpool);
    uint64_t rb = nvnMemoryPoolGetBufferAddress(pool);
    if (!va || !rb) {
        goto out;
    }
    rb += VP_RB_OFF;
    *step = "command buffer";
    if (!(have_c = nvnCommandBufferInitialize(&vcmd, dev))) {
        goto out;
    }
    nvnCommandBufferAddControlMemory(&vcmd, vctl, CTL_SIZE);
    VpRec r = {queue,
               sync,
               pool,
               &vcmd,
               mem,
               0,
               nvnCommandBufferAddCommandMemory,
               nvnCommandBufferBeginRecording,
               nvnCommandBufferEndRecording,
               nvnQueueSubmitCommands,
               nvnQueueFenceSync,
               nvnQueueFlush,
               nvnSyncWait,
               nvnMemoryPoolInvalidateMappedRange};

    /* Every request carries the class of what lies there (0x100: buffers and
       colour textures, as the Switch 2 driver answers); its page kind is
       generic memory. */
    const int32_t cls = (int32_t)O2N_NVN_CLASS_DEFAULT;
    *step = "map";
    const NvnMapRequest m1 = {(const NvnPool *)&ppool, VP_PAGE, 0, VP_PAGE, cls, 0};
    if (!nvnMemoryPoolMapVirtual(&vpool, 1, &m1)) {
        goto out;
    }
    *step = "GPU copy from the mapped page";
    vp_begin(&r);
    nvnCommandBufferCopyBufferToBuffer(&vcmd, va, rb, 256, 0);
    if (!vp_run(&r, 0, 256, 0x22000000u, 1, ~0u, got)) {
        goto out;
    }
    *step = "remap";
    const NvnMapRequest m2[2] = {{NULL, 0, 0, VP_PAGE, 0, 0},
                                 {(const NvnPool *)&ppool, 0, VP_PAGE, VP_PAGE, cls, 0}};
    if (!nvnMemoryPoolMapVirtual(&vpool, 2, m2)) {
        goto out;
    }
    *step = "GPU copy from the remapped page";
    vp_begin(&r);
    nvnCommandBufferCopyBufferToBuffer(&vcmd, va + VP_PAGE, rb, 256, 0);
    if (!vp_run(&r, 0, 256, 0x11000000u, 1, ~0u, got)) {
        goto out;
    }
    *step = "texture in the virtual pool";
    nvnTextureBuilderSetDefaults(&vtexb);
    nvnTextureBuilderSetDevice(&vtexb, dev);
    nvnTextureBuilderSetFormat(&vtexb, NVN_FORMAT_RGBA8);
    nvnTextureBuilderSetSize2D(&vtexb, VP_TEX_W, VP_TEX_W);
    nvnTextureBuilderSetStorage(&vtexb, &vpool, VP_PAGE);
    if (nvnTextureBuilderGetStorageSize(&vtexb) > VP_PAGE ||
        nvnTextureBuilderGetStorageClass(&vtexb) != cls ||
        !(have_t = nvnTextureInitialize(&vtex, &vtexb))) {
        goto out;
    }
    *step = "reference texture in the self-test's pool";
    nvnTextureBuilderSetStorage(&vtexb, pool, VP_REF_OFF);
    if (!(have_r = nvnTextureInitialize(&vref, &vtexb))) {
        goto out;
    }
    *step = "GPU copy from the texture";
    vp_begin(&r);
    const NvnCopyRegion rg = {0, 0, 0, VP_TEX_W, VP_TEX_W, 1};
    nvnCommandBufferCopyTextureToBuffer(&vcmd, &vtex, NULL, &rg, rb + 0x1000, 0);
    nvnCommandBufferCopyTextureToBuffer(&vcmd, &vref, NULL, &rg, rb + 0x1800, 0);
    if (!vp_run(&r, 0x1000, VP_REF_BYTES, 0x11000000u, 0, 0xff000000u, got)) {
        goto out;
    }
    *step = "texture reads as the same texture in a normal pool";
    if (!vp_same(&r, 0x1000, 0x1800, VP_REF_BYTES, got)) {
        goto out;
    }
    *step = "done";
    ok = true;

    /* A depth texture on the same page: it gets the pool's depth range with
       its kind there, and is read out next to the same depth texture in the
       self-test's pool (deko3d gives that one its kind the same way). The
       words differ from the colour texture's (the copy engine reads a depth
       page through its kind), so only the comparison says something; it is
       reported (*dsame), and the verdict is that the kind change and the
       copy work: depth on generic pages faults. */
    *rk_step = "depth texture";
    nvnTextureBuilderSetFormat(&vtexb, 0x35); /* DEPTH24_STENCIL8 */
    nvnTextureBuilderSetStorage(&vtexb, &vpool, VP_PAGE);
    if (nvnTextureBuilderGetStorageSize(&vtexb) > VP_PAGE ||
        nvnTextureBuilderGetStorageClass(&vtexb) != 0x105 ||
        !(have_d = nvnTextureInitialize(&vdep, &vtexb))) {
        goto out;
    }
    *rk_step = "reference depth texture in the self-test's pool";
    nvnTextureBuilderSetStorage(&vtexb, pool, VP_REF_OFF + VP_PAGE);
    if (!(have_rd = nvnTextureInitialize(&vrefd, &vtexb))) {
        goto out;
    }
    *rk_step = "GPU copy from the depth texture";
    vp_begin(&r);
    nvnCommandBufferCopyTextureToBuffer(&vcmd, &vdep, NULL, &rg, rb + 0x1000, 0);
    nvnCommandBufferCopyTextureToBuffer(&vcmd, &vrefd, NULL, &rg, rb + 0x1800, 0);
    if (!vp_run(&r, 0x1000, VP_REF_BYTES, 0, 0, 0, rk_got)) {
        goto out;
    }
    *dsame = vp_same(&r, 0x1000, 0x1800, VP_REF_BYTES, dgot);
    *rk_step = "done";
    *rk_ok = true;
    vp_begin(&r);
    nvnCommandBufferCopyTextureToBuffer(&vcmd, &vtex, NULL, &rg, rb + 0x1000, 0);
    nvnCommandBufferCopyTextureToBuffer(&vcmd, &vref, NULL, &rg, rb + 0x1800, 0);
    *alias_ok = vp_run(&r, 0x1000, VP_REF_BYTES, 0x11000000u, 0, 0xff000000u, rk_got) &&
                vp_same(&r, 0x1000, 0x1800, VP_REF_BYTES, rk_got);
out:
    if (have_rd) {
        nvnTextureFinalize(&vrefd);
    }
    if (have_r) {
        nvnTextureFinalize(&vref);
    }
    if (have_d) {
        nvnTextureFinalize(&vdep);
    }
    if (have_t) {
        nvnTextureFinalize(&vtex);
    }
    if (have_c) {
        nvnCommandBufferFinalize(&vcmd);
    }
    if (have_v) {
        nvnMemoryPoolFinalize(&vpool); /* unmaps what is still mapped */
    }
    if (have_p) {
        nvnMemoryPoolFinalize(&ppool);
    }
    free(vctl);
    free(pm);
    return ok;
}

/* Memory given back from GPU-only pools and virtual pool runs mapped at
   their first use (o2n/giveback.h, nvn_vpool.c), the way a game's pools
   meet them: 4 MiB the runtime maps itself in its side range (memory a game
   maps itself is covered the same way), all zero but two pages, as a
   physical pool the CPU may not touch: the zero pages are given back. A
   virtual pool maps all of it before anything points into it: the run
   waits. A texture at 3 MiB (on one of the two pages, which holds the words
   of the reference texture in the self-test's pool) maps its 2 MiB window
   only, and must read as that reference texture. A CPU read of a page still
   given back is mapped again by the exception entry. The pool's address
   maps the rest, and a GPU copy of the first page must give the words the
   CPU wrote there. The verdict (g_nvn_gb_test) decides whether games' pools
   give memory back. */
#define GBT_SIZE (4u << 20)
#define GBT_TEX (3u << 20)
#define GBT_WIN (2u << 20)
static bool gb_test(void *dev, void *queue, void *sync, void *pool, uint8_t *mem,
                    const char **step, uint32_t *got)
{
    FN(nvnMemoryPoolBuilderSetDefaults, void, void *);
    FN(nvnMemoryPoolBuilderSetDevice, void, void *, void *);
    FN(nvnMemoryPoolBuilderSetFlags, void, void *, int);
    FN(nvnMemoryPoolBuilderSetStorage, void, void *, void *, size_t);
    FN(nvnMemoryPoolInitialize, bool, void *, const void *);
    FN(nvnMemoryPoolFinalize, void, void *);
    FN(nvnMemoryPoolGetBufferAddress, uint64_t, const void *);
    FN(nvnMemoryPoolMapVirtual, bool, void *, int, const void *);
    FN(nvnMemoryPoolInvalidateMappedRange, void, void *, int64_t, size_t);
    FN(nvnQueueSubmitCommands, void, void *, int, const uint64_t *);
    FN(nvnQueueFenceSync, void, void *, void *, int, int);
    FN(nvnQueueFlush, void, void *);
    FN(nvnSyncWait, int, const void *, uint64_t);
    FN(nvnCommandBufferInitialize, bool, void *, void *);
    FN(nvnCommandBufferFinalize, void, void *);
    FN(nvnCommandBufferAddCommandMemory, void, void *, const void *, int64_t, size_t);
    FN(nvnCommandBufferAddControlMemory, void, void *, void *, size_t);
    FN(nvnCommandBufferBeginRecording, void, void *);
    FN(nvnCommandBufferEndRecording, uint64_t, void *);
    FN(nvnCommandBufferCopyBufferToBuffer, void, void *, uint64_t, uint64_t, size_t, int);
    FN(nvnCommandBufferCopyTextureToBuffer, void, void *, const void *, const void *,
       const NvnCopyRegion *, uint64_t, int);
    FN(nvnTextureBuilderSetDefaults, void, void *);
    FN(nvnTextureBuilderSetDevice, void, void *, void *);
    FN(nvnTextureBuilderSetFormat, void, void *, int);
    FN(nvnTextureBuilderSetSize2D, void, void *, int, int);
    FN(nvnTextureBuilderSetStorage, void, void *, const void *, int64_t);
    FN(nvnTextureInitialize, bool, void *, const void *);
    FN(nvnTextureFinalize, void, void *);

    static Blob ppool, ppoolb, vpool, vpoolb, cmd, tex, texb, ref;
    bool ok = false, have_p = false, have_v = false, have_c = false, have_t = false,
         have_r = false, mapped = false;
    uint64_t a = g_o2n_gate.lazy_side ? g_o2n_gate.lazy_side + O2N_SIDE_SIZE - GBT_SIZE : 0;
    void *ctl = malloc(CTL_SIZE);
    *got = 0;
    *step = "the runtime's side range (none without lazy memory: not tested, so off)";
    if (!ctl || !a) {
        goto out;
    }
    *step = "map and track the physical probe";
    *got = o2n_gate_gb_probe(a, GBT_SIZE, true);
    if (*got) {
        goto out;
    }
    mapped = true;
    uint32_t *w0 = (uint32_t *)(uintptr_t)a, *wt = (uint32_t *)(uintptr_t)(a + GBT_TEX);
    for (uint32_t i = 0; i < VP_PAGE / 4; i++) {
        w0[i] = 0x33000000u | i;
        wt[i] = 0x11000000u | i; /* the reference texture's words */
    }
    armDCacheFlush(w0, VP_PAGE);
    armDCacheFlush(wt, VP_PAGE);

    *step = "physical pool";
    nvnMemoryPoolBuilderSetDefaults(&ppoolb);
    nvnMemoryPoolBuilderSetDevice(&ppoolb, dev);
    nvnMemoryPoolBuilderSetFlags(&ppoolb, NVN_POOL_PHYSICAL | NVN_POOL_CPU_NO_ACCESS |
                                              NVN_POOL_GPU_NO_ACCESS | NVN_POOL_COMPRESSIBLE);
    nvnMemoryPoolBuilderSetStorage(&ppoolb, (void *)(uintptr_t)a, GBT_SIZE);
    if (!(have_p = nvnMemoryPoolInitialize(&ppool, &ppoolb))) {
        goto out;
    }
    NvnPoolHost *ph = &g_nvn.pools[((const NvnPool *)&ppool)->slot - 1];
    const uint64_t given = GBT_SIZE - 2 * VP_PAGE;
    *step = "zero pages given back";
    *got = (uint32_t)(__atomic_load_n(&ph->gb_bytes, __ATOMIC_ACQUIRE) >> 10);
    if (__atomic_load_n(&ph->gb_bytes, __ATOMIC_ACQUIRE) != given ||
        !o2n_gb_is_out(&g_o2n_gb, a + VP_PAGE) || o2n_gb_is_out(&g_o2n_gb, a) ||
        o2n_gb_is_out(&g_o2n_gb, a + GBT_TEX)) {
        goto out;
    }
    *step = "virtual pool";
    nvnMemoryPoolBuilderSetDefaults(&vpoolb);
    nvnMemoryPoolBuilderSetDevice(&vpoolb, dev);
    nvnMemoryPoolBuilderSetFlags(&vpoolb, NVN_POOL_VIRTUAL | NVN_POOL_CPU_NO_ACCESS |
                                              NVN_POOL_GPU_CACHED | NVN_POOL_COMPRESSIBLE);
    nvnMemoryPoolBuilderSetStorage(&vpoolb, NULL, GBT_SIZE);
    if (!(have_v = nvnMemoryPoolInitialize(&vpool, &vpoolb))) {
        goto out;
    }
    NvnPoolHost *vh = &g_nvn.pools[((const NvnPool *)&vpool)->slot - 1];
    *step = "a map before first use waits";
    const NvnMapRequest m = {(const NvnPool *)&ppool, 0, 0, GBT_SIZE,
                             (int32_t)O2N_NVN_CLASS_DEFAULT, 0};
    if (!nvnMemoryPoolMapVirtual(&vpool, 1, &m)) {
        goto out;
    }
    *got = __atomic_load_n(&vh->vpend, __ATOMIC_ACQUIRE);
    if (*got != 1 || o2n_gb_out(&g_o2n_gb, a, GBT_SIZE) != given) {
        goto out;
    }
    *step = "a texture maps its window";
    nvnTextureBuilderSetDefaults(&texb);
    nvnTextureBuilderSetDevice(&texb, dev);
    nvnTextureBuilderSetFormat(&texb, NVN_FORMAT_RGBA8);
    nvnTextureBuilderSetSize2D(&texb, VP_TEX_W, VP_TEX_W);
    nvnTextureBuilderSetStorage(&texb, &vpool, GBT_TEX);
    if (!(have_t = nvnTextureInitialize(&tex, &texb))) {
        goto out;
    }
    *got = __atomic_load_n(&vh->vpend, __ATOMIC_ACQUIRE);
    if (*got != 1 || o2n_gb_out(&g_o2n_gb, a + GBT_WIN, GBT_WIN) != 0 ||
        o2n_gb_out(&g_o2n_gb, a, GBT_WIN) != GBT_WIN - VP_PAGE) {
        goto out;
    }
    *step = "reference texture in the self-test's pool";
    nvnTextureBuilderSetStorage(&texb, pool, VP_REF_OFF);
    if (!(have_r = nvnTextureInitialize(&ref, &texb))) {
        goto out;
    }
    *step = "command buffer";
    uint64_t rb = nvnMemoryPoolGetBufferAddress(pool);
    if (!rb || !(have_c = nvnCommandBufferInitialize(&cmd, dev))) {
        goto out;
    }
    rb += VP_RB_OFF;
    nvnCommandBufferAddControlMemory(&cmd, ctl, CTL_SIZE);
    VpRec r = {queue,
               sync,
               pool,
               &cmd,
               mem,
               0,
               nvnCommandBufferAddCommandMemory,
               nvnCommandBufferBeginRecording,
               nvnCommandBufferEndRecording,
               nvnQueueSubmitCommands,
               nvnQueueFenceSync,
               nvnQueueFlush,
               nvnSyncWait,
               nvnMemoryPoolInvalidateMappedRange};
    const NvnCopyRegion rg = {0, 0, 0, VP_TEX_W, VP_TEX_W, 1};
    *step = "GPU copy from the texture";
    vp_begin(&r);
    nvnCommandBufferCopyTextureToBuffer(&cmd, &tex, NULL, &rg, rb + 0x1000, 0);
    nvnCommandBufferCopyTextureToBuffer(&cmd, &ref, NULL, &rg, rb + 0x1800, 0);
    if (!vp_run(&r, 0x1000, VP_REF_BYTES, 0x11000000u, 0, 0xff000000u, got)) {
        goto out;
    }
    *step = "the texture reads as the same texture in a normal pool";
    if (!vp_same(&r, 0x1000, 0x1800, VP_REF_BYTES, got)) {
        goto out;
    }
    *step = "a CPU read of a page given back";
    uint64_t f0 = __atomic_load_n(&g_o2n_gb.faults, __ATOMIC_RELAXED);
    *got = *(volatile uint32_t *)(uintptr_t)(a + VP_PAGE + 0x40);
    if (*got != 0 || __atomic_load_n(&g_o2n_gb.faults, __ATOMIC_RELAXED) != f0 + 1 ||
        o2n_gb_is_out(&g_o2n_gb, a + VP_PAGE)) {
        goto out;
    }
    *step = "the pool's address maps the rest";
    uint64_t va = nvnMemoryPoolGetBufferAddress(&vpool);
    *got = __atomic_load_n(&vh->vpend, __ATOMIC_ACQUIRE);
    if (!va || *got != 0 || o2n_gb_out(&g_o2n_gb, a, GBT_SIZE) != 0) {
        goto out;
    }
    *step = "GPU copy from the first page";
    vp_begin(&r);
    nvnCommandBufferCopyBufferToBuffer(&cmd, va, rb, 256, 0);
    if (!vp_run(&r, 0, 256, 0x33000000u, 1, ~0u, got)) {
        goto out;
    }
    *step = "done";
    ok = true;
out:
    if (have_r) {
        nvnTextureFinalize(&ref);
    }
    if (have_t) {
        nvnTextureFinalize(&tex);
    }
    if (have_c) {
        nvnCommandBufferFinalize(&cmd);
    }
    if (have_v) {
        nvnMemoryPoolFinalize(&vpool);
    }
    if (have_p) {
        nvnMemoryPoolFinalize(&ppool); /* maps what is still given back */
    }
    if (mapped) {
        uint32_t rc = o2n_gate_gb_probe(a, GBT_SIZE, false);
        if (rc) {
            O2N_ERR("NVN self-test: giving the side range's 4 MiB back failed (0x%x)", rc);
            if (ok) {
                *step = "release the physical probe";
                *got = rc;
                ok = false;
            }
        }
    }
    free(ctl);
    return ok;
}

/* Image mappings of the runtime's own (nvn_vpool.c): a pool whose memory
   block is made without deko3d's image mappings, a colour and a depth
   texture in it over the same words as reference textures in the
   self-test's pool, all read back by GPU copies. The colour textures must
   read the same, the depth copy must work (its words are reported, as in
   the virtual pool test). The verdict (g_nvn_ximg_test) decides whether
   blocks without deko3d's image mappings get them. */
/* The GPU driver's memory at the steps of the test below (o2n_nv_status):
   what a plain block, a generic mapping and a depth mapping take from it. */
typedef struct {
    uint32_t n;
    char text[200];
} NvSteps;

static void nv_step(NvSteps *s, const char *name)
{
    uint32_t sz[4], err;
    size_t len = strlen(s->text);
    if (len >= sizeof(s->text) - 1) {
        return;
    }
    if (o2n_nv_status(sz, &err) != 0) {
        snprintf(s->text + len, sizeof(s->text) - len, "%s%s ?", s->n++ ? ", " : "", name);
        return;
    }
    snprintf(s->text + len, sizeof(s->text) - len, "%s%s %u/%u/%u/%u", s->n++ ? ", " : "", name,
             sz[0] >> 10, sz[1] >> 10, sz[2] >> 10, sz[3] >> 10);
}

static bool ximg_test(void *dev, void *queue, void *sync, void *pool, uint8_t *mem,
                      const char **step, uint32_t *got, bool *dsame, uint32_t *dgot)
{
    NvSteps nvs = {0, ""};
    nv_step(&nvs, "before");
    FN(nvnMemoryPoolBuilderSetDefaults, void, void *);
    FN(nvnMemoryPoolBuilderSetDevice, void, void *, void *);
    FN(nvnMemoryPoolBuilderSetFlags, void, void *, int);
    FN(nvnMemoryPoolBuilderSetStorage, void, void *, void *, size_t);
    FN(nvnMemoryPoolInitialize, bool, void *, const void *);
    FN(nvnMemoryPoolFinalize, void, void *);
    FN(nvnMemoryPoolGetBufferAddress, uint64_t, const void *);
    FN(nvnMemoryPoolMapVirtual, bool, void *, int, const void *);
    FN(nvnMemoryPoolInvalidateMappedRange, void, void *, int64_t, size_t);
    FN(nvnQueueSubmitCommands, void, void *, int, const uint64_t *);
    FN(nvnQueueFenceSync, void, void *, void *, int, int);
    FN(nvnQueueFlush, void, void *);
    FN(nvnSyncWait, int, const void *, uint64_t);
    FN(nvnCommandBufferInitialize, bool, void *, void *);
    FN(nvnCommandBufferFinalize, void, void *);
    FN(nvnCommandBufferAddCommandMemory, void, void *, const void *, int64_t, size_t);
    FN(nvnCommandBufferAddControlMemory, void, void *, void *, size_t);
    FN(nvnCommandBufferBeginRecording, void, void *);
    FN(nvnCommandBufferEndRecording, uint64_t, void *);
    FN(nvnCommandBufferCopyBufferToBuffer, void, void *, uint64_t, uint64_t, size_t, int);
    FN(nvnCommandBufferCopyTextureToBuffer, void, void *, const void *, const void *,
       const NvnCopyRegion *, uint64_t, int);
    FN(nvnTextureBuilderSetDefaults, void, void *);
    FN(nvnTextureBuilderSetDevice, void, void *, void *);
    FN(nvnTextureBuilderSetFormat, void, void *, int);
    FN(nvnTextureBuilderSetSize2D, void, void *, int, int);
    FN(nvnTextureBuilderSetStorage, void, void *, const void *, int64_t);
    FN(nvnTextureInitialize, bool, void *, const void *);
    FN(nvnTextureFinalize, void, void *);

    static Blob xpool, xpoolb, cmd, tex, texb, dep, ref, refd;
    bool ok = false, have_p = false, have_c = false, have_t = false, have_d = false,
         have_r = false, have_rd = false;
    uint8_t *xm = memalign(VP_PAGE, 2 * VP_PAGE);
    void *ctl = malloc(CTL_SIZE);
    *got = 0;
    *dsame = false;
    *dgot = 0;
    *step = "memory";
    if (!xm || !ctl) {
        goto out;
    }
    memcpy(xm, mem + VP_REF_OFF, 2 * VP_PAGE); /* the reference textures' words */
    armDCacheFlush(xm, 2 * VP_PAGE);
    *step = "pool";
    nvnMemoryPoolBuilderSetDefaults(&xpoolb);
    nvnMemoryPoolBuilderSetDevice(&xpoolb, dev);
    nvnMemoryPoolBuilderSetFlags(&xpoolb, NVN_POOL_CPU_CACHED | NVN_POOL_GPU_CACHED);
    nvnMemoryPoolBuilderSetStorage(&xpoolb, xm, 2 * VP_PAGE);
    if (!(have_p = nvnMemoryPoolInitialize(&xpool, &xpoolb))) {
        goto out;
    }
    NvnPoolHost *xh = &g_nvn.pools[((const NvnPool *)&xpool)->slot - 1];
    *step = "colour texture on a block without deko3d's image mappings";
    nvnTextureBuilderSetDefaults(&texb);
    nvnTextureBuilderSetDevice(&texb, dev);
    nvnTextureBuilderSetFormat(&texb, NVN_FORMAT_RGBA8);
    nvnTextureBuilderSetSize2D(&texb, VP_TEX_W, VP_TEX_W);
    nvnTextureBuilderSetStorage(&texb, &xpool, 0);
    __atomic_store_n(&g_nvn_force_noimage, 1, __ATOMIC_RELEASE);
    have_t = nvnTextureInitialize(&tex, &texb);
    __atomic_store_n(&g_nvn_force_noimage, 0, __ATOMIC_RELEASE);
    if (!have_t || !(xh->ximg || (xh->ranges && xh->ranges->ximg))) {
        goto out;
    }
    nv_step(&nvs, "plain block + generic mapping");
    *step = "reference texture in the self-test's pool";
    nvnTextureBuilderSetStorage(&texb, pool, VP_REF_OFF);
    if (!(have_r = nvnTextureInitialize(&ref, &texb))) {
        goto out;
    }
    *step = "command buffer";
    uint64_t rb = nvnMemoryPoolGetBufferAddress(pool);
    if (!rb || !(have_c = nvnCommandBufferInitialize(&cmd, dev))) {
        goto out;
    }
    rb += VP_RB_OFF;
    nvnCommandBufferAddControlMemory(&cmd, ctl, CTL_SIZE);
    VpRec r = {queue,
               sync,
               pool,
               &cmd,
               mem,
               0,
               nvnCommandBufferAddCommandMemory,
               nvnCommandBufferBeginRecording,
               nvnCommandBufferEndRecording,
               nvnQueueSubmitCommands,
               nvnQueueFenceSync,
               nvnQueueFlush,
               nvnSyncWait,
               nvnMemoryPoolInvalidateMappedRange};
    const NvnCopyRegion rg = {0, 0, 0, VP_TEX_W, VP_TEX_W, 1};
    *step = "GPU copy from the colour texture";
    vp_begin(&r);
    nvnCommandBufferCopyTextureToBuffer(&cmd, &tex, NULL, &rg, rb + 0x1000, 0);
    nvnCommandBufferCopyTextureToBuffer(&cmd, &ref, NULL, &rg, rb + 0x1800, 0);
    if (!vp_run(&r, 0x1000, VP_REF_BYTES, 0x11000000u, 0, 0xff000000u, got)) {
        goto out;
    }
    *step = "the colour texture reads as the same texture in a normal pool";
    if (!vp_same(&r, 0x1000, 0x1800, VP_REF_BYTES, got)) {
        goto out;
    }
    if (g_nvn_vp_rekind != 1) {
        *step = "done (no depth texture: depth kinds failed the virtual pool test)";
        ok = true;
        goto out;
    }
    *step = "depth texture";
    nvnTextureBuilderSetFormat(&texb, 0x35); /* DEPTH24_STENCIL8 */
    nvnTextureBuilderSetStorage(&texb, &xpool, VP_PAGE);
    if (!(have_d = nvnTextureInitialize(&dep, &texb))) {
        goto out;
    }
    nv_step(&nvs, "+ depth mapping");
    *step = "reference depth texture in the self-test's pool";
    nvnTextureBuilderSetStorage(&texb, pool, VP_REF_OFF + VP_PAGE);
    if (!(have_rd = nvnTextureInitialize(&refd, &texb))) {
        goto out;
    }
    *step = "GPU copy from the depth texture";
    vp_begin(&r);
    nvnCommandBufferCopyTextureToBuffer(&cmd, &dep, NULL, &rg, rb + 0x1000, 0);
    nvnCommandBufferCopyTextureToBuffer(&cmd, &refd, NULL, &rg, rb + 0x1800, 0);
    if (!vp_run(&r, 0x1000, VP_REF_BYTES, 0, 0, 0, got)) {
        goto out;
    }
    *dsame = vp_same(&r, 0x1000, 0x1800, VP_REF_BYTES, dgot);
    *step = "done";
    ok = true;
out:
    __atomic_store_n(&g_nvn_force_noimage, 0, __ATOMIC_RELEASE);
    if (have_rd) {
        nvnTextureFinalize(&refd);
    }
    if (have_d) {
        nvnTextureFinalize(&dep);
    }
    if (have_r) {
        nvnTextureFinalize(&ref);
    }
    if (have_t) {
        nvnTextureFinalize(&tex);
    }
    if (have_c) {
        nvnCommandBufferFinalize(&cmd);
    }
    if (have_p) {
        nvnMemoryPoolFinalize(&xpool);
    }
    free(ctl);
    free(xm);
    nv_step(&nvs, "after");
    O2N_INFO_LONG("NVN self-test: GPU driver memory (GetStatus, KiB) for image mappings of the "
             "runtime's own over 128 KiB: %s",
             nvs.text);
    return ok;
}

/* A depth texture that does not start on a 64 KiB page, in image mappings
   of the runtime's own (nvn_dk.c tex_init, g_nvn_ximg_offpage): in a pool
   of two pages, a colour texture at the start of the first page and one in
   the second, a Z24S8 texture from the middle of the first page on (its
   kind goes to both pages), and the same depth texture at the start of the
   second page as the reference. Both depth textures cleared by the GPU
   must read the same, and not zero; both colour textures must still read
   their words, as the same texture in the self-test's pool does. The
   verdict decides whether games' depth textures may lie so. */
#define OP_DEP_OFF 0x8000u
#define OP_LAST_OFF 0x1C000u
static bool ximg_offpage_test(void *dev, void *queue, void *sync, void *pool, uint8_t *mem,
                              const char **step, uint32_t *got)
{
    FN(nvnMemoryPoolBuilderSetDefaults, void, void *);
    FN(nvnMemoryPoolBuilderSetDevice, void, void *, void *);
    FN(nvnMemoryPoolBuilderSetFlags, void, void *, int);
    FN(nvnMemoryPoolBuilderSetStorage, void, void *, void *, size_t);
    FN(nvnMemoryPoolInitialize, bool, void *, const void *);
    FN(nvnMemoryPoolFinalize, void, void *);
    FN(nvnMemoryPoolGetBufferAddress, uint64_t, const void *);
    FN(nvnMemoryPoolInvalidateMappedRange, void, void *, int64_t, size_t);
    FN(nvnQueueSubmitCommands, void, void *, int, const uint64_t *);
    FN(nvnQueueFenceSync, void, void *, void *, int, int);
    FN(nvnQueueFlush, void, void *);
    FN(nvnSyncWait, int, const void *, uint64_t);
    FN(nvnCommandBufferInitialize, bool, void *, void *);
    FN(nvnCommandBufferFinalize, void, void *);
    FN(nvnCommandBufferAddCommandMemory, void, void *, const void *, int64_t, size_t);
    FN(nvnCommandBufferAddControlMemory, void, void *, void *, size_t);
    FN(nvnCommandBufferBeginRecording, void, void *);
    FN(nvnCommandBufferEndRecording, uint64_t, void *);
    FN(nvnCommandBufferSetRenderTargets, void, void *, int, const void *const *,
       const void *const *, const void *, const void *);
    FN(nvnCommandBufferClearDepthStencil, void, void *, float, int, int, int);
    FN(nvnCommandBufferCopyTextureToBuffer, void, void *, const void *, const void *,
       const NvnCopyRegion *, uint64_t, int);
    FN(nvnTextureBuilderSetDefaults, void, void *);
    FN(nvnTextureBuilderSetDevice, void, void *, void *);
    FN(nvnTextureBuilderSetFormat, void, void *, int);
    FN(nvnTextureBuilderSetSize2D, void, void *, int, int);
    FN(nvnTextureBuilderSetStorage, void, void *, const void *, int64_t);
    FN(nvnTextureInitialize, bool, void *, const void *);
    FN(nvnTextureFinalize, void, void *);

    static Blob opool, opoolb, cmd, texb, col0, col1, ref, dep, refd;
    bool ok = false, have_p = false, have_c = false, have_0 = false, have_1 = false,
         have_r = false, have_d = false, have_rd = false;
    uint8_t *om = memalign(VP_PAGE, VP_SIZE);
    void *ctl = malloc(CTL_SIZE);
    *got = 0;
    *step = "memory";
    if (!om || !ctl) {
        goto out;
    }
    memset(om, 0, VP_SIZE);
    memcpy(om, mem + VP_REF_OFF, VP_REF_BYTES); /* the colour reference's words, twice */
    memcpy(om + OP_LAST_OFF, mem + VP_REF_OFF, VP_REF_BYTES);
    armDCacheFlush(om, VP_SIZE);
    *step = "pool";
    nvnMemoryPoolBuilderSetDefaults(&opoolb);
    nvnMemoryPoolBuilderSetDevice(&opoolb, dev);
    nvnMemoryPoolBuilderSetFlags(&opoolb, NVN_POOL_CPU_CACHED | NVN_POOL_GPU_CACHED);
    nvnMemoryPoolBuilderSetStorage(&opoolb, om, VP_SIZE);
    if (!(have_p = nvnMemoryPoolInitialize(&opool, &opoolb))) {
        goto out;
    }
    *step = "colour textures";
    nvnTextureBuilderSetDefaults(&texb);
    nvnTextureBuilderSetDevice(&texb, dev);
    nvnTextureBuilderSetFormat(&texb, NVN_FORMAT_RGBA8);
    nvnTextureBuilderSetSize2D(&texb, VP_TEX_W, VP_TEX_W);
    nvnTextureBuilderSetStorage(&texb, &opool, 0);
    __atomic_store_n(&g_nvn_force_noimage, 1, __ATOMIC_RELEASE);
    have_0 = nvnTextureInitialize(&col0, &texb);
    nvnTextureBuilderSetStorage(&texb, &opool, OP_LAST_OFF);
    have_1 = have_0 && nvnTextureInitialize(&col1, &texb);
    __atomic_store_n(&g_nvn_force_noimage, 0, __ATOMIC_RELEASE);
    nvnTextureBuilderSetStorage(&texb, pool, VP_REF_OFF);
    if (!have_1 || !(have_r = nvnTextureInitialize(&ref, &texb))) {
        goto out;
    }
    *step = "depth textures";
    nvnTextureBuilderSetFormat(&texb, 0x35); /* DEPTH24_STENCIL8 */
    nvnTextureBuilderSetStorage(&texb, &opool, OP_DEP_OFF);
    if (!(have_d = nvnTextureInitialize(&dep, &texb))) {
        goto out;
    }
    nvnTextureBuilderSetStorage(&texb, &opool, VP_PAGE);
    if (!(have_rd = nvnTextureInitialize(&refd, &texb))) {
        goto out;
    }
    *step = "command buffer";
    uint64_t rb = nvnMemoryPoolGetBufferAddress(pool);
    if (!rb || !(have_c = nvnCommandBufferInitialize(&cmd, dev))) {
        goto out;
    }
    rb += VP_RB_OFF;
    nvnCommandBufferAddControlMemory(&cmd, ctl, CTL_SIZE);
    VpRec r = {queue,
               sync,
               pool,
               &cmd,
               mem,
               0,
               nvnCommandBufferAddCommandMemory,
               nvnCommandBufferBeginRecording,
               nvnCommandBufferEndRecording,
               nvnQueueSubmitCommands,
               nvnQueueFenceSync,
               nvnQueueFlush,
               nvnSyncWait,
               nvnMemoryPoolInvalidateMappedRange};
    /* The clears run to the end before the copies read the textures. */
    *step = "GPU clear of the depth textures";
    vp_begin(&r);
    nvnCommandBufferSetRenderTargets(&cmd, 0, NULL, NULL, &dep, NULL);
    nvnCommandBufferClearDepthStencil(&cmd, 1.0f, 1, 0x5A, 0xFF);
    nvnCommandBufferSetRenderTargets(&cmd, 0, NULL, NULL, &refd, NULL);
    nvnCommandBufferClearDepthStencil(&cmd, 1.0f, 1, 0x5A, 0xFF);
    if (!vp_run(&r, 0, 0, 0, 0, 0, got)) {
        goto out;
    }
    const NvnCopyRegion rg = {0, 0, 0, VP_TEX_W, VP_TEX_W, 1};
    *step = "GPU copies";
    vp_begin(&r);
    nvnCommandBufferCopyTextureToBuffer(&cmd, &ref, NULL, &rg, rb, 0);
    nvnCommandBufferCopyTextureToBuffer(&cmd, &dep, NULL, &rg, rb + 0x1000, 0);
    nvnCommandBufferCopyTextureToBuffer(&cmd, &refd, NULL, &rg, rb + 0x1400, 0);
    nvnCommandBufferCopyTextureToBuffer(&cmd, &col0, NULL, &rg, rb + 0x1800, 0);
    nvnCommandBufferCopyTextureToBuffer(&cmd, &col1, NULL, &rg, rb + 0x1C00, 0);
    if (!vp_run(&r, 0, 0, 0, 0, 0, got)) {
        goto out;
    }
    *step = "the depth texture off its page reads as the one on its page";
    if (!vp_same(&r, 0x1000, 0x1400, VP_REF_BYTES, got)) {
        goto out;
    }
    *step = "the cleared depth texture reads not zero";
    *got = *(const uint32_t *)(mem + VP_RB_OFF + 0x1000);
    if (!*got) {
        goto out;
    }
    *step = "the colour texture in its first page keeps its words";
    if (!vp_same(&r, 0x1800, 0, VP_REF_BYTES, got)) {
        goto out;
    }
    *step = "the colour texture in its last page keeps its words";
    if (!vp_same(&r, 0x1C00, 0, VP_REF_BYTES, got)) {
        goto out;
    }
    *step = "done";
    ok = true;
out:
    __atomic_store_n(&g_nvn_force_noimage, 0, __ATOMIC_RELEASE);
    if (have_rd) {
        nvnTextureFinalize(&refd);
    }
    if (have_d) {
        nvnTextureFinalize(&dep);
    }
    if (have_r) {
        nvnTextureFinalize(&ref);
    }
    if (have_1) {
        nvnTextureFinalize(&col1);
    }
    if (have_0) {
        nvnTextureFinalize(&col0);
    }
    if (have_c) {
        nvnCommandBufferFinalize(&cmd);
    }
    if (have_p) {
        nvnMemoryPoolFinalize(&opool);
    }
    free(ctl);
    free(om);
    return ok;
}

/* Data in a shader code pool (nvn_priv.h NVN_SHADER_POOL_GPU): a pool of a
   Switch 2 title's flags (shader code, CPU and GPU cached) has a made-up
   address; a GPU copy from that address + 0x2000 must read the words the
   CPU wrote there (the copy's address is moved to the pool's partial
   block). Logged only: the same lookup serves descriptor pools and events. */
#define SP_SIZE 0x10000u
#define SP_OFF 0x2000u
#define SP_BYTES 0x400u
static bool shader_pool_test(void *dev, void *queue, void *sync, void *pool, uint8_t *mem,
                             const char **step, uint32_t *got)
{
    FN(nvnMemoryPoolBuilderSetDefaults, void, void *);
    FN(nvnMemoryPoolBuilderSetDevice, void, void *, void *);
    FN(nvnMemoryPoolBuilderSetFlags, void, void *, int);
    FN(nvnMemoryPoolBuilderSetStorage, void, void *, void *, size_t);
    FN(nvnMemoryPoolInitialize, bool, void *, const void *);
    FN(nvnMemoryPoolFinalize, void, void *);
    FN(nvnMemoryPoolGetBufferAddress, uint64_t, const void *);
    FN(nvnMemoryPoolInvalidateMappedRange, void, void *, int64_t, size_t);
    FN(nvnQueueSubmitCommands, void, void *, int, const uint64_t *);
    FN(nvnQueueFenceSync, void, void *, void *, int, int);
    FN(nvnQueueFlush, void, void *);
    FN(nvnSyncWait, int, const void *, uint64_t);
    FN(nvnCommandBufferInitialize, bool, void *, void *);
    FN(nvnCommandBufferFinalize, void, void *);
    FN(nvnCommandBufferAddCommandMemory, void, void *, const void *, int64_t, size_t);
    FN(nvnCommandBufferAddControlMemory, void, void *, void *, size_t);
    FN(nvnCommandBufferBeginRecording, void, void *);
    FN(nvnCommandBufferEndRecording, uint64_t, void *);
    FN(nvnCommandBufferCopyBufferToBuffer, void, void *, uint64_t, uint64_t, size_t, int);

    static Blob spool, spoolb, cmd;
    bool ok = false, have_p = false, have_c = false;
    uint8_t *sm = memalign(0x1000, SP_SIZE);
    void *ctl = malloc(CTL_SIZE);
    *got = 0;
    *step = "memory";
    if (!sm || !ctl) {
        goto out;
    }
    memset(sm, 0, SP_SIZE);
    for (uint32_t i = 0; i < SP_BYTES / 4; i++) {
        ((uint32_t *)(sm + SP_OFF))[i] = 0x5c000000u + i;
    }
    armDCacheFlush(sm, SP_SIZE);
    *step = "pool";
    nvnMemoryPoolBuilderSetDefaults(&spoolb);
    nvnMemoryPoolBuilderSetDevice(&spoolb, dev);
    nvnMemoryPoolBuilderSetFlags(&spoolb,
                                 NVN_POOL_SHADER_CODE | NVN_POOL_CPU_CACHED | NVN_POOL_GPU_CACHED);
    nvnMemoryPoolBuilderSetStorage(&spoolb, sm, SP_SIZE);
    if (!(have_p = nvnMemoryPoolInitialize(&spool, &spoolb))) {
        goto out;
    }
    *step = "the pool's address is made up";
    uint64_t sa = nvnMemoryPoolGetBufferAddress(&spool);
    *got = (uint32_t)(sa >> 32);
    if (sa < NVN_SHADER_POOL_LO || sa >= NVN_SHADER_POOL_HI) {
        goto out;
    }
    *step = "command buffer";
    uint64_t rb = nvnMemoryPoolGetBufferAddress(pool);
    if (!rb || !(have_c = nvnCommandBufferInitialize(&cmd, dev))) {
        goto out;
    }
    rb += VP_RB_OFF;
    nvnCommandBufferAddControlMemory(&cmd, ctl, CTL_SIZE);
    VpRec r = {queue,
               sync,
               pool,
               &cmd,
               mem,
               0,
               nvnCommandBufferAddCommandMemory,
               nvnCommandBufferBeginRecording,
               nvnCommandBufferEndRecording,
               nvnQueueSubmitCommands,
               nvnQueueFenceSync,
               nvnQueueFlush,
               nvnSyncWait,
               nvnMemoryPoolInvalidateMappedRange};
    *step = "GPU copy from the pool's data";
    vp_begin(&r);
    nvnCommandBufferCopyBufferToBuffer(&cmd, sa + SP_OFF, rb + 0x1000, SP_BYTES, 0);
    if (!vp_run(&r, 0x1000, SP_BYTES, 0x5c000000u, 1, 0xffffffffu, got)) {
        goto out;
    }
    *step = "done";
    ok = true;
out:
    if (have_c) {
        nvnCommandBufferFinalize(&cmd);
    }
    if (have_p) {
        nvnMemoryPoolFinalize(&spool);
    }
    free(ctl);
    free(sm);
    return ok;
}

/* Texture size (nvn.c tex_cut): the same packaged-like texture (BC1,
   128x128, two levels) in two CPU-inaccessible pools over the same bytes,
   one whole and one made with its first level left out (the setting at 64
   for it, the give-back check passed by for the self-test's own memory,
   which is never given back). Level 1 copied out of each must read the
   same: the cut image lies where that level lies in the chain, with its
   tile height. The cut texture also uses a partial block over its chunk
   inside a larger pool. The verdict decides whether games' textures get cut
   (g_nvn_cut_test). cpu: the same in two pools the CPU may touch, with one
   title's flags (CPU and GPU cached, shader code): the bytes are Switch 2
   tiled data there at init, which the runtime converts in each, whole in
   the one and from the cut on in the other (nvn.c raw_init), so level 1
   reads the same only if the cut texture's part was converted
   (g_nvn_cut_cpu_test). */
#define CUT_W 128
#define CUT_CHUNK 0x10000u
#define CUT_POOL (2 * CUT_CHUNK)
#define CUT_L1_BYTES ((CUT_W / 2 / 4) * (CUT_W / 2 / 4) * 8)
static bool cut_test(void *dev, void *queue, void *sync, void *pool, uint8_t *mem, bool cpu,
                     const char **step, uint32_t *got)
{
    FN(nvnMemoryPoolBuilderSetDefaults, void, void *);
    FN(nvnMemoryPoolBuilderSetDevice, void, void *, void *);
    FN(nvnMemoryPoolBuilderSetFlags, void, void *, int);
    FN(nvnMemoryPoolBuilderSetStorage, void, void *, void *, size_t);
    FN(nvnMemoryPoolInitialize, bool, void *, const void *);
    FN(nvnMemoryPoolFinalize, void, void *);
    FN(nvnMemoryPoolGetBufferAddress, uint64_t, const void *);
    FN(nvnMemoryPoolInvalidateMappedRange, void, void *, int64_t, size_t);
    FN(nvnQueueSubmitCommands, void, void *, int, const uint64_t *);
    FN(nvnQueueFenceSync, void, void *, void *, int, int);
    FN(nvnQueueFlush, void, void *);
    FN(nvnSyncWait, int, const void *, uint64_t);
    FN(nvnCommandBufferInitialize, bool, void *, void *);
    FN(nvnCommandBufferFinalize, void, void *);
    FN(nvnCommandBufferAddCommandMemory, void, void *, const void *, int64_t, size_t);
    FN(nvnCommandBufferAddControlMemory, void, void *, void *, size_t);
    FN(nvnCommandBufferBeginRecording, void, void *);
    FN(nvnCommandBufferEndRecording, uint64_t, void *);
    FN(nvnCommandBufferCopyTextureToBuffer, void, void *, const void *, const void *,
       const NvnCopyRegion *, uint64_t, int);
    FN(nvnTextureBuilderSetDefaults, void, void *);
    FN(nvnTextureBuilderSetDevice, void, void *, void *);
    FN(nvnTextureBuilderSetFormat, void, void *, int);
    FN(nvnTextureBuilderSetSize2D, void, void *, int, int);
    FN(nvnTextureBuilderSetLevels, void, void *, int);
    FN(nvnTextureBuilderSetStorage, void, void *, const void *, int64_t);
    FN(nvnTextureInitialize, bool, void *, const void *);
    FN(nvnTextureFinalize, void, void *);
    FN(nvnTextureViewSetDefaults, void, void *);
    FN(nvnTextureViewSetLevels, void, void *, int, int);

    static Blob pf, pc, pb, cmd, tf, tc, tb, view;
    bool ok = false, have_f = false, have_c = false, have_tf = false, have_tc = false,
         have_cmd = false;
    uint8_t *m = memalign(CUT_CHUNK, 2 * CUT_POOL);
    void *ctl = malloc(CTL_SIZE);
    uint32_t keep = o2n_nvn_texture_size();
    *got = 0;
    *step = "memory";
    if (!m || !ctl) {
        goto out;
    }
    /* The same bytes in both pools, none zero (data that is there). */
    uint32_t x = 0x9E3779B9u;
    for (uint32_t i = 0; i < CUT_POOL; i += 4) {
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        uint32_t w = x | 0x01010101u;
        memcpy(m + i, &w, 4);
        memcpy(m + CUT_POOL + i, &w, 4);
    }
    armDCacheFlush(m, 2 * CUT_POOL);
    *step = "pools";
    nvnMemoryPoolBuilderSetDefaults(&pb);
    nvnMemoryPoolBuilderSetDevice(&pb, dev);
    nvnMemoryPoolBuilderSetFlags(&pb, cpu ? NVN_POOL_CPU_CACHED | NVN_POOL_GPU_CACHED |
                                                NVN_POOL_SHADER_CODE
                                          : NVN_POOL_CPU_NO_ACCESS | NVN_POOL_GPU_CACHED);
    nvnMemoryPoolBuilderSetStorage(&pb, m, CUT_POOL);
    if (!(have_f = nvnMemoryPoolInitialize(&pf, &pb))) {
        goto out;
    }
    nvnMemoryPoolBuilderSetStorage(&pb, m + CUT_POOL, CUT_POOL);
    if (!(have_c = nvnMemoryPoolInitialize(&pc, &pb))) {
        goto out;
    }
    *step = "whole texture";
    nvnTextureBuilderSetDefaults(&tb);
    nvnTextureBuilderSetDevice(&tb, dev);
    nvnTextureBuilderSetFormat(&tb, 0x42); /* RGBA_DXT1 */
    nvnTextureBuilderSetSize2D(&tb, CUT_W, CUT_W);
    nvnTextureBuilderSetLevels(&tb, 2);
    nvnTextureBuilderSetStorage(&tb, &pf, CUT_CHUNK);
    o2n_nvn_set_texture_size(0);
    if (!(have_tf = nvnTextureInitialize(&tf, &tb))) {
        goto out;
    }
    *step = "texture with its first level left out";
    nvnTextureBuilderSetStorage(&tb, &pc, CUT_CHUNK);
    o2n_nvn_set_texture_size(CUT_W / 2);
    __atomic_store_n(&g_nvn_cut_test, 3, __ATOMIC_RELEASE);
    have_tc = nvnTextureInitialize(&tc, &tb);
    __atomic_store_n(&g_nvn_cut_test, 0, __ATOMIC_RELEASE);
    o2n_nvn_set_texture_size(keep);
    if (!have_tc || ((const NvnTex *)&tc)->cut != 1) {
        goto out;
    }
    *step = "command buffer";
    uint64_t rb = nvnMemoryPoolGetBufferAddress(pool);
    if (!rb || !(have_cmd = nvnCommandBufferInitialize(&cmd, dev))) {
        goto out;
    }
    rb += VP_RB_OFF;
    nvnCommandBufferAddControlMemory(&cmd, ctl, CTL_SIZE);
    VpRec r = {queue,
               sync,
               pool,
               &cmd,
               mem,
               0,
               nvnCommandBufferAddCommandMemory,
               nvnCommandBufferBeginRecording,
               nvnCommandBufferEndRecording,
               nvnQueueSubmitCommands,
               nvnQueueFenceSync,
               nvnQueueFlush,
               nvnSyncWait,
               nvnMemoryPoolInvalidateMappedRange};
    nvnTextureViewSetDefaults(&view);
    nvnTextureViewSetLevels(&view, 1, 1);
    const NvnCopyRegion rg = {0, 0, 0, CUT_W / 2, CUT_W / 2, 1};
    *step = "GPU copies of level 1";
    vp_begin(&r);
    nvnCommandBufferCopyTextureToBuffer(&cmd, &tf, &view, &rg, rb, 0);
    nvnCommandBufferCopyTextureToBuffer(&cmd, &tc, &view, &rg, rb + 0x1000, 0);
    if (!vp_run(&r, 0, CUT_L1_BYTES, 0, 0, 0, got)) {
        goto out;
    }
    *step = "level 1 reads the same in both";
    const uint32_t *w0 = (const uint32_t *)(mem + VP_RB_OFF);
    bool any = false;
    for (uint32_t i = 0; i < CUT_L1_BYTES / 4 && !any; i++) {
        any = w0[i] != 0;
    }
    if (!any || !vp_same(&r, 0, 0x1000, CUT_L1_BYTES, got)) {
        goto out;
    }
    *step = "done";
    ok = true;
out:
    __atomic_store_n(&g_nvn_cut_test, 0, __ATOMIC_RELEASE);
    o2n_nvn_set_texture_size(keep);
    if (have_tc) {
        nvnTextureFinalize(&tc);
    }
    if (have_tf) {
        nvnTextureFinalize(&tf);
    }
    if (have_cmd) {
        nvnCommandBufferFinalize(&cmd);
    }
    if (have_c) {
        nvnMemoryPoolFinalize(&pc);
    }
    if (have_f) {
        nvnMemoryPoolFinalize(&pf);
    }
    free(ctl);
    free(m);
    return ok;
}

/* A pool made again over the memory of a finalized one (nvn.c
   o2n_nvn_nocpu_pool_gone): a packaged-like texture (BC1, 64x64, one level)
   in a CPU-inaccessible pool is converted at nvnTextureInitialize; when the
   pool is finalized its bytes must read as the game left them (the Switch 2
   order), and a texture in a pool made again over them must read as the
   same texture in a pool over a fresh copy. A game may make its texture
   pools again over what it left. */
#define REMAKE_W 64
#define REMAKE_BYTES ((REMAKE_W / 4) * (REMAKE_W / 4) * 8)
static uint32_t remake_word(uint32_t *x)
{
    *x ^= *x << 13;
    *x ^= *x >> 17;
    *x ^= *x << 5;
    return *x | 0x01010101u;
}

static bool remake_test(void *dev, void *queue, void *sync, void *pool, uint8_t *mem,
                        const char **step, uint32_t *got)
{
    FN(nvnMemoryPoolBuilderSetDefaults, void, void *);
    FN(nvnMemoryPoolBuilderSetDevice, void, void *, void *);
    FN(nvnMemoryPoolBuilderSetFlags, void, void *, int);
    FN(nvnMemoryPoolBuilderSetStorage, void, void *, void *, size_t);
    FN(nvnMemoryPoolInitialize, bool, void *, const void *);
    FN(nvnMemoryPoolFinalize, void, void *);
    FN(nvnMemoryPoolGetBufferAddress, uint64_t, const void *);
    FN(nvnMemoryPoolInvalidateMappedRange, void, void *, int64_t, size_t);
    FN(nvnQueueSubmitCommands, void, void *, int, const uint64_t *);
    FN(nvnQueueFenceSync, void, void *, void *, int, int);
    FN(nvnQueueFlush, void, void *);
    FN(nvnSyncWait, int, const void *, uint64_t);
    FN(nvnCommandBufferInitialize, bool, void *, void *);
    FN(nvnCommandBufferFinalize, void, void *);
    FN(nvnCommandBufferAddCommandMemory, void, void *, const void *, int64_t, size_t);
    FN(nvnCommandBufferAddControlMemory, void, void *, void *, size_t);
    FN(nvnCommandBufferBeginRecording, void, void *);
    FN(nvnCommandBufferEndRecording, uint64_t, void *);
    FN(nvnCommandBufferCopyTextureToBuffer, void, void *, const void *, const void *,
       const NvnCopyRegion *, uint64_t, int);
    FN(nvnTextureBuilderSetDefaults, void, void *);
    FN(nvnTextureBuilderSetDevice, void, void *, void *);
    FN(nvnTextureBuilderSetFormat, void, void *, int);
    FN(nvnTextureBuilderSetSize2D, void, void *, int, int);
    FN(nvnTextureBuilderSetLevels, void, void *, int);
    FN(nvnTextureBuilderSetStorage, void, void *, const void *, int64_t);
    FN(nvnTextureGetTextureAddress, uint64_t, const void *);
    FN(nvnTextureInitialize, bool, void *, const void *);
    FN(nvnTextureFinalize, void, void *);

    static Blob pa, pr, pb, cmd, ta, tr, tb;
    bool ok = false, have_a = false, have_r = false, have_ta = false, have_tr = false,
         have_cmd = false;
    uint8_t *m = memalign(CUT_POOL, 2 * CUT_POOL);
    void *ctl = malloc(CTL_SIZE);
    uint32_t keep = o2n_nvn_texture_size();
    *got = 0;
    *step = "memory";
    if (!m || !ctl) {
        goto out;
    }
    uint32_t x = 0x7F4A7C15u;
    for (uint32_t i = 0; i < CUT_POOL; i += 4) {
        uint32_t w = remake_word(&x);
        memcpy(m + i, &w, 4);
        memcpy(m + CUT_POOL + i, &w, 4);
    }
    armDCacheFlush(m, 2 * CUT_POOL);
    o2n_nvn_set_texture_size(0);
    nvnMemoryPoolBuilderSetDefaults(&pb);
    nvnMemoryPoolBuilderSetDevice(&pb, dev);
    nvnMemoryPoolBuilderSetFlags(&pb, NVN_POOL_CPU_NO_ACCESS | NVN_POOL_GPU_CACHED);
    nvnTextureBuilderSetDefaults(&tb);
    nvnTextureBuilderSetDevice(&tb, dev);
    nvnTextureBuilderSetFormat(&tb, 0x42); /* RGBA_DXT1 */
    nvnTextureBuilderSetSize2D(&tb, REMAKE_W, REMAKE_W);
    nvnTextureBuilderSetLevels(&tb, 1);
    *step = "first pool and texture";
    nvnMemoryPoolBuilderSetStorage(&pb, m, CUT_POOL);
    if (!(have_a = nvnMemoryPoolInitialize(&pa, &pb))) {
        goto out;
    }
    nvnTextureBuilderSetStorage(&tb, &pa, 0);
    if (!(have_ta = nvnTextureInitialize(&ta, &tb))) {
        goto out;
    }
    *step = g_nvn_tiled_use ? "converted on first address use" : "converted at init";
    if (g_nvn_tiled_use) {
        uint32_t seed = 0x7F4A7C15u;
        for (uint32_t i = 0; i < REMAKE_BYTES; i += 4) {
            uint32_t word = remake_word(&seed);
            if (memcmp(m + i, &word, 4)) {
                *step = "tiled data changed before first use";
                goto out;
            }
        }
        nvnTextureGetTextureAddress(&ta);
    }
    x = 0x7F4A7C15u;
    bool moved = false;
    for (uint32_t i = 0; i < REMAKE_BYTES && !moved; i += 4) {
        uint32_t w = remake_word(&x), v;
        memcpy(&v, m + i, 4);
        moved = v != w;
    }
    if (!moved) {
        goto out; /* not converted: nothing to put back, the test says nothing */
    }
    *step = "bytes after the pool is finalized";
    nvnTextureFinalize(&ta);
    have_ta = false;
    nvnMemoryPoolFinalize(&pa);
    have_a = false;
    x = 0x7F4A7C15u;
    for (uint32_t i = 0; i < CUT_POOL; i += 4) {
        uint32_t w = remake_word(&x), v;
        memcpy(&v, m + i, 4);
        if (v != w) {
            *got = v;
            goto out;
        }
    }
    *step = "pools made again and over a fresh copy";
    if (!(have_a = nvnMemoryPoolInitialize(&pa, &pb))) {
        goto out;
    }
    nvnMemoryPoolBuilderSetStorage(&pb, m + CUT_POOL, CUT_POOL);
    if (!(have_r = nvnMemoryPoolInitialize(&pr, &pb))) {
        goto out;
    }
    nvnTextureBuilderSetStorage(&tb, &pa, 0);
    if (!(have_ta = nvnTextureInitialize(&ta, &tb))) {
        goto out;
    }
    nvnTextureBuilderSetStorage(&tb, &pr, 0);
    if (!(have_tr = nvnTextureInitialize(&tr, &tb))) {
        goto out;
    }
    *step = "command buffer";
    uint64_t rb = nvnMemoryPoolGetBufferAddress(pool);
    if (!rb || !(have_cmd = nvnCommandBufferInitialize(&cmd, dev))) {
        goto out;
    }
    rb += VP_RB_OFF;
    nvnCommandBufferAddControlMemory(&cmd, ctl, CTL_SIZE);
    VpRec r = {queue,
               sync,
               pool,
               &cmd,
               mem,
               0,
               nvnCommandBufferAddCommandMemory,
               nvnCommandBufferBeginRecording,
               nvnCommandBufferEndRecording,
               nvnQueueSubmitCommands,
               nvnQueueFenceSync,
               nvnQueueFlush,
               nvnSyncWait,
               nvnMemoryPoolInvalidateMappedRange};
    const NvnCopyRegion rg = {0, 0, 0, REMAKE_W, REMAKE_W, 1};
    *step = "GPU copies";
    vp_begin(&r);
    nvnCommandBufferCopyTextureToBuffer(&cmd, &ta, NULL, &rg, rb, 0);
    nvnCommandBufferCopyTextureToBuffer(&cmd, &tr, NULL, &rg, rb + 0x1000, 0);
    if (!vp_run(&r, 0, REMAKE_BYTES, 0, 0, 0, got)) {
        goto out;
    }
    *step = "the texture reads the same in both";
    const uint32_t *w0 = (const uint32_t *)(mem + VP_RB_OFF);
    bool any = false;
    for (uint32_t i = 0; i < REMAKE_BYTES / 4 && !any; i++) {
        any = w0[i] != 0;
    }
    if (!any || !vp_same(&r, 0, 0x1000, REMAKE_BYTES, got)) {
        goto out;
    }
    *step = "done";
    ok = true;
out:
    o2n_nvn_set_texture_size(keep);
    if (have_tr) {
        nvnTextureFinalize(&tr);
    }
    if (have_ta) {
        nvnTextureFinalize(&ta);
    }
    if (have_cmd) {
        nvnCommandBufferFinalize(&cmd);
    }
    if (have_r) {
        nvnMemoryPoolFinalize(&pr);
    }
    if (have_a) {
        nvnMemoryPoolFinalize(&pa);
    }
    free(ctl);
    free(m);
    return ok;
}

/* rawinit_test's flat texture data, as the game would write it: fill
   everywhere but the chunks at +32 (wa) and +64 (wb) of the 128-byte unit at
   byte unit. */
static void flat_fill(uint8_t *f, uint32_t n, uint32_t unit, uint32_t fill, uint32_t wa,
                      uint32_t wb)
{
    for (uint32_t i = 0; i < n; i += 4) {
        uint32_t w = i < unit + 32 || i >= unit + 96 ? fill : i < unit + 64 ? wa : wb;
        memcpy(f + i, &w, 4);
    }
    armDCacheFlush(f, n);
}

/* Switch 2 tiled data in a CPU-visible pool (nvn.c raw_init, raw_flush): a
   texture (BC1, 64x64, one level) whose storage holds the data at
   nvnTextureInitialize is converted there; the same data written after init
   and flushed is converted at the flush; both must read the same on the GPU.
   A texture made again over the data converted at the flush must leave it
   as it is (raw_flush notes it by address).
   A texture made again over the first one's storage (after it is finalized)
   must find the data converted and leave it as it is. A texture with two
   levels over that storage (the first still live) must leave the first
   level as it is and convert only the bytes past it. A mostly flat texture
   whose data is written again (in the Switch 2's order) over storage where
   it was converted must be converted again (the probes in nvn.c RawMark),
   whether written before the texture is made or after it and flushed (the
   way a game may reload a texture from its file). */
static bool rawinit_test(void *dev, void *queue, void *sync, void *pool, uint8_t *mem,
                         const char **step, uint32_t *got)
{
    FN(nvnMemoryPoolBuilderSetDefaults, void, void *);
    FN(nvnMemoryPoolBuilderSetDevice, void, void *, void *);
    FN(nvnMemoryPoolBuilderSetFlags, void, void *, int);
    FN(nvnMemoryPoolBuilderSetStorage, void, void *, void *, size_t);
    FN(nvnMemoryPoolInitialize, bool, void *, const void *);
    FN(nvnMemoryPoolFinalize, void, void *);
    FN(nvnMemoryPoolGetBufferAddress, uint64_t, const void *);
    FN(nvnMemoryPoolFlushMappedRange, void, void *, int64_t, size_t);
    FN(nvnMemoryPoolInvalidateMappedRange, void, void *, int64_t, size_t);
    FN(nvnQueueSubmitCommands, void, void *, int, const uint64_t *);
    FN(nvnQueueFenceSync, void, void *, void *, int, int);
    FN(nvnQueueFlush, void, void *);
    FN(nvnSyncWait, int, const void *, uint64_t);
    FN(nvnCommandBufferInitialize, bool, void *, void *);
    FN(nvnCommandBufferFinalize, void, void *);
    FN(nvnCommandBufferAddCommandMemory, void, void *, const void *, int64_t, size_t);
    FN(nvnCommandBufferAddControlMemory, void, void *, void *, size_t);
    FN(nvnCommandBufferBeginRecording, void, void *);
    FN(nvnCommandBufferEndRecording, uint64_t, void *);
    FN(nvnCommandBufferCopyTextureToBuffer, void, void *, const void *, const void *,
       const NvnCopyRegion *, uint64_t, int);
    FN(nvnTextureBuilderSetDefaults, void, void *);
    FN(nvnTextureBuilderSetDevice, void, void *, void *);
    FN(nvnTextureBuilderSetFormat, void, void *, int);
    FN(nvnTextureBuilderSetSize2D, void, void *, int, int);
    FN(nvnTextureBuilderSetLevels, void, void *, int);
    FN(nvnTextureBuilderSetStorage, void, void *, const void *, int64_t);
    FN(nvnTextureBuilderGetStorageSize, size_t, const void *);
    FN(nvnTextureGetTextureAddress, uint64_t, const void *);
    FN(nvnTextureInitialize, bool, void *, const void *);
    FN(nvnTextureFinalize, void, void *);

    static Blob pa, pf, pb, cmd, ta, tf, t2, tb;
    bool ok = false, have_a = false, have_f = false, have_ta = false, have_tf = false,
         have_t2 = false, have_cmd = false;
    uint8_t *m = memalign(CUT_POOL, 2 * CUT_POOL);
    void *ctl = malloc(CTL_SIZE);
    uint32_t keep = o2n_nvn_texture_size();
    *got = 0;
    *step = "memory";
    if (!m || !ctl) {
        goto out;
    }
    memset(m, 0, 2 * CUT_POOL);
    uint32_t x = 0x2545F491u;
    for (uint32_t i = 0; i < REMAKE_BYTES; i += 4) {
        uint32_t w = remake_word(&x);
        memcpy(m + i, &w, 4);
    }
    armDCacheFlush(m, 2 * CUT_POOL);
    o2n_nvn_set_texture_size(0);
    nvnMemoryPoolBuilderSetDefaults(&pb);
    nvnMemoryPoolBuilderSetDevice(&pb, dev);
    nvnMemoryPoolBuilderSetFlags(&pb, NVN_POOL_CPU_CACHED | NVN_POOL_GPU_CACHED);
    nvnTextureBuilderSetDefaults(&tb);
    nvnTextureBuilderSetDevice(&tb, dev);
    nvnTextureBuilderSetFormat(&tb, 0x42); /* RGBA_DXT1 */
    nvnTextureBuilderSetSize2D(&tb, REMAKE_W, REMAKE_W);
    nvnTextureBuilderSetLevels(&tb, 1);
    *step = "pools";
    nvnMemoryPoolBuilderSetStorage(&pb, m, CUT_POOL);
    if (!(have_a = nvnMemoryPoolInitialize(&pa, &pb))) {
        goto out;
    }
    nvnMemoryPoolBuilderSetStorage(&pb, m + CUT_POOL, CUT_POOL);
    if (!(have_f = nvnMemoryPoolInitialize(&pf, &pb))) {
        goto out;
    }
    *step = g_nvn_tiled_use ? "converted on first address use" : "converted at init";
    nvnTextureBuilderSetStorage(&tb, &pa, 0);
    if (!(have_ta = nvnTextureInitialize(&ta, &tb))) {
        goto out;
    }
    if (g_nvn_tiled_use) {
        uint32_t seed = 0x2545F491u;
        for (uint32_t i = 0; i < REMAKE_BYTES; i += 4) {
            uint32_t word = remake_word(&seed);
            if (memcmp(m + i, &word, 4)) {
                *step = "tiled data changed before first use";
                goto out;
            }
        }
        nvnTextureGetTextureAddress(&ta);
    }
    x = 0x2545F491u;
    bool moved = false;
    for (uint32_t i = 0; i < REMAKE_BYTES && !moved; i += 4) {
        uint32_t w = remake_word(&x), v;
        memcpy(&v, m + i, 4);
        moved = v != w;
    }
    if (!moved) {
        goto out;
    }
    *step = "converted at the flush after init";
    nvnTextureBuilderSetStorage(&tb, &pf, 0);
    if (!(have_tf = nvnTextureInitialize(&tf, &tb))) {
        goto out;
    }
    x = 0x2545F491u;
    for (uint32_t i = 0; i < REMAKE_BYTES; i += 4) {
        uint32_t w = remake_word(&x);
        memcpy(m + CUT_POOL + i, &w, 4);
    }
    nvnMemoryPoolFlushMappedRange(&pf, 0, REMAKE_BYTES);
    if (g_nvn_tiled_use) {
        nvnTextureGetTextureAddress(&tf);
    }
    if (memcmp(m, m + CUT_POOL, REMAKE_BYTES)) {
        memcpy(got, m + CUT_POOL + 32, 4);
        goto out;
    }
    *step = "a texture made again over data converted at a flush";
    nvnTextureFinalize(&tf);
    have_tf = false;
    if (!(have_tf = nvnTextureInitialize(&tf, &tb))) {
        goto out;
    }
    if (g_nvn_tiled_use) {
        nvnTextureGetTextureAddress(&tf);
    }
    if (memcmp(m, m + CUT_POOL, REMAKE_BYTES)) {
        memcpy(got, m + CUT_POOL + 32, 4);
        goto out;
    }
    *step = "a texture made again over converted data";
    nvnTextureFinalize(&ta);
    have_ta = false;
    nvnTextureBuilderSetStorage(&tb, &pa, 0);
    if (!(have_ta = nvnTextureInitialize(&ta, &tb))) {
        goto out;
    }
    if (g_nvn_tiled_use) {
        nvnTextureGetTextureAddress(&ta);
    }
    if (memcmp(m, m + CUT_POOL, REMAKE_BYTES)) {
        memcpy(got, m + 32, 4);
        goto out;
    }
    *step = "a texture with more levels over the same data";
    nvnTextureBuilderSetLevels(&tb, 2);
    size_t two = nvnTextureBuilderGetStorageSize(&tb);
    if (two <= REMAKE_BYTES || two > CUT_POOL / 2 || (two & 127)) {
        *got = (uint32_t)two;
        goto out;
    }
    {
        /* Past the first level: new data, and what it must become. */
        uint8_t *want = m + CUT_POOL + CUT_POOL / 2;
        for (uint32_t i = REMAKE_BYTES; i < two; i += 4) {
            uint32_t w = remake_word(&x);
            memcpy(m + i, &w, 4);
        }
        memcpy(want, m, two);
        for (uint32_t i = REMAKE_BYTES; i < two; i += 128) {
            uint8_t c[32];
            memcpy(c, want + i + 32, 32);
            memcpy(want + i + 32, want + i + 64, 32);
            memcpy(want + i + 64, c, 32);
        }
        armDCacheFlush(m, two);
        nvnTextureBuilderSetStorage(&tb, &pa, 0);
        if (!(have_t2 = nvnTextureInitialize(&t2, &tb))) {
            goto out;
        }
        nvnTextureBuilderSetLevels(&tb, 1);
        if (g_nvn_tiled_use) {
            nvnTextureGetTextureAddress(&t2);
        }
        if (memcmp(m, want, two)) {
            uint32_t i = 0;
            while (i < two && m[i] == want[i]) {
                i++;
            }
            *got = i;
            goto out;
        }
        nvnTextureFinalize(&t2);
        have_t2 = false;
    }
    {
        /* A 256x256 texture over the pool's second half, one colour (both
           chunks of each 128-byte unit equal: the exchange leaves them) but
           for one unit that no signature sample reads. Made (converted),
           finalized, its data written again in the Switch 2's order and made
           again: converted again. Then made a third time without a write:
           left as it is. */
        const uint32_t flat_w = 256, base = CUT_POOL / 2, unit = 1024;
        const uint32_t fill = 0x6DB6DB6Du, wa = 0x11111111u, wb = 0x22222222u;
        static const char *const steps[5] = {
            "a large flat texture converted at nvnTextureInitialize",
            "its data written again and the texture made again",
            "the texture made again without a write",
            "the texture made again before its data is written again",
            "its data written again after init and flushed"};
        nvnTextureBuilderSetSize2D(&tb, (int)flat_w, (int)flat_w);
        size_t fn = nvnTextureBuilderGetStorageSize(&tb);
        *step = steps[0];
        if (fn < 16 * 1024 || base + fn > CUT_POOL || (fn & 127)) {
            *got = (uint32_t)fn;
            goto out;
        }
        uint8_t *f = m + base;
        for (uint32_t pass = 0; pass < 4; pass++) {
            *step = steps[pass];
            if (pass < 2) {
                flat_fill(f, (uint32_t)fn, unit, fill, wa, wb);
            }
            nvnTextureBuilderSetStorage(&tb, &pa, base);
            if (!(have_t2 = nvnTextureInitialize(&t2, &tb))) {
                goto out;
            }
            if (g_nvn_tiled_use) {
                nvnTextureGetTextureAddress(&t2);
            }
            uint32_t v;
            memcpy(&v, f + unit + 32, 4);
            if (v != wb) {
                *got = v;
                goto out;
            }
            if (pass == 3) {
                /* The game's loader: the texture made over the old
                   (converted) copy, the file's bytes written, a flush. */
                *step = steps[4];
                flat_fill(f, (uint32_t)fn, unit, fill, wa, wb);
                nvnMemoryPoolFlushMappedRange(&pa, base, fn);
                memcpy(&v, f + unit + 32, 4);
                if (v != wb) {
                    *got = v;
                    goto out;
                }
            }
            nvnTextureFinalize(&t2);
            have_t2 = false;
        }
        nvnTextureBuilderSetSize2D(&tb, REMAKE_W, REMAKE_W);
    }
    *step = "command buffer";
    uint64_t rb = nvnMemoryPoolGetBufferAddress(pool);
    if (!rb || !(have_cmd = nvnCommandBufferInitialize(&cmd, dev))) {
        goto out;
    }
    rb += VP_RB_OFF;
    nvnCommandBufferAddControlMemory(&cmd, ctl, CTL_SIZE);
    VpRec r = {queue,
               sync,
               pool,
               &cmd,
               mem,
               0,
               nvnCommandBufferAddCommandMemory,
               nvnCommandBufferBeginRecording,
               nvnCommandBufferEndRecording,
               nvnQueueSubmitCommands,
               nvnQueueFenceSync,
               nvnQueueFlush,
               nvnSyncWait,
               nvnMemoryPoolInvalidateMappedRange};
    const NvnCopyRegion rg = {0, 0, 0, REMAKE_W, REMAKE_W, 1};
    *step = "GPU copies";
    vp_begin(&r);
    nvnCommandBufferCopyTextureToBuffer(&cmd, &ta, NULL, &rg, rb, 0);
    nvnCommandBufferCopyTextureToBuffer(&cmd, &tf, NULL, &rg, rb + 0x1000, 0);
    if (!vp_run(&r, 0, REMAKE_BYTES, 0, 0, 0, got)) {
        goto out;
    }
    *step = "the texture reads the same in both";
    const uint32_t *w0 = (const uint32_t *)(mem + VP_RB_OFF);
    bool any = false;
    for (uint32_t i = 0; i < REMAKE_BYTES / 4 && !any; i++) {
        any = w0[i] != 0;
    }
    if (!any || !vp_same(&r, 0, 0x1000, REMAKE_BYTES, got)) {
        goto out;
    }
    *step = "done";
    ok = true;
out:
    o2n_nvn_set_texture_size(keep);
    if (have_t2) {
        nvnTextureFinalize(&t2);
    }
    if (have_tf) {
        nvnTextureFinalize(&tf);
    }
    if (have_ta) {
        nvnTextureFinalize(&ta);
    }
    if (have_cmd) {
        nvnCommandBufferFinalize(&cmd);
    }
    if (have_f) {
        nvnMemoryPoolFinalize(&pf);
    }
    if (have_a) {
        nvnMemoryPoolFinalize(&pa);
    }
    free(ctl);
    free(m);
    return ok;
}

/* Clears, copies and blits of single slices of a 3D texture (nvn_dk.c
   clear_slices, copy_image, blit_image), in a 1 MiB pool of the test's own:
   an 8x8 2D texture at its start, an 8x8x4 RGBA8 volume at its middle and
   every other byte SLICE_MARK. First the 2D texture's left half is
   cleared red and its right half blue in one list (whether a second clear
   of a list lands on a plain texture). Every slice of the volume is green
   with its own blue (slice z: z * 0x40). Then slice 3 is cleared alone
   (named by the region's z), then slice 1's red channel and slice 2 (named
   by a view's first layer, as games clear volumes) in one list: slice 0
   must stay as it was, 1 get red and keep its own green and blue, 2 and 3
   turn red. A read that is off is read again after the queue finished and
   100 ms more (late or never). Then slice 1 is copied into the 2D texture,
   slice 3 is blitted into its lower right 4x4, and the 2D texture's upper
   left 4x4 is blitted into the upper left 2x2 of slice 2, each checked
   against the slices as read, so they are tested even when a clear went
   wrong; every failed step is logged, the first is the verdict. Last,
   slice 1 is bound as the render target by a view and cleared green
   through it (nvn_dk.c rt_bind): only slice 1 may change. After the
   write, the clears and the copies the log says whether any byte outside
   the two textures changed and where each colour is in the pool's memory. */
#define SLICE_POOL (1u << 20)
#define SLICE_TEX (SLICE_POOL / 2)
#define SLICE_W 8
#define SLICE_D 4
#define SLICE_MARK 0xA5
/* Whether every texel of the d slices of w x h texels in px reads as
   want_in[z] inside x0..x1 - 1, y0..y1 - 1 of slice in_z and as
   want_out[z] elsewhere; *at: the first that does not. */
static bool slice_check(const uint32_t *px, uint32_t w, uint32_t h, uint32_t d,
                        const uint32_t *want_in, const uint32_t *want_out, uint32_t x0,
                        uint32_t y0, uint32_t x1, uint32_t y1, uint32_t in_z, uint32_t *at)
{
    for (uint32_t z = 0; z < d; z++) {
        for (uint32_t y = 0; y < h; y++) {
            for (uint32_t x = 0; x < w; x++) {
                bool in = z == in_z && x >= x0 && x < x1 && y >= y0 && y < y1;
                uint32_t want = in ? want_in[z] : want_out[z];
                if (px[(z * h + y) * w + x] != want) {
                    *at = (z * h + y) * w + x;
                    return false;
                }
            }
        }
    }
    return true;
}

/* Logs the bytes outside the two textures (the 2D one: 0..flat_end) that
   are not SLICE_MARK any more, then where each of the n colours is among
   the pool's aligned words (count, first and last offset from the volume's
   start), one line a colour. Returns that byte count; *first: the first
   one's offset from the volume's start. */
static uint32_t slice_where(const char *when, const uint8_t *m, uint32_t flat_end,
                            uint32_t vol_size, const uint32_t *col, uint32_t n, int32_t *first)
{
    uint32_t bad = 0, blo = 0, bhi = 0;
    for (uint32_t o = flat_end; o < SLICE_POOL; o++) {
        if (o >= SLICE_TEX && o < SLICE_TEX + vol_size) {
            continue;
        }
        if (m[o] != SLICE_MARK) {
            blo = bad ? blo : o;
            bhi = o;
            bad++;
        }
    }
    *first = (int32_t)(blo - SLICE_TEX);
    if (bad) {
        O2N_INFO("NVN self-test: 3D texture's memory after %s: %u byte(s) outside the textures "
                 "changed, from %+d to %+d of the volume's start",
                 when, bad, (int)(blo - SLICE_TEX), (int)(bhi - SLICE_TEX));
    } else {
        O2N_INFO("NVN self-test: 3D texture's memory after %s: no byte outside the textures "
                 "changed",
                 when);
    }
    for (uint32_t c = 0; c < n; c++) {
        uint32_t cnt = 0, lo = 0, hi = 0;
        for (uint32_t o = 0; o < SLICE_POOL; o += 4) {
            uint32_t w;
            memcpy(&w, m + o, 4);
            if (w == col[c]) {
                lo = cnt ? lo : o;
                hi = o;
                cnt++;
            }
        }
        if (cnt) {
            O2N_INFO("NVN self-test:   0x%08x: %u word(s), %+d to %+d of the volume's start "
                     "(%u bytes)",
                     col[c], cnt, (int)(lo - SLICE_TEX), (int)(hi - SLICE_TEX), vol_size);
        } else {
            O2N_INFO("NVN self-test:   0x%08x: nowhere in the pool", col[c]);
        }
    }
    return bad;
}

typedef void (*SliceReadFn)(const void *, const void *, const NvnCopyRegion *, void *);
typedef void (*SliceFinishFn)(void *);

/* Reads the volume back into px and checks every texel of every slice
   against want[z]; logs the first texel of each slice. When a texel is off
   it waits for the queue to finish and 100 ms more and reads again, so a
   write that lands late shows as late. Returns whether the first read was
   right; *late: whether only the second was; *at: the first texel off in
   the last read. */
static bool slice_read(SliceReadFn rd, SliceFinishFn fin, void *queue, const void *tex,
                       uint32_t *px, const char *when, const uint32_t *want, bool *late,
                       uint32_t *at)
{
    const NvnCopyRegion all = {0, 0, 0, SLICE_W, SLICE_W, SLICE_D};
    const uint32_t ss = SLICE_W * SLICE_W;
    *late = false;
    memset(px, 0, ss * SLICE_D * sizeof(*px));
    rd(tex, NULL, &all, px);
    bool ok = slice_check(px, SLICE_W, SLICE_W, SLICE_D, want, want, 0, 0, 0, 0, 0, at);
    O2N_INFO("NVN self-test: 3D slices after %s: 0x%08x 0x%08x 0x%08x 0x%08x%s", when, px[0],
             px[ss], px[2 * ss], px[3 * ss], ok ? " (right)" : "");
    if (ok) {
        return true;
    }
    O2N_INFO("NVN self-test:   wanted 0x%08x 0x%08x 0x%08x 0x%08x; texel %u (slice %u) is off",
             want[0], want[1], want[2], want[3], *at, *at / ss);
    fin(queue);
    svcSleepThread(100000000ull);
    memset(px, 0, ss * SLICE_D * sizeof(*px));
    rd(tex, NULL, &all, px);
    *late = slice_check(px, SLICE_W, SLICE_W, SLICE_D, want, want, 0, 0, 0, 0, 0, at);
    O2N_INFO("NVN self-test:   read again after the queue finished and 100 ms: 0x%08x 0x%08x "
             "0x%08x 0x%08x (%s)",
             px[0], px[ss], px[2 * ss], px[3 * ss],
             *late ? "right now: the write landed late" : "still off");
    return false;
}

typedef struct {
    NvnProg prog;
    DkMemBlock code;
} DispTestProgram;

static uint32_t disp_test_setup(void *ctx)
{
    DispTestProgram *test = ctx;
    if (!test) {
        return 1;
    }
    NvnCall block = {.op = NC_PROG_BLOCK};
    if (!g_nvn.prog[0] && (o2n_nvn_service(&block) || block.result)) {
        return 1;
    }
    NvnProgHost *slots = g_nvn.prog[0];
    if (!slots) {
        return 1;
    }
    uint32_t i = 0;
    while (i < NVN_PROG_BLOCK && __atomic_load_n(&slots[i].used, __ATOMIC_ACQUIRE)) {
        i++;
    }
    if (i == NVN_PROG_BLOCK) {
        return 1;
    }
    uint32_t slot = i + 1;
    NvnProgHost *p = &slots[i];
    memset(p, 0, sizeof(*p));
    uint64_t identity = o2n_nvn_program_identity();
    __atomic_store_n(&p->identity, identity, __ATOMIC_RELAXED);
    __atomic_store_n(&p->used, 1, __ATOMIC_RELEASE);
    test->prog = (NvnProg){.magic = NVN_PROG_MAGIC, .slot = slot, .identity = identity};
    static const uint8_t *const data[] = {upscale_vsh_dksh, benchconst_fsh_dksh};
    const uint32_t lengths[] = {upscale_vsh_dksh_size, benchconst_fsh_dksh_size};
    uint32_t header[2][4], offsets[2], size = 0;
    for (uint32_t i = 0; i < 2; i++) {
        if (lengths[i] < sizeof(header[i])) {
            return 1;
        }
        memcpy(header[i], data[i], sizeof(header[i]));
        if (header[i][0] != 0x48534B44u ||
            (uint64_t)header[i][2] + header[i][3] > lengths[i] || !header[i][3]) {
            return 1;
        }
        offsets[i] = size;
        size += (header[i][3] + DK_SHADER_CODE_ALIGNMENT - 1) & ~(DK_SHADER_CODE_ALIGNMENT - 1);
    }
    size += DK_SHADER_CODE_UNUSABLE_SIZE;
    size = (size + DK_MEMBLOCK_ALIGNMENT - 1) & ~(DK_MEMBLOCK_ALIGNMENT - 1);
    DkMemBlockMaker mm;
    dkMemBlockMakerDefaults(&mm, g_nvn.dev, size);
    mm.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached | DkMemBlockFlags_Code;
    test->code = o2n_nvn_memblock(&mm);
    if (!test->code) {
        return 1;
    }
    uint8_t *code = dkMemBlockGetCpuAddr(test->code);
    if (!code) {
        return 1;
    }
    for (uint32_t i = 0; i < 2; i++) {
        NvnShader *shader = calloc(1, sizeof(*shader));
        if (!shader) {
            return 1;
        }
        p->sh[p->n++] = shader;
        shader->dk_stage = i == 0 ? DkStage_Vertex : DkStage_Fragment;
        p->stage_index[shader->dk_stage] = (uint8_t)(i + 1);
        memcpy(code + offsets[i], data[i] + header[i][2], header[i][3]);
        DkShaderMaker sm;
        dkShaderMakerDefaults(&sm, test->code, offsets[i]);
        sm.control = data[i];
        dkShaderInitialize(&shader->shader, &sm);
        if (!dkShaderIsValid(&shader->shader)) {
            return 1;
        }
    }
    p->dk_mask = DkStageFlag_Vertex | DkStageFlag_Fragment;
    p->generation = identity;
    p->state = 1;
    return 0;
}

static uint32_t disp_test_free(void *ctx)
{
    DispTestProgram *test = ctx;
    if (test && test->code) {
        dkMemBlockDestroy(test->code);
        test->code = NULL;
    }
    return 0;
}

/* RGBA8 conversion can round fractional shader output either way.
   Promotion itself must preserve the exact bytes the draw produced. */
static bool disp_test_draw_color(uint32_t pixel)
{
    const uint32_t expected = 0xFFBF8040;
    if ((pixel >> 24) != 0xFF) {
        return false;
    }
    for (uint32_t shift = 0; shift < 24; shift += 8) {
        int delta = (int)((pixel >> shift) & 0xFF) - (int)((expected >> shift) & 0xFF);
        if (delta < -1 || delta > 1) {
            return false;
        }
    }
    return true;
}

static bool disp_slim_test(void *dev, void *queue, void *sync, void *pool, uint8_t *mem,
                           const char **step, uint32_t *got)
{
    FN(nvnMemoryPoolBuilderSetDefaults, void, void *);
    FN(nvnMemoryPoolBuilderSetDevice, void, void *, void *);
    FN(nvnMemoryPoolBuilderSetFlags, void, void *, int);
    FN(nvnMemoryPoolBuilderSetStorage, void, void *, void *, size_t);
    FN(nvnMemoryPoolInitialize, bool, void *, const void *);
    FN(nvnMemoryPoolFinalize, void, void *);
    FN(nvnMemoryPoolGetBufferAddress, uint64_t, const void *);
    FN(nvnMemoryPoolInvalidateMappedRange, void, void *, int64_t, size_t);
    FN(nvnTextureBuilderSetDefaults, void, void *);
    FN(nvnTextureBuilderSetDevice, void, void *, void *);
    FN(nvnTextureBuilderSetFlags, void, void *, int);
    FN(nvnTextureBuilderSetFormat, void, void *, int);
    FN(nvnTextureBuilderSetSize2D, void, void *, int, int);
    FN(nvnTextureBuilderSetStorage, void, void *, const void *, int64_t);
    FN(nvnTextureInitialize, bool, void *, const void *);
    FN(nvnTextureFinalize, void, void *);
    FN(nvnQueueSubmitCommands, void, void *, int, const uint64_t *);
    FN(nvnQueueFenceSync, void, void *, void *, int, int);
    FN(nvnQueueFlush, void, void *);
    FN(nvnQueueFinish, void, void *);
    FN(nvnSyncWait, int, const void *, uint64_t);
    FN(nvnCommandBufferInitialize, bool, void *, void *);
    FN(nvnCommandBufferFinalize, void, void *);
    FN(nvnCommandBufferAddCommandMemory, void, void *, const void *, int64_t, size_t);
    FN(nvnCommandBufferAddControlMemory, void, void *, void *, size_t);
    FN(nvnCommandBufferBeginRecording, void, void *);
    FN(nvnCommandBufferEndRecording, uint64_t, void *);
    FN(nvnCommandBufferSetRenderTargets, void, void *, int, const void *const *,
       const void *const *, const void *, const void *);
    FN(nvnCommandBufferSetViewport, void, void *, int, int, int, int);
    FN(nvnCommandBufferSetScissor, void, void *, int, int, int, int);
    FN(nvnCommandBufferClearColor, void, void *, int, const float *, int);
    FN(nvnCommandBufferBindProgram, void, void *, const NvnProg *, int);
    FN(nvnCommandBufferDrawArrays, void, void *, int, int, int);
    FN(nvnCommandBufferBarrier, void, void *, int);
    FN(nvnCommandBufferCopyTextureToBuffer, void, void *, const void *, const void *,
       const NvnCopyRegion *, uint64_t, int);
    FN(nvnProgramFinalize, void, NvnProg *);

    enum { WIDTH = 3840, HEIGHT = 2160, STORAGE = 34u << 20 };
    static Blob poolb, texb, cmd;
    NvnPool gpu_pool = {0};
    NvnTex tex = {0};
    DispTestProgram program = {0};
    bool have_pool = false, have_tex = false, have_cmd = false, ok = false;
    *step = "storage";
    void *storage = o2n_gpu_arena_alloc(0x10000, STORAGE);
    if (!storage) {
        *step = NULL; /* Skipped, no failure to report. */
        return false;
    }
    *step = "control memory";
    void *ctl = malloc(CTL_SIZE);
    uint32_t errors = o2n_nvn_dk_errors();
    if (!ctl) {
        goto out;
    }
    nvnMemoryPoolBuilderSetDefaults(&poolb);
    nvnMemoryPoolBuilderSetDevice(&poolb, dev);
    nvnMemoryPoolBuilderSetFlags(&poolb, NVN_POOL_CPU_NO_ACCESS | NVN_POOL_GPU_CACHED);
    nvnMemoryPoolBuilderSetStorage(&poolb, storage, STORAGE);
    *step = "pool init";
    if (!(have_pool = nvnMemoryPoolInitialize(&gpu_pool, &poolb))) {
        goto out;
    }
    nvnTextureBuilderSetDefaults(&texb);
    nvnTextureBuilderSetDevice(&texb, dev);
    nvnTextureBuilderSetFlags(&texb, NVN_TEX_DISPLAY);
    nvnTextureBuilderSetFormat(&texb, NVN_FORMAT_RGBA8);
    nvnTextureBuilderSetSize2D(&texb, WIDTH, HEIGHT);
    nvnTextureBuilderSetStorage(&texb, &gpu_pool, 0);
    uint32_t output = g_o2n_gfx.docked_output;
    g_o2n_gfx.docked_output = 720;
    have_tex = nvnTextureInitialize(&tex, &texb);
    g_o2n_gfx.docked_output = output;
    NvnTexHost *h = have_tex ? nvn_tex_host(tex.slot) : NULL;
    const NvnPoolHost *ph = &g_nvn.pools[gpu_pool.slot - 1];
    *step = "slim allocation";
    *got = (uint32_t)ph->range_bytes;
    if (!h || !h->ok || !h->disp_slim || h->disp_w != 1280 || h->disp_h != 720 ||
        h->width != WIDTH || h->height != HEIGHT || h->bytes < (31u << 20) ||
        !ph->range_bytes || ph->range_bytes >= (8u << 20)) {
        goto out;
    }
    *step = "draw program";
    if (o2n_gfx_run(disp_test_setup, &program, NVN_RPC_MS) ||
        !(have_cmd = nvnCommandBufferInitialize(&cmd, dev))) {
        goto out;
    }
    nvnCommandBufferAddControlMemory(&cmd, ctl, CTL_SIZE);
    VpRec rec = {queue, sync, pool, &cmd, mem, 0, nvnCommandBufferAddCommandMemory,
                 nvnCommandBufferBeginRecording, nvnCommandBufferEndRecording,
                 nvnQueueSubmitCommands, nvnQueueFenceSync, nvnQueueFlush, nvnSyncWait,
                 nvnMemoryPoolInvalidateMappedRange};
    uint64_t rb = nvnMemoryPoolGetBufferAddress(pool) + VP_RB_OFF;
    const void *targets[] = {&tex};
    const float red[] = {1, 0, 0, 1};
    const NvnCopyRegion inside = {1279, 719, 0, 1, 1, 1}, outside = {2000, 1100, 0, 1, 1, 1};
    const uint32_t cleared = 0xFF0000FF;

    *step = "full clear, slim draw and copy";
    vp_begin(&rec);
    nvnCommandBufferSetRenderTargets(&cmd, 1, targets, NULL, NULL, NULL);
    nvnCommandBufferSetScissor(&cmd, 0, 0, WIDTH, HEIGHT);
    nvnCommandBufferClearColor(&cmd, 0, red, 0xF);
    nvnCommandBufferSetViewport(&cmd, 0, 0, 1280, 720);
    nvnCommandBufferBindProgram(&cmd, &program.prog, (1u << NVN_STAGE_VERTEX) |
                                                     (1u << NVN_STAGE_FRAGMENT));
    nvnCommandBufferDrawArrays(&cmd, DkPrimitive_Triangles, 0, 3);
    nvnCommandBufferBarrier(&cmd, NVN_BARRIER_ORDER_INDIRECT_DATA | NVN_BARRIER_INVALIDATE_L2_CACHE);
    nvnCommandBufferCopyTextureToBuffer(&cmd, &tex, NULL, &inside, rb, 0);
    if (!vp_run(&rec, 0, 0, 0, 0, 0, got) || !disp_test_draw_color(*got) ||
        !h->disp_slim || errors != o2n_nvn_dk_errors()) {
        goto out;
    }
    uint32_t drawn = *got;

    *step = "deferred clear after promotion";
    vp_begin(&rec);
    nvnCommandBufferCopyTextureToBuffer(&cmd, &tex, NULL, &outside, rb, 0);
    nvnCommandBufferCopyTextureToBuffer(&cmd, &tex, NULL, &inside, rb + 0x100, 0);
    if (!vp_run(&rec, 0, 4, cleared, 0, UINT32_MAX, got)) {
        goto out;
    }
    *step = "draw preservation after promotion";
    memcpy(got, mem + VP_RB_OFF + 0x100, sizeof(*got));
    if (*got != drawn) {
        goto out;
    }
    *step = "full allocation after promotion";
    *got = ph->nranges;
    ok = !h->disp_slim && h->ok && h->ibytes == h->bytes && ph->nranges == 1 &&
         ph->range_bytes >= h->ibytes && errors == o2n_nvn_dk_errors();
out:
    if (have_cmd) {
        nvnQueueFinish(queue);
        nvnCommandBufferFinalize(&cmd);
    }
    if (program.prog.slot) {
        nvnProgramFinalize(&program.prog);
    }
    if (program.code) {
        (void)o2n_gfx_run(disp_test_free, &program, NVN_RPC_MS);
    }
    if (have_tex) {
        nvnTextureFinalize(&tex);
    }
    if (have_pool) {
        nvnMemoryPoolFinalize(&gpu_pool);
    }
    free(ctl);
    o2n_gpu_arena_free(storage);
    o2n_gpu_arena_trim();
    return ok;
}

static bool slice_test(void *dev, void *queue, void *sync, void *pool, uint8_t *mem,
                       const char **step, uint32_t *got)
{
    FN(nvnMemoryPoolBuilderSetDefaults, void, void *);
    FN(nvnMemoryPoolBuilderSetDevice, void, void *, void *);
    FN(nvnMemoryPoolBuilderSetFlags, void, void *, int);
    FN(nvnMemoryPoolBuilderSetStorage, void, void *, void *, size_t);
    FN(nvnMemoryPoolInitialize, bool, void *, const void *);
    FN(nvnMemoryPoolFinalize, void, void *);
    FN(nvnMemoryPoolInvalidateMappedRange, void, void *, int64_t, size_t);
    FN(nvnQueueSubmitCommands, void, void *, int, const uint64_t *);
    FN(nvnQueueFenceSync, void, void *, void *, int, int);
    FN(nvnQueueFinish, void, void *);
    FN(nvnQueueFlush, void, void *);
    FN(nvnSyncWait, int, const void *, uint64_t);
    FN(nvnCommandBufferInitialize, bool, void *, void *);
    FN(nvnCommandBufferFinalize, void, void *);
    FN(nvnCommandBufferAddCommandMemory, void, void *, const void *, int64_t, size_t);
    FN(nvnCommandBufferAddControlMemory, void, void *, void *, size_t);
    FN(nvnCommandBufferBeginRecording, void, void *);
    FN(nvnCommandBufferEndRecording, uint64_t, void *);
    FN(nvnCommandBufferClearTexture, void, void *, const void *, const void *,
       const NvnCopyRegion *, const float *, int);
    FN(nvnTextureBuilderSetDefaults, void, void *);
    FN(nvnTextureBuilderSetDevice, void, void *, void *);
    FN(nvnTextureBuilderSetTarget, void, void *, int);
    FN(nvnTextureBuilderSetFormat, void, void *, int);
    FN(nvnTextureBuilderSetSize2D, void, void *, int, int);
    FN(nvnTextureBuilderSetSize3D, void, void *, int, int, int);
    FN(nvnTextureBuilderSetStorage, void, void *, const void *, int64_t);
    FN(nvnTextureBuilderGetStorageSize, size_t, const void *);
    FN(nvnCommandBufferCopyTextureToTexture, void, void *, const void *, const void *,
       const NvnCopyRegion *, const void *, const void *, const NvnCopyRegion *, int);
    FN(nvnTextureInitialize, bool, void *, const void *);
    FN(nvnTextureFinalize, void, void *);
    FN(nvnTextureViewSetDefaults, void, void *);
    FN(nvnTextureViewSetLayers, void, void *, int, int);
    FN(nvnTextureWriteTexels, void, const void *, const void *, const NvnCopyRegion *,
       const void *);
    FN(nvnTextureReadTexels, void, const void *, const void *, const NvnCopyRegion *, void *);
    FN(nvnCommandBufferSetRenderTargets, void, void *, int, const void *const *,
       const void *const *, const void *, const void *);
    FN(nvnCommandBufferClearColor, void, void *, int, const float *, int);

    static Blob poolb, spool, tb, fb, tex, flat, cmd, view;
    static uint32_t px[SLICE_W * SLICE_W * SLICE_D], before[SLICE_W * SLICE_W * SLICE_D];
    /* RGBA8 words: red in the low byte. s1: slice 1's start with red. */
    const uint32_t red = 0xFF0000FFu, s1 = 0xFF40FFFFu;
    uint32_t start[SLICE_D], want[SLICE_D];
    for (uint32_t z = 0; z < SLICE_D; z++) {
        start[z] = 0xFF00FF00u | (z * 0x40u) << 16;
    }
    want[0] = start[0];
    want[1] = s1;
    want[2] = want[3] = red;
    const float rgba[4] = {1.0f, 0.0f, 0.0f, 1.0f};
    bool ok = false, have_pool = false, have_tex = false, have_flat = false, have_cmd = false;
    uint32_t at = 0;
    int32_t moved = 0;
    uint8_t *sm = memalign(0x10000, SLICE_POOL);
    void *ctl = malloc(CTL_SIZE);
    *got = 0;
    *step = "memory";
    if (!sm || !ctl) {
        goto out;
    }
    *step = "texture sizes";
    nvnTextureBuilderSetDefaults(&tb);
    nvnTextureBuilderSetDevice(&tb, dev);
    nvnTextureBuilderSetTarget(&tb, NVN_TARGET_3D);
    nvnTextureBuilderSetFormat(&tb, NVN_FORMAT_RGBA8);
    nvnTextureBuilderSetSize3D(&tb, SLICE_W, SLICE_W, SLICE_D);
    nvnTextureBuilderSetDefaults(&fb);
    nvnTextureBuilderSetDevice(&fb, dev);
    nvnTextureBuilderSetFormat(&fb, NVN_FORMAT_RGBA8);
    nvnTextureBuilderSetSize2D(&fb, SLICE_W, SLICE_W);
    size_t size = nvnTextureBuilderGetStorageSize(&tb), fsize = nvnTextureBuilderGetStorageSize(&fb);
    const uint32_t flat_end = ((uint32_t)fsize + 0xFFFFu) & ~0xFFFFu;
    if (!size || !fsize || flat_end > SLICE_TEX || SLICE_TEX + size > SLICE_POOL) {
        goto out;
    }
    /* The marker everywhere but the textures, written before the pool
       exists. */
    memset(sm, SLICE_MARK, SLICE_POOL);
    memset(sm, 0, flat_end);
    memset(sm + SLICE_TEX, 0, size);
    armDCacheFlush(sm, SLICE_POOL);
    *step = "pool";
    nvnMemoryPoolBuilderSetDefaults(&poolb);
    nvnMemoryPoolBuilderSetDevice(&poolb, dev);
    nvnMemoryPoolBuilderSetFlags(&poolb, NVN_POOL_CPU_CACHED | NVN_POOL_GPU_CACHED);
    nvnMemoryPoolBuilderSetStorage(&poolb, sm, SLICE_POOL);
    if (!(have_pool = nvnMemoryPoolInitialize(&spool, &poolb))) {
        goto out;
    }
    *step = "textures";
    nvnTextureBuilderSetStorage(&tb, &spool, SLICE_TEX);
    nvnTextureBuilderSetStorage(&fb, &spool, 0);
    if (!(have_tex = nvnTextureInitialize(&tex, &tb)) ||
        !(have_flat = nvnTextureInitialize(&flat, &fb))) {
        goto out;
    }
    for (uint32_t i = 0; i < SLICE_W * SLICE_W * SLICE_D; i++) {
        px[i] = start[i / (SLICE_W * SLICE_W)];
    }
    const NvnCopyRegion all = {0, 0, 0, SLICE_W, SLICE_W, SLICE_D};
    nvnTextureWriteTexels(&tex, NULL, &all, px);
    nvnMemoryPoolInvalidateMappedRange(&spool, 0, SLICE_POOL);
    slice_where("the texel write", sm, flat_end, (uint32_t)size, start, SLICE_D, &moved);
    *step = "command buffer";
    if (!(have_cmd = nvnCommandBufferInitialize(&cmd, dev))) {
        goto out;
    }
    nvnCommandBufferAddControlMemory(&cmd, ctl, CTL_SIZE);
    VpRec r = {queue,
               sync,
               pool,
               &cmd,
               mem,
               0,
               nvnCommandBufferAddCommandMemory,
               nvnCommandBufferBeginRecording,
               nvnCommandBufferEndRecording,
               nvnQueueSubmitCommands,
               nvnQueueFenceSync,
               nvnQueueFlush,
               nvnSyncWait,
               nvnMemoryPoolInvalidateMappedRange};
    nvnTextureViewSetDefaults(&view);
    nvnTextureViewSetLayers(&view, 2, 1);
    const NvnCopyRegion one = {0, 0, 0, SLICE_W, SLICE_W, 1};
    const NvnCopyRegion at1 = {0, 0, 1, SLICE_W, SLICE_W, 1};
    const NvnCopyRegion at3 = {0, 0, 3, SLICE_W, SLICE_W, 1};
    const uint32_t ss = SLICE_W * SLICE_W;
    const char *fail = NULL;
    uint32_t fail_got = 0;
    bool late = false;
#define SLICE_FAIL(what, val)                                                                      \
    do {                                                                                           \
        O2N_INFO("NVN self-test: 3D slices: \"%s\" failed (texel %u reads 0x%08x)", (what), at,    \
                 (val));                                                                           \
        if (!fail) {                                                                               \
            fail = (what);                                                                         \
            fail_got = (val);                                                                      \
        }                                                                                          \
    } while (0)
    /* Two clears of the 2D texture in one list (left half red, right half
       blue): whether the second ClearTexture of a list lands on a plain
       texture too. */
    *step = "two clears of a 2D texture";
    {
        const float blue[4] = {0.0f, 0.0f, 1.0f, 1.0f};
        const uint32_t fr[1] = {red}, fbl[1] = {0xFFFF0000u};
        const NvnCopyRegion lh = {0, 0, 0, SLICE_W / 2, SLICE_W, 1};
        const NvnCopyRegion rh = {SLICE_W / 2, 0, 0, SLICE_W / 2, SLICE_W, 1};
        const NvnCopyRegion fl8 = {0, 0, 0, SLICE_W, SLICE_W, 1};
        vp_begin(&r);
        nvnCommandBufferClearTexture(&cmd, &flat, NULL, &lh, rgba, 0xF);
        nvnCommandBufferClearTexture(&cmd, &flat, NULL, &rh, blue, 0xF);
        if (!vp_run(&r, 0, 0, 0, 0, 0, got)) {
            goto out;
        }
        memset(px, 0, sizeof(px));
        nvnTextureReadTexels(&flat, NULL, &fl8, px);
        bool two = slice_check(px, SLICE_W, SLICE_W, 1, fbl, fr, SLICE_W / 2, 0, SLICE_W, SLICE_W,
                               0, &at);
        O2N_INFO("NVN self-test: two clears of a 2D texture in one list: left 0x%08x, right "
                 "0x%08x (%s)",
                 px[0], px[SLICE_W - 1], two ? "both landed" : "want 0xff0000ff, 0xffff0000");
        if (!two) {
            SLICE_FAIL("the second of two clears of a 2D texture in one list", px[at]);
        }
    }
    /* Slice 3 alone: the first and only clear of its list. */
    *step = "clear of slice 3";
    vp_begin(&r);
    nvnCommandBufferClearTexture(&cmd, &tex, NULL, &at3, rgba, 0xF);
    if (!vp_run(&r, 0, 0, 0, 0, 0, got)) {
        goto out;
    }
    const uint32_t want3[SLICE_D] = {start[0], start[1], start[2], red};
    if (!slice_read(nvnTextureReadTexels, nvnQueueFinish, queue, &tex, px,
                    "the clear of slice 3 alone (the region's z)", want3, &late, &at)) {
        SLICE_FAIL(late ? "slice 3 cleared alone (read right only after a wait)"
                        : "slice 3 cleared alone (the region's z)",
                   px[at]);
    }
    /* Slice 1's red channel, then slice 2 by the view, in one list. */
    *step = "clears of slices 1 and 2";
    vp_begin(&r);
    nvnCommandBufferClearTexture(&cmd, &tex, NULL, &at1, rgba, 0x1);
    nvnCommandBufferClearTexture(&cmd, &tex, &view, &one, rgba, 0xF);
    if (!vp_run(&r, 0, 0, 0, 0, 0, got)) {
        goto out;
    }
    if (!slice_read(nvnTextureReadTexels, nvnQueueFinish, queue, &tex, px,
                    "slice 1's red channel then slice 2 by the view, in one list", want, &late,
                    &at)) {
        static const char *const k_step[2][SLICE_D] = {
            {"slice 0 left as it was", "slice 1's red channel cleared (first in its list)",
             "slice 2 cleared by the view (second in its list)", "slice 3 kept its clear"},
            {"slice 0 left as it was (after a wait)",
             "slice 1's red channel cleared (read right only after a wait)",
             "slice 2 cleared by the view (read right only after a wait)",
             "slice 3 kept its clear (after a wait)"}};
        SLICE_FAIL(k_step[late][at / ss], px[at]);
    }
    /* The copies and blits take the slices as read: they are checked even
       when a clear went wrong. */
    uint32_t cur[SLICE_D];
    for (uint32_t z = 0; z < SLICE_D; z++) {
        cur[z] = px[z * ss];
    }
    {
        const uint32_t after[SLICE_D + 1] = {start[0], s1, red, start[2], start[3]};
        nvnMemoryPoolInvalidateMappedRange(&spool, 0, SLICE_POOL);
        if (slice_where("the clears", sm, flat_end, (uint32_t)size, after, SLICE_D + 1,
                        &moved)) {
            at = 0;
            SLICE_FAIL("memory around the texture left as it was (after the clears)",
                       (uint32_t)moved);
        }
    }
    /* Slice 1 copied into the 2D texture. */
    *step = "copy of slice 1 into a 2D texture";
    const NvnCopyRegion f8 = {0, 0, 0, SLICE_W, SLICE_W, 1};
    const uint32_t c1[1] = {cur[1]}, c3[1] = {cur[3]};
    vp_begin(&r);
    nvnCommandBufferCopyTextureToTexture(&cmd, &tex, NULL, &at1, &flat, NULL, &f8, 0);
    if (!vp_run(&r, 0, 0, 0, 0, 0, got)) {
        goto out;
    }
    memset(px, 0, sizeof(px));
    nvnTextureReadTexels(&flat, NULL, &f8, px);
    if (!slice_check(px, SLICE_W, SLICE_W, 1, c1, c1, 0, 0, 0, 0, 0, &at)) {
        SLICE_FAIL("copy of slice 1 into a 2D texture", px[at]);
    }
    /* Slice 3 blitted into the 2D texture's lower right 4x4. */
    *step = "blit of slice 3 into a 2D texture";
    const uint32_t ul[1] = {px[0]};
    const NvnCopyRegion f4 = {SLICE_W / 2, SLICE_W / 2, 0, SLICE_W / 2, SLICE_W / 2, 1};
    vp_begin(&r);
    nvnCommandBufferCopyTextureToTexture(&cmd, &tex, NULL, &at3, &flat, NULL, &f4, 0);
    if (!vp_run(&r, 0, 0, 0, 0, 0, got)) {
        goto out;
    }
    memset(px, 0, sizeof(px));
    nvnTextureReadTexels(&flat, NULL, &f8, px);
    if (!slice_check(px, SLICE_W, SLICE_W, 1, c3, ul, SLICE_W / 2, SLICE_W / 2, SLICE_W, SLICE_W,
                     0, &at)) {
        SLICE_FAIL("blit of slice 3 into a 2D texture", px[at]);
    }
    /* The 2D texture's upper left 4x4 blitted into the upper left 2x2 of
       slice 2. */
    *step = "blit into slice 2";
    const NvnCopyRegion ul4 = {0, 0, 0, SLICE_W / 2, SLICE_W / 2, 1};
    const NvnCopyRegion s2q = {0, 0, 2, SLICE_W / 4, SLICE_W / 4, 1};
    const uint32_t in2[SLICE_D] = {0, 0, px[0], 0};
    vp_begin(&r);
    nvnCommandBufferCopyTextureToTexture(&cmd, &flat, NULL, &ul4, &tex, NULL, &s2q, 0);
    if (!vp_run(&r, 0, 0, 0, 0, 0, got)) {
        goto out;
    }
    memset(px, 0, sizeof(px));
    nvnTextureReadTexels(&tex, NULL, &all, px);
    if (!slice_check(px, SLICE_W, SLICE_W, SLICE_D, in2, cur, 0, 0, SLICE_W / 4, SLICE_W / 4, 2,
                     &at)) {
        SLICE_FAIL("blit into slice 2", px[at]);
    }
    {
        const uint32_t after[2] = {cur[1], cur[3]};
        nvnMemoryPoolInvalidateMappedRange(&spool, 0, SLICE_POOL);
        if (slice_where("the copies and blits", sm, flat_end, (uint32_t)size, after, 2, &moved)) {
            at = 0;
            SLICE_FAIL("memory around the texture left as it was (after the copies and blits)",
                       (uint32_t)moved);
        }
    }
    /* Slice 1 bound as the render target by a view (first layer 1, one
       layer) and cleared green through it (nvn_dk.c rt_bind: the target's
       base layer and layer count): slice 1 turns green, the others stay. */
    *step = "clear of slice 1 bound as a render target";
    memcpy(before, px, sizeof(before));
    nvnTextureViewSetLayers(&view, 1, 1);
    {
        const void *ct[1] = {&tex}, *cv[1] = {&view};
        const float green[4] = {0.0f, 1.0f, 0.0f, 1.0f};
        vp_begin(&r);
        nvnCommandBufferSetRenderTargets(&cmd, 1, ct, cv, NULL, NULL);
        nvnCommandBufferClearColor(&cmd, 0, green, 0xF);
        if (!vp_run(&r, 0, 0, 0, 0, 0, got)) {
            goto out;
        }
    }
    memset(px, 0, sizeof(px));
    nvnTextureReadTexels(&tex, NULL, &all, px);
    for (at = 0; at < SLICE_W * SLICE_W * SLICE_D; at++) {
        if (px[at] != (at / ss == 1 ? 0xFF00FF00u : before[at])) {
            SLICE_FAIL(at / ss == 1 ? "slice 1 cleared as a render target"
                                    : "the other slices left by a render target clear of slice 1",
                       px[at]);
            break;
        }
    }
#undef SLICE_FAIL
    if (fail) {
        *step = fail;
        *got = fail_got;
        goto out;
    }
    *step = "done";
    ok = true;
out:
    if (have_cmd) {
        nvnCommandBufferFinalize(&cmd);
    }
    if (have_flat) {
        nvnTextureFinalize(&flat);
    }
    if (have_tex) {
        nvnTextureFinalize(&tex);
    }
    if (have_pool) {
        nvnMemoryPoolFinalize(&spool);
    }
    free(sm);
    free(ctl);
    return ok;
}

/* The DLSS stand-in (nvn.c nvnCommandBufferEvaluateDlss) through the NVN2
   DLSS calls a title makes: an 8x8 picture, its top half red on the left
   and blue on the right, its bottom half the other way round, evaluated by
   a 2x network (method 0) onto a 16x16 output that held green, in RGBA8
   and in RG11B10F. GetOptimalSettings must answer 8x8; every output texel
   must be written (no green left), the outer columns must keep their
   colours away from the middle rows (so a flipped picture fails), and a
   column at the seam must hold some of both (the copy is filtered). With
   Bilinear + sharpening or FSR 1 for the scene (scene_upscale) the
   runtime's upscaler runs in place of the copy (nvn_dk.c dlss_upscale),
   with FXAA first under scene_fxaa (it blends the outer columns' texels
   beside the middle rows by about 5%, a quarter of which reaches the rows
   checked), and this checks it. In the self-test's pool, where nothing
   else is by then. */
#define DLSS_IN_OFF (128u << 10)
#define DLSS_OUT_OFF (192u << 10)
#define DLSS_IN_W 8
#define DLSS_OUT_W 16
typedef struct {
    uint32_t fmt, red, blue, green;
    uint8_t rs, rb, gs, gb, bs, bb; /* each channel's shift and bits */
    bool fl;                        /* small floats (5-bit exponent), not unorm */
} DlssFmt;
static const DlssFmt k_dlss_fmt[2] = {
    {NVN_FORMAT_RGBA8, 0xFF0000FFu, 0xFFFF0000u, 0xFF00FF00u, 0, 8, 8, 8, 16, 8, false},
    /* 1.0 is 0x3C0 in an 11-bit float, 0x1E0 in a 10-bit one */
    {0x3F, 0x3C0u, 0x1E0u << 22, 0x3C0u << 11, 0, 11, 11, 11, 22, 10, true},
};
static uint32_t dlss_ch(uint32_t c, uint32_t shift, uint32_t bits)
{
    return c >> shift & ((1u << bits) - 1);
}
/* A channel's value: an 8-bit unorm, or an unsigned small float (5-bit
   exponent, the rest mantissa). */
static float dlss_val(uint32_t c, uint32_t shift, uint32_t bits, bool fl)
{
    uint32_t v = dlss_ch(c, shift, bits);
    if (!fl) {
        return (float)v / (float)((1u << bits) - 1u);
    }
    uint32_t mb = bits - 5u, e = v >> mb, m = v & ((1u << mb) - 1u);
    float f = (float)m / (float)(1u << mb);
    return e ? ldexpf(1.0f + f, (int)e - 15) : ldexpf(f, -14);
}
static bool dlss_test(void *dev, void *queue, void *sync, void *pool, uint8_t *mem,
                      const DlssFmt *df, const char **step, uint32_t *got)
{
    FN(nvnMemoryPoolInvalidateMappedRange, void, void *, int64_t, size_t);
    FN(nvnQueueSubmitCommands, void, void *, int, const uint64_t *);
    FN(nvnQueueFenceSync, void, void *, void *, int, int);
    FN(nvnQueueFlush, void, void *);
    FN(nvnSyncWait, int, const void *, uint64_t);
    FN(nvnCommandBufferInitialize, bool, void *, void *);
    FN(nvnCommandBufferFinalize, void, void *);
    FN(nvnCommandBufferAddCommandMemory, void, void *, const void *, int64_t, size_t);
    FN(nvnCommandBufferAddControlMemory, void, void *, void *, size_t);
    FN(nvnCommandBufferBeginRecording, void, void *);
    FN(nvnCommandBufferEndRecording, uint64_t, void *);
    FN(nvnTextureBuilderSetDefaults, void, void *);
    FN(nvnTextureBuilderSetDevice, void, void *, void *);
    FN(nvnTextureBuilderSetFormat, void, void *, int);
    FN(nvnTextureBuilderSetSize2D, void, void *, int, int);
    FN(nvnTextureBuilderSetStorage, void, void *, const void *, int64_t);
    FN(nvnTextureInitialize, bool, void *, const void *);
    FN(nvnTextureFinalize, void, void *);
    FN(nvnTextureWriteTexels, void, const void *, const void *, const NvnCopyRegion *,
       const void *);
    FN(nvnTextureReadTexels, void, const void *, const void *, const NvnCopyRegion *, void *);
    FN(nvnDlssNetworkBuilderSetDefaults, void, void *);
    FN(nvnDlssNetworkBuilderSetDevice, void, void *, void *);
    FN(nvnDlssNetworkBuilderSetOutputResolution, void, void *, int, int);
    FN(nvnDlssNetworkBuilderSetMethod, void, void *, int);
    FN(nvnDlssNetworkBuilderGetOptimalSettings, bool, const void *, int *, int *, int *, int *,
       int *, int *, float *);
    FN(nvnDlssNetworkBuilderGetStorageSize, size_t, const void *);
    FN(nvnDlssNetworkBuilderSetStorage, void, void *, void *, size_t);
    FN(nvnDlssNetworkInitialize, bool, void *, const void *);
    FN(nvnDlssNetworkFinalize, void, void *);
    FN(nvnDlssParametersSetDefaults, void, void *);
    FN(nvnDlssParametersSetInputColor, void, void *, const void *, const void *);
    FN(nvnDlssParametersSetOutputColor, void, void *, const void *, const void *);
    FN(nvnDlssParametersSetInputSubrectangleSize, void, void *, int, int);
    FN(nvnCommandBufferEvaluateDlss, void, void *, const void *, const void *);

    static Blob tb, tin, tout, cmd;
    /* The sizes the game gives (nxnative): builder 0x108, network 0x800,
       parameters 128 bytes. */
    static _Alignas(16) uint8_t bld[0x108], net[0x800], par[128];
    static uint32_t pic[DLSS_IN_W * DLSS_IN_W], out[DLSS_OUT_W * DLSS_OUT_W];
    bool ok = false, have_in = false, have_out = false, have_net = false, have_cmd = false;
    void *ctl = malloc(CTL_SIZE), *store = NULL;
    *got = 0;
    *step = "memory";
    if (!ctl) {
        goto out;
    }
    *step = "textures";
    nvnTextureBuilderSetDefaults(&tb);
    nvnTextureBuilderSetDevice(&tb, dev);
    nvnTextureBuilderSetFormat(&tb, (int)df->fmt);
    nvnTextureBuilderSetSize2D(&tb, DLSS_IN_W, DLSS_IN_W);
    nvnTextureBuilderSetStorage(&tb, pool, DLSS_IN_OFF);
    if (!(have_in = nvnTextureInitialize(&tin, &tb))) {
        goto out;
    }
    nvnTextureBuilderSetSize2D(&tb, DLSS_OUT_W, DLSS_OUT_W);
    nvnTextureBuilderSetStorage(&tb, pool, DLSS_OUT_OFF);
    if (!(have_out = nvnTextureInitialize(&tout, &tb))) {
        goto out;
    }
    for (uint32_t i = 0; i < DLSS_IN_W * DLSS_IN_W; i++) {
        bool left = (i % DLSS_IN_W) < DLSS_IN_W / 2, top = i / DLSS_IN_W < DLSS_IN_W / 2;
        pic[i] = left == top ? df->red : df->blue;
    }
    for (uint32_t i = 0; i < DLSS_OUT_W * DLSS_OUT_W; i++) {
        out[i] = df->green;
    }
    const NvnCopyRegion rin = {0, 0, 0, DLSS_IN_W, DLSS_IN_W, 1};
    const NvnCopyRegion rout = {0, 0, 0, DLSS_OUT_W, DLSS_OUT_W, 1};
    nvnTextureWriteTexels(&tin, NULL, &rin, pic);
    nvnTextureWriteTexels(&tout, NULL, &rout, out);
    *step = "network";
    nvnDlssNetworkBuilderSetDefaults(bld);
    nvnDlssNetworkBuilderSetDevice(bld, dev);
    nvnDlssNetworkBuilderSetOutputResolution(bld, DLSS_OUT_W, DLSS_OUT_W);
    nvnDlssNetworkBuilderSetMethod(bld, 0);
    int ow = 0, oh = 0, minw = 0, minh = 0, maxw = 0, maxh = 0;
    float sharp = -1.0f;
    if (!nvnDlssNetworkBuilderGetOptimalSettings(bld, &ow, &oh, &minw, &minh, &maxw, &maxh,
                                                 &sharp) ||
        ow != DLSS_IN_W || oh != DLSS_IN_W || minw > ow || maxw < ow || minh > oh || maxh < oh) {
        *got = (uint32_t)ow << 16 | (uint32_t)oh;
        goto out;
    }
    size_t need = nvnDlssNetworkBuilderGetStorageSize(bld);
    store = need ? memalign(0x1000, need) : NULL;
    nvnDlssNetworkBuilderSetStorage(bld, store, need);
    if (!(have_net = nvnDlssNetworkInitialize(net, bld))) {
        goto out;
    }
    nvnDlssParametersSetDefaults(par);
    nvnDlssParametersSetInputColor(par, &tin, NULL);
    nvnDlssParametersSetOutputColor(par, &tout, NULL);
    nvnDlssParametersSetInputSubrectangleSize(par, DLSS_IN_W, DLSS_IN_W);
    *step = "command buffer";
    if (!(have_cmd = nvnCommandBufferInitialize(&cmd, dev))) {
        goto out;
    }
    nvnCommandBufferAddControlMemory(&cmd, ctl, CTL_SIZE);
    VpRec r = {queue,
               sync,
               pool,
               &cmd,
               mem,
               0,
               nvnCommandBufferAddCommandMemory,
               nvnCommandBufferBeginRecording,
               nvnCommandBufferEndRecording,
               nvnQueueSubmitCommands,
               nvnQueueFenceSync,
               nvnQueueFlush,
               nvnSyncWait,
               nvnMemoryPoolInvalidateMappedRange};
    *step = "evaluation";
    vp_begin(&r);
    nvnCommandBufferEvaluateDlss(&cmd, net, par);
    if (!vp_run(&r, 0, 0, 0, 0, 0, got)) {
        goto out;
    }
    memset(out, 0, sizeof(out));
    nvnTextureReadTexels(&tout, NULL, &rout, out);
    /* Channel values as stored (an 8-bit unorm, or a positive float's bits,
       which order as the values do). */
    const uint32_t rmax = dlss_ch(df->red, df->rs, df->rb);
    const uint32_t bmax = dlss_ch(df->blue, df->bs, df->bb);
    *step = "every output texel written";
    for (uint32_t i = 0; i < DLSS_OUT_W * DLSS_OUT_W; i++) {
        uint32_t c = out[i];
        if (dlss_ch(c, df->gs, df->gb) || !(dlss_ch(c, df->rs, df->rb) | dlss_ch(c, df->bs, df->bb))) {
            *got = c;
            goto out;
        }
    }
    *step = "red and blue at the edges, top and bottom the other way round";
    for (uint32_t y = 0; y < DLSS_OUT_W; y++) {
        if (y >= DLSS_OUT_W / 2 - 2 && y < DLSS_OUT_W / 2 + 2) {
            continue; /* the rows the filter mixes */
        }
        uint32_t a = out[y * DLSS_OUT_W], b = out[y * DLSS_OUT_W + DLSS_OUT_W - 1];
        if (y >= DLSS_OUT_W / 2) {
            uint32_t t = a; /* the bottom half: blue on the left */
            a = b;
            b = t;
        }
        /* By value, within 1/16 of the colour (a float's bits would allow
           next to nothing of the other colour, and the filter and FXAA
           leave a little of it a few texels from the seam). */
        if (dlss_val(a, df->rs, df->rb, df->fl) < 15.0f / 16.0f ||
            dlss_val(a, df->bs, df->bb, df->fl) > 1.0f / 16.0f) {
            *got = a;
            goto out;
        }
        if (dlss_val(b, df->bs, df->bb, df->fl) < 15.0f / 16.0f ||
            dlss_val(b, df->rs, df->rb, df->fl) > 1.0f / 16.0f) {
            *got = b;
            goto out;
        }
    }
    *step = "red and blue mixed at the seam (filtered)";
    bool blend = false;
    for (uint32_t x = DLSS_OUT_W / 2 - 2; x <= DLSS_OUT_W / 2 + 1 && !blend; x++) {
        uint32_t c = out[(DLSS_OUT_W / 4) * DLSS_OUT_W + x];
        uint32_t cr = dlss_ch(c, df->rs, df->rb), cb = dlss_ch(c, df->bs, df->bb);
        blend = cr > 0 && cr < rmax && cb > 0 && cb < bmax;
    }
    if (!blend) {
        *got = out[(DLSS_OUT_W / 4) * DLSS_OUT_W + DLSS_OUT_W / 2 - 1];
        goto out;
    }
    *step = "done";
    ok = true;
out:
    if (have_net) {
        nvnDlssNetworkFinalize(net);
    }
    if (have_cmd) {
        nvnCommandBufferFinalize(&cmd);
    }
    if (have_out) {
        nvnTextureFinalize(&tout);
    }
    if (have_in) {
        nvnTextureFinalize(&tin);
    }
    free(store);
    free(ctl);
    return ok;
}

static bool run(uint32_t *pixel, bool layers_only)
{
    FN(nvnDeviceBuilderSetDefaults, void, void *);
    FN(nvnDeviceInitialize, bool, void *, const void *);
    FN(nvnDeviceFinalize, void, void *);
    FN(nvnMemoryPoolBuilderSetDefaults, void, void *);
    FN(nvnMemoryPoolBuilderSetDevice, void, void *, void *);
    FN(nvnMemoryPoolBuilderSetFlags, void, void *, int);
    FN(nvnMemoryPoolBuilderSetStorage, void, void *, void *, size_t);
    FN(nvnMemoryPoolInitialize, bool, void *, const void *);
    FN(nvnMemoryPoolFinalize, void, void *);
    FN(nvnMemoryPoolInvalidateMappedRange, void, void *, int64_t, size_t);
    FN(nvnQueueBuilderSetDefaults, void, void *);
    FN(nvnQueueBuilderSetDevice, void, void *, void *);
    FN(nvnQueueInitialize, bool, void *, const void *);
    FN(nvnQueueFinalize, void, void *);
    FN(nvnQueueSubmitCommands, void, void *, int, const uint64_t *);
    FN(nvnQueueFenceSync, void, void *, void *, int, int);
    FN(nvnQueueFlush, void, void *);
    FN(nvnSyncInitialize, bool, void *, void *);
    FN(nvnSyncFinalize, void, void *);
    FN(nvnSyncWait, int, const void *, uint64_t);
    FN(nvnTextureBuilderSetDefaults, void, void *);
    FN(nvnTextureBuilderSetDevice, void, void *, void *);
    FN(nvnTextureBuilderSetFlags, void, void *, int);
    FN(nvnTextureBuilderSetFormat, void, void *, int);
    FN(nvnTextureBuilderSetSize2D, void, void *, int, int);
    FN(nvnTextureBuilderSetStride, void, void *, int64_t);
    FN(nvnTextureBuilderSetStorage, void, void *, const void *, int64_t);
    FN(nvnTextureBuilderGetStorageSize, size_t, const void *);
    FN(nvnTextureInitialize, bool, void *, const void *);
    FN(nvnTextureFinalize, void, void *);
    FN(nvnCommandBufferInitialize, bool, void *, void *);
    FN(nvnCommandBufferFinalize, void, void *);
    FN(nvnCommandBufferAddCommandMemory, void, void *, const void *, int64_t, size_t);
    FN(nvnCommandBufferAddControlMemory, void, void *, void *, size_t);
    FN(nvnCommandBufferBeginRecording, void, void *);
    FN(nvnCommandBufferEndRecording, uint64_t, void *);
    FN(nvnCommandBufferSetRenderTargets, void, void *, int, const void *const *,
       const void *const *, const void *, const void *);
    FN(nvnCommandBufferClearColor, void, void *, int, const float *, int);
    FN(nvnCommandBufferPushGraphicsConstants, void, O2nNvnCmd *, uint32_t, ptrdiff_t, size_t,
       const void *);
    FN(nvnCommandBufferPushComputeConstants, void, O2nNvnCmd *, uint32_t, ptrdiff_t, size_t,
       const void *);
    FN(nvnTextureWriteTexels, void, const void *, const void *, const NvnCopyRegion *,
       const void *);
    FN(nvnTextureReadTexels, void, const void *, const void *, const NvnCopyRegion *, void *);

    static Blob dev, devb, pool, poolb, queue, queueb, sync, tex, texb, cmd, tex2;
    bool ok = false, have_dev = false, have_pool = false, have_queue = false, have_sync = false,
         have_tex = false, have_cmd = false;
    uint8_t *mem = NULL;
    void *ctl = NULL;
    if (layers_only) {
        nvnDeviceBuilderSetDefaults(&devb);
        if ((have_dev = nvnDeviceInitialize(&dev, &devb))) {
            /* DeviceInitialize alone is lazy. No pool creates the device
               on this path, so create it explicitly before the probes. */
            NvnCall dc = {.op = NC_DEVICE, .a = {g_nvn.origin, g_nvn.depth}};
            NvnCall bc = {.op = NC_GPU_BENCH, .a = {1}};
            ok = !o2n_gfx_run(o2n_nvn_service, &dc, NVN_RPC_MS) && !dc.result &&
                 !o2n_gfx_run(o2n_nvn_service, &bc, CSTEST_RPC_MS) && !bc.result;
        }
        goto out;
    }
    mem = memalign(0x1000, POOL_SIZE);
    ctl = malloc(CTL_SIZE);
    if (!mem || !ctl) {
        O2N_ERR("NVN self-test: no memory");
        goto out;
    }
    memset(mem, 0, POOL_SIZE);
    armDCacheFlush(mem, POOL_SIZE);

    nvnDeviceBuilderSetDefaults(&devb);
    if (!(have_dev = nvnDeviceInitialize(&dev, &devb))) {
        goto out;
    }
    nvnMemoryPoolBuilderSetDefaults(&poolb);
    nvnMemoryPoolBuilderSetDevice(&poolb, &dev);
    nvnMemoryPoolBuilderSetFlags(&poolb, NVN_POOL_CPU_CACHED | NVN_POOL_GPU_CACHED);
    nvnMemoryPoolBuilderSetStorage(&poolb, mem, POOL_SIZE);
    if (!(have_pool = nvnMemoryPoolInitialize(&pool, &poolb))) {
        goto out;
    }
    nvnQueueBuilderSetDefaults(&queueb);
    nvnQueueBuilderSetDevice(&queueb, &dev);
    if (!(have_queue = nvnQueueInitialize(&queue, &queueb))) {
        goto out;
    }
    if (!(have_sync = nvnSyncInitialize(&sync, &dev))) {
        goto out;
    }

    nvnTextureBuilderSetDefaults(&texb);
    nvnTextureBuilderSetDevice(&texb, &dev);
    nvnTextureBuilderSetFlags(&texb, NVN_TEX_LINEAR_RENDER_TARGET);
    nvnTextureBuilderSetFormat(&texb, NVN_FORMAT_RGBA8);
    nvnTextureBuilderSetSize2D(&texb, TEX_W, TEX_H);
    nvnTextureBuilderSetStride(&texb, TEX_W * 4);
    nvnTextureBuilderSetStorage(&texb, &pool, 0);
    size_t need = nvnTextureBuilderGetStorageSize(&texb);
    O2N_INFO("NVN self-test: 64x64 linear RGBA8 render target needs 0x%lx bytes",
             (unsigned long)need);
    if (need > CMD_OFF) {
        goto out;
    }
    if (!(have_tex = nvnTextureInitialize(&tex, &texb))) {
        goto out;
    }
    if (!(have_cmd = nvnCommandBufferInitialize(&cmd, &dev))) {
        goto out;
    }
    nvnCommandBufferAddCommandMemory(&cmd, &pool, CMD_OFF, CMD_SIZE);
    nvnCommandBufferAddControlMemory(&cmd, ctl, CTL_SIZE);
    nvnCommandBufferBeginRecording(&cmd);
    const void *targets[1] = {&tex};
    nvnCommandBufferSetRenderTargets(&cmd, 1, targets, NULL, NULL, NULL);
    const float colour[4] = {1.0f, 0.5f, 0.25f, 1.0f};
    nvnCommandBufferClearColor(&cmd, 0, colour, 0xF);
    O2nNvnCmd *push_cmd = (void *)&cmd;
    uint8_t constants[] = {0x11, 0x22, 0x33, 0x44};
    nvnCommandBufferPushGraphicsConstants(push_cmd, 0, 5, sizeof(constants), constants);
    nvnCommandBufferPushComputeConstants(push_cmd, 0, O2N_PUSH_CONST_SIZE - sizeof(constants),
                                         sizeof(constants), constants);
    constants[0] = 0x55;
    nvnCommandBufferPushGraphicsConstants(push_cmd, 0, 7, 1, constants);
    uint64_t h = nvnCommandBufferEndRecording(&cmd);
    if (!h) {
        O2N_ERR("NVN self-test: the recording has no handle");
        goto out;
    }
    nvnQueueSubmitCommands(&queue, 1, &h);
    nvnQueueFenceSync(&queue, &sync, 0, 1);
    nvnQueueFlush(&queue);
    int wr = nvnSyncWait(&sync, 2000000000ull);
    nvnMemoryPoolInvalidateMappedRange(&pool, 0, TEX_W * 4);
    memcpy(pixel, mem, 4);
    O2N_INFO("NVN self-test: sync wait %d, pixel 0x%08x (expected about 0xff4080ff)", wr,
             *pixel);
    uint32_t r = *pixel & 0xFF, g = *pixel >> 8 & 0xFF, b = *pixel >> 16 & 0xFF, a = *pixel >> 24;
    ok = (wr == NVN_SYNC_ALREADY_SIGNALED || wr == NVN_SYNC_CONDITION_SATISFIED) && r == 0xFF &&
         a == 0xFF && (g == 0x7F || g == 0x80) && (b == 0x3F || b == 0x40);
    if (ok) {
        NvnQueue abi;
        memcpy(&abi, &queue, sizeof(abi));
        const NvnReplayState *rs = &g_nvn.queues[abi.slot - 1].rs;
        const uint8_t gfx[] = {0, 0x11, 0x22, 0x55, 0x44, 0, 0, 0};
        const uint8_t cs[] = {0, 0x11, 0x22, 0x33, 0x44};
        ok = rs->push_gfx_lo == 4 && rs->push_gfx_hi == 12 &&
             !memcmp(rs->push_gfx + 4, gfx, sizeof(gfx)) &&
             !memcmp(rs->push_cs + O2N_PUSH_CONST_SIZE - sizeof(cs), cs, sizeof(cs));
        if (!ok) {
            O2N_ERR("NVN self-test: push constant replay failed");
        }
    }
    {
        /* Texel write and read on a block-linear texture (tiled by a GPU copy,
           nvn_dk.c texels): a 16x16 RGBA8 pattern must come back unchanged,
           and the storage must not hold it in linear order. */
        nvnTextureBuilderSetFlags(&texb, 0);
        nvnTextureBuilderSetSize2D(&texb, TEXEL_W, TEXEL_W);
        nvnTextureBuilderSetStride(&texb, 0);
        nvnTextureBuilderSetStorage(&texb, &pool, TEXEL_OFF);
        static uint32_t pat[TEXEL_W * TEXEL_W], back[TEXEL_W * TEXEL_W];
        for (uint32_t i = 0; i < TEXEL_W * TEXEL_W; i++) {
            pat[i] = 0xFF000000u | i * 0x00010203u;
        }
        bool tok = false;
        const char *storage = "not checked";
        if (nvnTextureBuilderGetStorageSize(&texb) <= CMD_OFF - TEXEL_OFF &&
            nvnTextureInitialize(&tex2, &texb)) {
            const NvnCopyRegion rg = {0, 0, 0, TEXEL_W, TEXEL_W, 1};
            nvnTextureWriteTexels(&tex2, NULL, &rg, pat);
            nvnTextureReadTexels(&tex2, NULL, &rg, back);
            tok = memcmp(pat, back, sizeof(pat)) == 0;
            nvnMemoryPoolInvalidateMappedRange(&pool, TEXEL_OFF, sizeof(pat));
            bool zero = true;
            for (uint32_t i = 0; i < sizeof(pat) && zero; i++) {
                zero = mem[TEXEL_OFF + i] == 0;
            }
            storage = zero ? "not in memory yet (GPU cache)"
                      : memcmp(mem + TEXEL_OFF, pat, sizeof(pat)) ? "tiled"
                                                                  : "in linear order";
            nvnTextureFinalize(&tex2);
        }
        O2N_INFO("NVN self-test: block-linear texel write/read %s (texel 17 0x%08x, expected "
                 "0x%08x; storage %s)",
                 tok ? "ok" : "WRONG", back[17], pat[17], storage);
        ok = ok && tok;
    }
    /* The checks below whose verdict decides nothing run only with the
       Diagnostics setting; the ones that pick how games' memory and
       textures are served (virtual pools, memory given back, image
       mappings, depth textures off a page, levels left out) run on a cache miss. */
    if (!g_o2n_gfx.diagnostics) {
        O2N_INFO("NVN self-test: the checks that decide nothing run only with Diagnostics on");
    }
    if (g_o2n_gfx.diagnostics) {
        /* A render target finalized after a command buffer that clears it was
           recorded and before that command buffer is submitted: allowed on
           the console, where the command holds the texture's address. The
           clear must land (nvn_dk.c tex_fini). Its verdict is a log line; it
           does not fail the self-test. */
        static Blob tex3, cmd3;
        uint32_t px = 0;
        int w3 = -1;
        const char *why = "not run";
        void *ctl3 = malloc(CTL_SIZE);
        nvnTextureBuilderSetFlags(&texb, NVN_TEX_LINEAR_RENDER_TARGET);
        nvnTextureBuilderSetSize2D(&texb, TEX_W, TEX_H);
        nvnTextureBuilderSetStride(&texb, TEX_W * 4);
        nvnTextureBuilderSetStorage(&texb, &pool, FINI_TEX_OFF);
        if (!ctl3) {
            why = "no memory";
        } else if (nvnTextureBuilderGetStorageSize(&texb) > TEXEL_OFF - FINI_TEX_OFF ||
                   !nvnTextureInitialize(&tex3, &texb)) {
            why = "no texture";
        } else if (!nvnCommandBufferInitialize(&cmd3, &dev)) {
            nvnTextureFinalize(&tex3);
            why = "no command buffer";
        } else {
            nvnCommandBufferAddCommandMemory(&cmd3, &pool, FINI_CMD_OFF, FINI_CMD_SIZE);
            nvnCommandBufferAddControlMemory(&cmd3, ctl3, CTL_SIZE);
            nvnCommandBufferBeginRecording(&cmd3);
            const void *t3[1] = {&tex3};
            nvnCommandBufferSetRenderTargets(&cmd3, 1, t3, NULL, NULL, NULL);
            const float c3[4] = {0.25f, 1.0f, 0.5f, 1.0f};
            nvnCommandBufferClearColor(&cmd3, 0, c3, 0xF);
            uint64_t h3 = nvnCommandBufferEndRecording(&cmd3);
            nvnTextureFinalize(&tex3);
            if (h3) {
                nvnQueueSubmitCommands(&queue, 1, &h3);
                nvnQueueFenceSync(&queue, &sync, 0, 1);
                nvnQueueFlush(&queue);
                w3 = nvnSyncWait(&sync, 2000000000ull);
                nvnMemoryPoolInvalidateMappedRange(&pool, FINI_TEX_OFF, TEX_W * 4);
                memcpy(&px, mem + FINI_TEX_OFF, 4);
                uint32_t r3 = px & 0xFF, g3 = px >> 8 & 0xFF, b3 = px >> 16 & 0xFF,
                         a3 = px >> 24;
                bool sok = w3 == NVN_SYNC_ALREADY_SIGNALED || w3 == NVN_SYNC_CONDITION_SATISFIED;
                why = !sok ? "the sync did not pass"
                      : (r3 == 0x3F || r3 == 0x40) && g3 == 0xFF && (b3 == 0x7F || b3 == 0x80) &&
                              a3 == 0xFF
                          ? NULL
                          : "the clear did not land";
            } else {
                why = "the recording has no handle";
            }
            nvnCommandBufferFinalize(&cmd3);
        }
        free(ctl3);
        if (!why) {
            O2N_INFO("NVN self-test: a render target finalized between recording and submit is "
                     "still drawn (pixel 0x%08x)",
                     px);
        } else {
            O2N_ERR("NVN self-test: a render target finalized between recording and submit "
                    "FAILED: %s (sync wait %d, pixel 0x%08x, expected about 0xff80ff40)",
                    why, w3, px);
        }
    }
    if (g_o2n_gfx.diagnostics) {
        /* After the readback, so a guard failure cannot hide its result. The
           device is still up (the queue holds it). */
        O2N_INFO("NVN self-test: readback %s; now provoking one deko3d error to test the error "
                 "guard",
                 ok ? "ok" : "wrong");
        NvnCall gc = {.op = NC_GUARD_TEST};
        uint32_t grc = o2n_gfx_run(o2n_nvn_service, &gc, NVN_RPC_MS);
        bool gok = !grc && !gc.result;
        O2N_INFO("NVN self-test: deko3d error guard %s (0x%x / 0x%x)", gok ? "works" : "FAILED",
                 grc, gc.result);
        ok = ok && gok;
    }
    {
        /* Its verdict decides how games' virtual pools are served; it does
           not fail the self-test. */
        const char *step = "start", *rk_step = "not reached";
        uint32_t got = 0, rk_got = 0;
        bool rk_ok = false, alias_ok = false, dsame = false;
        uint32_t dgot = 0;
        g_nvn_vp_rekind = 3;
        bool vok = vpool_test(&dev, &queue, &sync, &pool, mem, &step, &got, &rk_ok, &rk_step,
                              &rk_got, &alias_ok, &dsame, &dgot);
        g_nvn_vp_mode = vok ? 1 : 2;
        g_nvn_vp_rekind = vok && rk_ok ? 1 : 2;
        if (vok) {
            O2N_INFO("NVN self-test: virtual memory pools work (GPU range, page map, remap, "
                     "texture in the pool, all read back by the GPU)");
            if (rk_ok) {
                O2N_INFO_LONG("NVN self-test: a depth texture in a virtual memory pool gets its page "
                         "kind in the pool's depth range and is read back by the GPU, %s the same "
                         "depth texture in a normal pool (first differing word 0x%08x); a colour "
                         "texture on the same page then reads %s",
                         dsame ? "exactly as" : "NOT as", dsame ? 0u : dgot,
                         alias_ok ? "the same" : "WRONG");
            } else {
                O2N_ERR("NVN self-test: a depth texture in a virtual memory pool FAILED at "
                        "\"%s\" (word 0x%08x); such pages keep the kind the game maps them with",
                        rk_step, rk_got);
            }
        } else {
            O2N_ERR("NVN self-test: virtual memory pools FAILED at \"%s\" (word 0x%08x); games' "
                    "virtual pools get memory only by aliasing a physical pool",
                    step, got);
        }
        g_nvn_gb_test = 2; /* not tested without virtual pools: off */
        if (vok) {
            g_nvn_gb_test = 3;
            const char *gstep = "start";
            uint32_t ggot = 0;
            bool gok = gb_test(&dev, &queue, &sync, &pool, mem, &gstep, &ggot);
            g_nvn_gb_test = gok ? 1 : 2;
            if (gok) {
                O2N_INFO("NVN self-test: memory given back from GPU-only pools works (zero pages "
                         "given back, a virtual pool's map waiting for its first use, a "
                         "texture's window mapped, a CPU touch mapped again, all read back by "
                         "the GPU)");
            } else {
                O2N_ERR("NVN self-test: memory given back from GPU-only pools FAILED at \"%s\" "
                        "(0x%x); games' pools keep all their memory mapped",
                        gstep, ggot);
            }
        }
        g_nvn_ximg_test = 3;
        const char *xstep = "start";
        uint32_t xgot = 0, xdgot = 0;
        bool xdsame = false;
        bool xok = ximg_test(&dev, &queue, &sync, &pool, mem, &xstep, &xgot, &xdsame, &xdgot);
        g_nvn_ximg_test = xok ? 1 : 2;
        if (xok) {
            O2N_INFO("NVN self-test: image mappings of the runtime's own work (\"%s\"; a colour "
                     "texture reads as in a normal pool, a depth texture %s, first differing "
                     "word 0x%08x)",
                     xstep, xdsame ? "too" : "differently", xdsame ? 0u : xdgot);
        } else {
            O2N_ERR("NVN self-test: image mappings of the runtime's own FAILED at \"%s\" "
                    "(0x%08x); textures on blocks without deko3d's image mappings are not drawn",
                    xstep, xgot);
        }
        /* Not tested (no image mappings of the runtime's own, or no depth
           kinds): 0, such textures stay off. */
        g_nvn_ximg_offpage = 0;
        if (xok && g_nvn_vp_rekind == 1) {
            g_nvn_ximg_offpage = 3;
            const char *ostep = "start";
            uint32_t ogot = 0;
            bool ook = ximg_offpage_test(&dev, &queue, &sync, &pool, mem, &ostep, &ogot);
            g_nvn_ximg_offpage = ook ? 1 : 2;
            if (ook) {
                O2N_INFO("NVN self-test: a depth texture that does not start on a 64 KiB page "
                         "works in image mappings of the runtime's own (cleared by the GPU it "
                         "reads as one on its page; colour textures in its first and last page "
                         "keep their words)");
            } else {
                O2N_ERR("NVN self-test: a depth texture that does not start on a 64 KiB page "
                        "FAILED at \"%s\" (0x%08x); games' depth textures that lie so are not "
                        "drawn",
                        ostep, ogot);
            }
        }
    }
    if (g_o2n_gfx.diagnostics) {
        const char *sstep = "start";
        uint32_t sgot = 0;
        if (shader_pool_test(&dev, &queue, &sync, &pool, mem, &sstep, &sgot)) {
            O2N_INFO("NVN self-test: data in a shader code pool works (a GPU copy from the "
                     "pool's made-up address reads the words the CPU wrote)");
        } else {
            O2N_ERR("NVN self-test: data in a shader code pool FAILED at \"%s\" (0x%08x); "
                    "buffers, descriptors and textures in such pools read wrong",
                    sstep, sgot);
        }
    }
    {
        const char *cstep = "start";
        uint32_t cgot = 0;
        bool cok = cut_test(&dev, &queue, &sync, &pool, mem, false, &cstep, &cgot);
        if (cok) {
            O2N_INFO("NVN self-test: textures with levels left out work (texture_size: a "
                     "level copied out of the cut texture reads as in the whole one)");
        } else {
            O2N_ERR("NVN self-test: textures with levels left out FAILED at \"%s\" (0x%08x); "
                    "textures keep their full size whatever texture_size says",
                    cstep, cgot);
        }
        bool ccpu = false;
        if (cok) {
            cstep = "start";
            cgot = 0;
            ccpu = cut_test(&dev, &queue, &sync, &pool, mem, true, &cstep, &cgot);
            if (ccpu) {
                O2N_INFO("NVN self-test: textures with levels left out work in a pool the CPU "
                         "may touch (its data converted at init from the cut on)");
            } else {
                O2N_ERR("NVN self-test: textures with levels left out in a pool the CPU may "
                        "touch FAILED at \"%s\" (0x%08x); such textures keep their full size",
                        cstep, cgot);
            }
        }
        /* After both runs: each sets the verdict to 0 when it ends. */
        __atomic_store_n(&g_nvn_cut_cpu_test, ccpu ? 1 : 2, __ATOMIC_RELEASE);
        __atomic_store_n(&g_nvn_cut_test, cok ? 1 : 2, __ATOMIC_RELEASE);
    }
    if (g_o2n_gfx.diagnostics) {
        const char *rstep = "start";
        uint32_t rgot = 0;
        if (remake_test(&dev, &queue, &sync, &pool, mem, &rstep, &rgot)) {
            O2N_INFO("NVN self-test: a pool made again over a finalized pool's texture data "
                     "reads it as before (converted textures go back to the Switch 2's order "
                     "at finalize)");
        } else {
            O2N_ERR("NVN self-test: a pool made again over a finalized pool's texture data "
                    "FAILED at \"%s\" (0x%08x); textures in such pools may show swapped "
                    "32-byte chunks",
                    rstep, rgot);
        }
    }
    if (g_o2n_gfx.diagnostics) {
        const char *istep = "start";
        uint32_t igot = 0;
        if (rawinit_test(&dev, &queue, &sync, &pool, mem, &istep, &igot)) {
            O2N_INFO("NVN self-test: Switch 2 tiled data already in a CPU-visible texture at "
                     "init is converted there (it reads as the same data flushed after init; "
                     "a texture made again over either leaves it as it is, one with more levels "
                     "converts only its added levels, and mostly flat data written again "
                     "is converted again)");
        } else {
            O2N_ERR("NVN self-test: Switch 2 tiled data already in a CPU-visible texture at "
                    "init FAILED at \"%s\" (0x%08x); such textures may show swapped 32-byte "
                    "chunks",
                    istep, igot);
        }
    }
    for (uint32_t i = 0; g_o2n_gfx.diagnostics && i < 2; i++) {
        const char *dstep = "start";
        uint32_t dgot = 0;
        if (dlss_test(&dev, &queue, &sync, &pool, mem, &k_dlss_fmt[i], &dstep, &dgot)) {
            O2N_INFO("NVN self-test: the DLSS stand-in works in format 0x%x (an 8x8 picture "
                     "evaluated onto a 16x16 output covers it, filtered, the right way up)",
                     k_dlss_fmt[i].fmt);
        } else {
            O2N_ERR("NVN self-test: the DLSS stand-in FAILED in format 0x%x at \"%s\" "
                    "(0x%08x); a title's DLSS output may show old frames or nothing",
                    k_dlss_fmt[i].fmt, dstep, dgot);
        }
    }
    if (g_o2n_gfx.diagnostics) {
        const char *lstep = "start";
        uint32_t lgot = 0;
        if (slice_test(&dev, &queue, &sync, &pool, mem, &lstep, &lgot)) {
            O2N_INFO("NVN self-test: clears, copies and blits of single slices of a 3D "
                     "texture work (slices 1 to 3 of 4 cleared by the region, a view and a "
                     "channel mask; slice 1 copied out, slice 3 blitted out, a blit into "
                     "slice 2; slice 0 and the memory around the texture kept; slice 1 "
                     "cleared as a render target)");
        } else {
            O2N_ERR("NVN self-test: clears, copies and blits of single slices of a 3D texture "
                    "FAILED at \"%s\" (0x%08x); a title's volume effects may show wrong slices",
                    lstep, lgot);
        }
    }
    if (g_o2n_gfx.diagnostics) {
        const char *step = "start";
        uint32_t got = 0;
        if (disp_slim_test(&dev, &queue, &sync, &pool, mem, &step, &got)) {
            O2N_INFO("NVN self-test: display slimming PASSED: under 8 MiB, 4K clear, 720p "
                     "draw and readback, 4K promotion and readback, zero GPU errors");
        } else if (!step) {
            O2N_INFO("NVN self-test: display slimming skipped (no 34 MiB arena storage)");
        } else {
            O2N_ERR("NVN self-test: display slimming FAILED at %s (0x%08x)", step, got);
        }
        /* Compute shader tests on the card, if there are any (nvn_cstest.c).
           Their result is their own log lines: it does not fail the self-test. */
        NvnCall tc = {.op = NC_CS_TEST};
        uint32_t trc = o2n_gfx_run(o2n_nvn_service, &tc, CSTEST_RPC_MS);
        if (trc || tc.result) {
            O2N_ERR("NVN self-test: compute shader tests: 0x%x, %u failed", trc, tc.result);
        }
    }
    if (g_o2n_gfx.diagnostics || o2n_nvn_passthrough_test()) {
        /* The GPU cost of draw commands (nvn_bench.c): log lines only. With
           gpu_passthrough_test also without diagnostics. */
        NvnCall bc = {.op = NC_GPU_BENCH};
        uint32_t brc = o2n_gfx_run(o2n_nvn_service, &bc, CSTEST_RPC_MS);
        if (brc || bc.result) {
            O2N_ERR("NVN self-test: GPU bench: 0x%x / 0x%x", brc, bc.result);
        }
    } else if (o2n_nvn_gs_fold_wanted()) {
        /* The geometry shader fold waits for the bench's layer probes: run
           those alone, or the fold stays off in every boot without
           Diagnostics. */
        NvnCall bc = {.op = NC_GPU_BENCH, .a = {1}};
        uint32_t brc = o2n_gfx_run(o2n_nvn_service, &bc, CSTEST_RPC_MS);
        if (brc || bc.result) {
            O2N_ERR("NVN self-test: layer probes: 0x%x / 0x%x", brc, bc.result);
        }
    }
out:
    if (have_cmd) {
        nvnCommandBufferFinalize(&cmd);
    }
    if (have_tex) {
        nvnTextureFinalize(&tex);
    }
    if (have_sync) {
        nvnSyncFinalize(&sync);
    }
    if (have_queue) {
        nvnQueueFinalize(&queue);
    }
    if (have_pool) {
        nvnMemoryPoolFinalize(&pool);
    }
    if (have_dev) {
        nvnDeviceFinalize(&dev);
    }
    /* The device closes only if nothing else holds deko3d objects. */
    NvnCall c = {.op = NC_DEVICE_RESET};
    uint32_t rc = o2n_gfx_run(o2n_nvn_service, &c, NVN_RPC_MS);
    if (rc || c.result) {
        ok = false;
        O2N_ERR("NVN self-test: closing the deko3d device: 0x%x / 0x%x", rc, c.result);
    }
    free(ctl);
    free(mem);
    return ok;
}

/* Each capability has its own fallback. Preserve those decisions even
   when the overall clear/readback test passed. Check the complete record
   before publishing any of the decisions. */
static uint8_t *const verdicts[] = {
    &g_nvn_vp_mode, &g_nvn_vp_rekind, &g_nvn_gb_test, &g_nvn_ximg_test,
    &g_nvn_cut_test, &g_nvn_cut_cpu_test, &g_nvn_ximg_offpage
};
#define STAMP_PATH O2N_SD_ROOT "/selftest-ok.txt"
#define VERDICTS (sizeof(verdicts) / sizeof(verdicts[0]))

static uint32_t stamp_checksum(const char *record, size_t len)
{
    uint32_t hash = 2166136261u;
    for (size_t i = 0; i < len; i++) {
        hash = (hash ^ (uint8_t)record[i]) * 16777619u;
    }
    return hash;
}

static bool restore_stamp(const char *key, size_t n)
{
    FILE *f = fopen(STAMP_PATH, "rb");
    if (!f) {
        return false;
    }
    char record[192];
    size_t len = fread(record, 1, sizeof(record), f);
    bool match = feof(f) && !ferror(f) && len == n + VERDICTS + 10 &&
                 !memcmp(record, key, n);
    fclose(f);
    if (!match) {
        return false;
    }
    char check[11];
    snprintf(check, sizeof(check), " %08x\n", stamp_checksum(record, n + VERDICTS));
    if (memcmp(record + n + VERDICTS, check, 10)) {
        return false;
    }
    for (size_t i = 0; i < VERDICTS; i++) {
        int v = record[n + i] - '0';
        if (v < (i == VERDICTS - 1 ? 0 : 1) || v > 2) {
            return false;
        }
    }
    for (size_t i = 0; i < VERDICTS; i++) {
        *verdicts[i] = record[n + i] - '0';
    }
    return true;
}

void o2n_nvn_selftest(const char *build_id, bool cache)
{
    char key[144];
    int n = snprintf(key, sizeof(key), "v1 %s %u %u %u %u %u %u ", build_id,
                     g_o2n_gfx.upscale, g_o2n_gfx.scene_upscale, (unsigned)g_o2n_gfx.scene_aa,
                     g_o2n_gfx.docked_output, o2n_nvn_texture_size(), hosversionGet());
    cache = cache && strlen(build_id) == 40 && n > 0 && (size_t)n + VERDICTS < sizeof(key);
    uint32_t pixel = 0;
    if (cache && !g_o2n_gfx.diagnostics && !o2n_nvn_passthrough_test() && restore_stamp(key, n)) {
        /* nvn_bench owns private per-process state for the fold. */
        if (o2n_nvn_gs_fold_wanted() && !run(&pixel, true)) {
            O2N_ERR("NVN self-test: layer probes unavailable");
        }
        O2N_INFO("NVN self-test: cached pass for build %s, skipping", build_id);
        return;
    }
    remove(STAMP_PATH);
    u64 t0 = armGetSystemTick();
    bool ok = run(&pixel, false);
    O2N_INFO("NVN self-test: %s (%lu ms)",
             ok ? "PASSED: record -> deko3d replay -> GPU clear -> sync -> CPU read back"
                : "FAILED (see above)",
             (unsigned long)(armTicksToNs(armGetSystemTick() - t0) / 1000000ULL));
    if (ok && cache) {
        FILE *f = fopen(STAMP_PATH, "wb");
        if (f) {
            for (size_t i = 0; i < VERDICTS; i++) {
                key[n++] = '0' + *verdicts[i];
            }
            key[n] = 0;
            int written = fprintf(f, "%s %08x\n", key, stamp_checksum(key, n));
            if (fclose(f) || written != n + 10) {
                remove(STAMP_PATH);
            }
        }
    }
}
