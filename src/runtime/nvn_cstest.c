/*
 * Compute shader test (NVN service thread, inside the NVN self-test while its
 * deko3d device is up): each test file in O2N_CSTEST_DIR runs one compute
 * shader module on a known input and its output image is written next to
 * the test, so a host can compare what the Switch GPU computed with a
 * reference. A tool for finding shader compiler faults that only real
 * hardware shows; without the folder nothing runs.
 *
 * Test file (<name>.cst, little endian):
 *   CstHeader
 *   uniform buffer bytes (ubo_size, bound at ubo_binding; binding 0 holds
 *     the translated shaders' support buffer, as in the game)
 *   input texels, in_w * in_h * 4 bytes, rows tight (texture at tex_binding,
 *     image 0 of the descriptor set with sampler 0); with in_buffer set, the
 *     texture is a texel buffer of in_buffer texels over the start of that
 *     memory, so the memory past its end still holds input texels
 *   a single-program compute DKSH module (dksh_size bytes)
 * Output (<name>.out): out_w * out_h * 4 bytes, rows tight, of the image at
 * img_binding (image 1 of the set), which starts filled with `clear`.
 */

#include <switch.h>

#include <deko3d.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nvn_priv.h"
#include "o2n/config.h"
#include "o2n/log.h"
#include "o2n/nvn_pack.h"

#define CST_MAGIC 0x5443324Fu /* "O2CT" */
#define CST_VERSION 1u
#define CST_MAX_FILE (32u << 20)
#define CST_MAX_DIM 4096u
#define CST_MAX_TESTS 32u
#define CST_CMD_SIZE 0x10000u
#define CST_WAIT_NS 5000000000ll
/* What a compute DKSH asks of its queue at least (uam: CRS stack). */
#define CST_MIN_SCRATCH 0x800u

typedef struct {
    uint32_t magic, version;
    uint32_t groups[3];
    uint32_t in_w, in_h, in_fmt;   /* DkImageFormat, 4 bytes per texel */
    uint32_t out_w, out_h, out_fmt; /* DkImageFormat, 4 bytes per texel */
    uint32_t tex_binding, img_binding, ubo_binding;
    uint32_t ubo_size, dksh_size;
    uint32_t filter; /* 0 nearest, 1 linear; clamp to edge */
    uint32_t clear;  /* the output's first texels */
    uint32_t in_buffer; /* 0: the input is a 2D image; else a texel buffer of this many texels */
    uint32_t reserved[5];
} CstHeader;
_Static_assert(sizeof(CstHeader) == 96, "test header");

static uint32_t up(uint32_t v, uint32_t a)
{
    return (v + a - 1) & ~(a - 1);
}

static uint8_t *read_all(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        return NULL;
    }
    uint8_t *buf = NULL;
    if (fseek(f, 0, SEEK_END) == 0) {
        long n = ftell(f);
        if (n > 0 && (unsigned long)n <= CST_MAX_FILE && fseek(f, 0, SEEK_SET) == 0) {
            buf = malloc((size_t)n);
            if (buf && fread(buf, 1, (size_t)n, f) != (size_t)n) {
                free(buf);
                buf = NULL;
            }
            *len = (size_t)n;
        }
    }
    fclose(f);
    return buf;
}

static bool layout(DkDevice dev, uint32_t w, uint32_t h, uint32_t fmt, uint32_t flags,
                   DkImageLayout *out)
{
    DkImageLayoutMaker lm;
    dkImageLayoutMakerDefaults(&lm, dev);
    lm.type = h ? DkImageType_2D : DkImageType_Buffer; /* h 0: a texel buffer of w texels */
    lm.flags = flags;
    lm.format = (DkImageFormat)fmt;
    lm.dimensions[0] = w;
    lm.dimensions[1] = h ? h : 1;
    uint32_t e0 = o2n_nvn_dk_errors();
    dkImageLayoutInitialize(out, &lm);
    return o2n_nvn_dk_errors() == e0;
}

typedef struct {
    DkMemBlock code, img, data;
    DkCmdBuf cb;
    DkQueue q;
} CstRes;

static void release(CstRes *r)
{
    if (r->q) {
        dkQueueDestroy(r->q);
    }
    if (r->cb) {
        dkCmdBufDestroy(r->cb);
    }
    if (r->data) {
        dkMemBlockDestroy(r->data);
    }
    if (r->img) {
        dkMemBlockDestroy(r->img);
    }
    if (r->code) {
        dkMemBlockDestroy(r->code);
    }
}

/* One test; false with the reason logged. */
static bool run_one(DkDevice dev, const char *name, const uint8_t *buf, size_t len,
                    const char *out_path)
{
    if (len < sizeof(CstHeader)) {
        O2N_ERR("cstest %s: %lu bytes, shorter than the header", name, (unsigned long)len);
        return false;
    }
    CstHeader h;
    memcpy(&h, buf, sizeof(h));
    uint64_t in_bytes = (uint64_t)h.in_w * h.in_h * 4, out_bytes = (uint64_t)h.out_w * h.out_h * 4;
    if (h.magic != CST_MAGIC || h.version != CST_VERSION || !h.in_w || !h.in_h || !h.out_w ||
        !h.out_h || h.in_w > CST_MAX_DIM || h.in_h > CST_MAX_DIM || h.out_w > CST_MAX_DIM ||
        h.out_h > CST_MAX_DIM || h.ubo_size > 0x10000 || h.in_buffer > (uint64_t)h.in_w * h.in_h ||
        sizeof(h) + (uint64_t)h.ubo_size + in_bytes + h.dksh_size != len ||
        !h.groups[0] || !h.groups[1] || !h.groups[2]) {
        O2N_ERR("cstest %s: not a valid version %u test file", name, CST_VERSION);
        return false;
    }
    const uint8_t *ubo = buf + sizeof(h), *texels = ubo + h.ubo_size,
                  *dksh = texels + in_bytes;
    O2nDkshHeader dh;
    if (h.dksh_size < sizeof(dh)) {
        O2N_ERR("cstest %s: no DKSH module", name);
        return false;
    }
    memcpy(&dh, dksh, sizeof(dh));
    if (dh.magic != O2N_DKSH_MAGIC || dh.program_count != 1 ||
        (uint64_t)dh.control_size + dh.code_size > h.dksh_size ||
        dh.programs_offset + 64u > dh.control_size) {
        O2N_ERR("cstest %s: the DKSH module is not a single program", name);
        return false;
    }
    /* Program header: type, entry point, GPRs, ..., per-warp scratch at +0x14. */
    uint32_t ptype, gprs, scratch;
    memcpy(&ptype, dksh + dh.programs_offset, 4);
    memcpy(&gprs, dksh + dh.programs_offset + 8, 4);
    memcpy(&scratch, dksh + dh.programs_offset + 0x14, 4);

    CstRes r = {0};
    bool ok = false;
    DkImageLayout lin, lout;
    if (!layout(dev, h.in_buffer ? h.in_buffer : h.in_w, h.in_buffer ? 0 : h.in_h, h.in_fmt, 0,
                &lin) ||
        !layout(dev, h.out_w, h.out_h, h.out_fmt, DkImageFlags_UsageLoadStore, &lout)) {
        O2N_ERR("cstest %s: deko3d cannot lay out the images (formats %u, %u)", name, h.in_fmt,
                h.out_fmt);
        return false;
    }
    uint32_t out_al = dkImageLayoutGetAlignment(&lout);
    uint32_t in_size = (uint32_t)dkImageLayoutGetSize(&lin);
    uint32_t in_off = 0, out_off = up(in_size > in_bytes ? in_size : (uint32_t)in_bytes, out_al);
    uint32_t img_size = up(out_off + (uint32_t)dkImageLayoutGetSize(&lout), DK_MEMBLOCK_ALIGNMENT);

    /* Data block: command memory, descriptors, buffers, staging. */
    uint32_t o_cmd = 0, o_desc = CST_CMD_SIZE, o_samp = o_desc + 2 * 32, o_ubo = up(o_samp + 32, 0x100),
             o_sup = up(o_ubo + (h.ubo_size ? h.ubo_size : 16), 0x100), o_in = up(o_sup + 0x1000, 0x100),
             o_out = up(o_in + (uint32_t)in_bytes, 0x100),
             o_clr = up(o_out + (uint32_t)out_bytes, 0x100),
             data_size = up(o_clr + (uint32_t)out_bytes, DK_MEMBLOCK_ALIGNMENT);
    DkMemBlockMaker mm;
    dkMemBlockMakerDefaults(&mm, dev, up(dh.code_size + DK_SHADER_CODE_UNUSABLE_SIZE,
                                         DK_MEMBLOCK_ALIGNMENT));
    mm.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached | DkMemBlockFlags_Code;
    r.code = o2n_nvn_memblock(&mm);
    dkMemBlockMakerDefaults(&mm, dev, img_size);
    mm.flags = DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image;
    r.img = r.code ? o2n_nvn_memblock(&mm) : NULL;
    dkMemBlockMakerDefaults(&mm, dev, data_size);
    r.data = r.img ? o2n_nvn_memblock(&mm) : NULL;
    if (!r.data) {
        O2N_ERR("cstest %s: memory blocks (code 0x%x, images 0x%x, data 0x%x): failed", name,
                dh.code_size, img_size, data_size);
        release(&r);
        return false;
    }
    uint8_t *code = dkMemBlockGetCpuAddr(r.code), *data = dkMemBlockGetCpuAddr(r.data);
    DkGpuAddr gdata = dkMemBlockGetGpuAddr(r.data);
    memcpy(code, dksh + dh.control_size, dh.code_size);
    DkShader sh;
    DkShaderMaker sm;
    dkShaderMakerDefaults(&sm, r.code, 0);
    sm.control = dksh;
    uint32_t e0 = o2n_nvn_dk_errors();
    dkShaderInitialize(&sh, &sm);
    if (o2n_nvn_dk_errors() != e0 || !dkShaderIsValid(&sh)) {
        O2N_ERR("cstest %s: deko3d refused the shader module", name);
        release(&r);
        return false;
    }

    DkImage iin, iout;
    dkImageInitialize(&iin, &lin, r.img, in_off);
    dkImageInitialize(&iout, &lout, r.img, out_off);
    DkImageView vin, vout;
    dkImageViewDefaults(&vin, &iin);
    dkImageViewDefaults(&vout, &iout);
    DkImageDescriptor *desc = (DkImageDescriptor *)(data + o_desc);
    dkImageDescriptorInitialize(&desc[0], &vin, false, false);
    dkImageDescriptorInitialize(&desc[1], &vout, true, false);
    DkSampler smp;
    dkSamplerDefaults(&smp);
    smp.minFilter = smp.magFilter = h.filter ? DkFilter_Linear : DkFilter_Nearest;
    smp.wrapMode[0] = smp.wrapMode[1] = smp.wrapMode[2] = DkWrapMode_ClampToEdge;
    dkSamplerDescriptorInitialize((DkSamplerDescriptor *)(data + o_samp), &smp);
    memcpy(data + o_ubo, ubo, h.ubo_size);
    /* The support buffer as the runtime fills it (nvn_dk.c): render scale 1,
       and whether sampler 0 filters. */
    memset(data + o_sup, 0, 0x1000);
    for (unsigned i = 0; i < 73; i++) {
        float one = 1.0f;
        memcpy(data + o_sup + 0xC0 + 16 * i, &one, 4);
    }
    float vp[8] = {2.0f / h.out_w, 2.0f / h.out_h, 1.0f, 0.0f, (float)h.out_w, (float)h.out_h,
                   1.0f, 0.0f};
    memcpy(data + o_sup + 0x90, vp, sizeof(vp));
    memcpy(data + o_sup + NVN_SUPPORT_FILTERS, &h.filter, 4);
    memcpy(data + o_in, texels, in_bytes);
    for (uint64_t i = 0; i < out_bytes; i += 4) {
        memcpy(data + o_clr + i, &h.clear, 4);
    }
    memset(data + o_out, 0, out_bytes);

    DkQueueMaker qm;
    dkQueueMakerDefaults(&qm, dev);
    qm.flags = DkQueueFlags_Compute | DkQueueFlags_HighPrio;
    qm.perWarpScratchMemorySize = up(scratch > CST_MIN_SCRATCH ? scratch : CST_MIN_SCRATCH, 0x200);
    r.q = dkQueueCreate(&qm);
    DkCmdBufMaker cbm;
    dkCmdBufMakerDefaults(&cbm, dev);
    r.cb = r.q ? dkCmdBufCreate(&cbm) : NULL;
    if (!r.cb) {
        O2N_ERR("cstest %s: queue (scratch 0x%x per warp) or command buffer: failed", name,
                qm.perWarpScratchMemorySize);
        release(&r);
        return false;
    }
    DkCmdBuf cb = r.cb;
    dkCmdBufAddMemory(cb, r.data, o_cmd, CST_CMD_SIZE);
    DkImageRect rin = {0, 0, 0, h.in_w, h.in_h, 1}, rout = {0, 0, 0, h.out_w, h.out_h, 1};
    DkCopyBuf cin = {gdata + o_in, 0, 0}, cclr = {gdata + o_clr, 0, 0}, cout = {gdata + o_out, 0, 0};
    if (h.in_buffer) {
        dkCmdBufCopyBuffer(cb, gdata + o_in, dkMemBlockGetGpuAddr(r.img) + in_off,
                           (uint32_t)in_bytes);
    } else {
        dkCmdBufCopyBufferToImage(cb, &cin, &vin, &rin, 0);
    }
    dkCmdBufCopyBufferToImage(cb, &cclr, &vout, &rout, 0);
    dkCmdBufBarrier(cb, DkBarrier_Full, DkInvalidateFlags_Image | DkInvalidateFlags_L2Cache);
    dkCmdBufBindImageDescriptorSet(cb, gdata + o_desc, 2);
    dkCmdBufBindSamplerDescriptorSet(cb, gdata + o_samp, 1);
    const DkShader *shp = &sh;
    dkCmdBufBindShaders(cb, DkStageFlag_Compute, &shp, 1);
    dkCmdBufBindUniformBuffer(cb, DkStage_Compute, 0, gdata + o_sup, 0x1000);
    if (h.ubo_size) {
        dkCmdBufBindUniformBuffer(cb, DkStage_Compute, h.ubo_binding, gdata + o_ubo,
                                  up(h.ubo_size, 16));
    }
    dkCmdBufBindTexture(cb, DkStage_Compute, h.tex_binding, dkMakeTextureHandle(0, 0));
    dkCmdBufBindImage(cb, DkStage_Compute, h.img_binding, dkMakeImageHandle(1));
    dkCmdBufDispatchCompute(cb, h.groups[0], h.groups[1], h.groups[2]);
    dkCmdBufBarrier(cb, DkBarrier_Full, DkInvalidateFlags_Image | DkInvalidateFlags_L2Cache);
    dkCmdBufCopyImageToBuffer(cb, &vout, &rout, &cout, 0);
    dkCmdBufBarrier(cb, DkBarrier_Full, DkInvalidateFlags_L2Cache);
    e0 = o2n_nvn_dk_errors();
    DkCmdList list = dkCmdBufFinishList(cb);
    dkQueueSubmitCommands(r.q, list);
    DkFence done;
    dkQueueSignalFence(r.q, &done, true);
    /* Submits and the fence stay in the queue's own command buffer until a
       flush sends them; without it the wait below never ends. */
    dkQueueFlush(r.q);
    u64 t0 = armGetSystemTick();
    DkResult wr = dkFenceWait(&done, CST_WAIT_NS);
    u64 us = armTicksToNs(armGetSystemTick() - t0) / 1000;
    if (wr != DkResult_Success || o2n_nvn_dk_errors() != e0) {
        O2N_ERR("cstest %s: the GPU work did not finish (wait %d, deko3d errors %u)", name, wr,
                o2n_nvn_dk_errors() - e0);
        /* The queue may still run: its memory is not freed. */
        return false;
    }
    /* Texels the shader left at the clear value, and a checksum. */
    uint64_t left = 0, sum = 0;
    for (uint64_t i = 0; i < out_bytes; i += 4) {
        uint32_t v;
        memcpy(&v, data + o_out + i, 4);
        left += v == h.clear;
        sum = sum * 31 + v;
    }
    FILE *f = fopen(out_path, "wb");
    bool written = f && fwrite(data + o_out, 1, out_bytes, f) == out_bytes;
    if (f) {
        fclose(f);
    }
    O2N_INFO("cstest %s: %ux%ux%u groups, %u GPRs, scratch 0x%x: %lu us; %lu of %lu texels at "
             "the clear value; checksum %016lx; %s",
             name, h.groups[0], h.groups[1], h.groups[2], gprs, scratch, (unsigned long)us,
             (unsigned long)left, (unsigned long)(out_bytes / 4), (unsigned long)sum,
             written ? "written" : "NOT written");
    ok = written;
    (void)ptype;
    release(&r);
    return ok;
}

uint32_t o2n_nvn_cstest(DkDevice dev)
{
    DIR *d = opendir(O2N_CSTEST_DIR);
    if (!d) {
        return 0;
    }
    uint32_t n = 0, failed = 0;
    struct dirent *e;
    while ((e = readdir(d)) && n < CST_MAX_TESTS) {
        size_t l = strlen(e->d_name);
        if (l < 5 || strcmp(e->d_name + l - 4, ".cst")) {
            continue;
        }
        char path[O2N_PATH_MAX], out[O2N_PATH_MAX];
        snprintf(path, sizeof(path), "%s/%s", O2N_CSTEST_DIR, e->d_name);
        snprintf(out, sizeof(out), "%s/%.*s.out", O2N_CSTEST_DIR, (int)(l - 4), e->d_name);
        size_t len = 0;
        uint8_t *buf = read_all(path, &len);
        n++;
        if (!buf) {
            O2N_ERR("cstest %s: cannot read it (at most %u bytes)", e->d_name, CST_MAX_FILE);
            failed++;
            continue;
        }
        failed += !run_one(dev, e->d_name, buf, len, out);
        free(buf);
    }
    closedir(d);
    if (n) {
        O2N_INFO("cstest: %u tests, %u failed", n, failed);
    }
    return failed;
}
