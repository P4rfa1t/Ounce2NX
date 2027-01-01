/*
 * NVN entry points, as the game calls them (on its own threads).
 *
 * Rules for this file: no libnx and no newlib calls (the game's threads have
 * no libnx thread state); memcpy/memset only through o2n_mem*. It is built
 * with floating point (NVN takes floats), so it must not run inside the SVC
 * gate. Work that needs libnx goes to the service thread (nvn_dk.c) through
 * o2n_gfx_run. The only deko3d calls here are its image layout and
 * descriptor code, which call nothing (checked with nm; see the Makefile's
 * game-thread symbol check).
 *
 * Every entry point the game looked up and this file does not implement
 * keeps its stop stub (gfx.c): calling it names the function and stops.
 * Commands the replay cannot do yet are recorded as OP_UNSUPPORTED, counted,
 * and logged once when replayed.
 */

#include "o2n/spin.h"

#ifndef O2N_NVN_HOST_TEST
#if defined(__aarch64__) && defined(__ARM_NEON)
#include <arm_neon.h>
#endif
#include <deko3d.h>
#include <stdbool.h>
#include <switch/arm/counter.h>
#include <switch/kernel/svc.h>
#include <switch/result.h>
#include <stdint.h>

#include "nvn_priv.h"
#include "o2n/rawgob.h"
#include "o2n/gpu_cold_pool.h"
#include "o2n/nvn_heal.h"
#include "nvn_shader_identity.h"
#include "o2n/codec.h"
#include "o2n/commit.h"
#include "o2n/config.h"
#include "o2n/freekeep.h"
#include "o2n/gfx.h"
#include "o2n/fpsblock.h"
#include "o2n/log.h"
#include "nvn_query_log.h"
#include "o2n/nvn_cmd.h"
#include "o2n/nvn_fmt.h"
#include "o2n/nvn_pack.h"
#include "o2n/nvn_state.h"
#include "o2n/nvn_vmap.h"
#include "o2n/gate.h"
#include "o2n/nvn_diag.h"
#include "o2n/zram.h"
#include "o2n/mem_wait.h"
#include "o2n/livesize.h"
#include "o2n/pgate.h"
#include "o2n/texture_size.h"
#include "o2n/levelshift.h"
#include "o2n/rpace.h"
#include "o2n/s2tile.h"
#include "o2n/sched.h"
#include "o2n/staledesc.h"
#include "o2n/util.h"
#include "o2n/vdec.h"

/* Keep the portable block-linear reader independent of newlib here. */
#include <string.h>
#define memcpy o2n_memcpy
#include "o2n/blocklinear.h"
#undef memcpy

NvnState g_nvn;
NvnCensus g_nvn_census[NVN_CENSUS_POOLS];
/* Mapped runs of virtual pools: the service thread counts them
   (nvn_vpool.c), nvnMemoryPoolFinalize reads it. */
uint32_t g_nvn_vp_runs;

/* Data cache clean and invalidate by address (libnx's armDCacheFlush does
   the same; game threads make no libnx calls). */
static void dcache_flush(void *addr, size_t size)
{
    uintptr_t a = (uintptr_t)addr & ~(uintptr_t)63, end = (uintptr_t)addr + size;
    __asm__ volatile("dsb ish" ::: "memory");
    for (; a < end; a += 64) {
        __asm__ volatile("dc civac, %0" ::"r"(a) : "memory");
    }
    __asm__ volatile("dsb ish" ::: "memory");
}

#define ONCE(...)                                                                                  \
    do {                                                                                           \
        static bool once_;                                                                         \
        if (!__atomic_exchange_n(&once_, true, __ATOMIC_RELAXED)) {                                \
            O2N_ERR(__VA_ARGS__);                                                                  \
        }                                                                                          \
    } while (0)
/* Once, at info level: calls that are handled but worth one note. */
#define NOTE_ONCE(...)                                                                             \
    do {                                                                                           \
        static bool once_;                                                                         \
        if (!__atomic_exchange_n(&once_, true, __ATOMIC_RELAXED)) {                                \
            O2N_INFO(__VA_ARGS__);                                                                 \
        }                                                                                          \
    } while (0)

/* --- formats, layouts and views (also used by nvn_dk.c) -------------------- */

/* Block height in pixels of an NVN format: 4 for BC1..BC7, the ASTC block
   heights for the ASTC formats (0x79.., 14 sizes, linear then sRGB). */
static uint32_t format_block_h(uint32_t f)
{
    static const uint8_t astc_h[14] = {4, 4, 5, 5, 6, 5, 6, 8, 5, 6, 8, 10, 10, 12};
    if (f >= 0x41 && f <= 0x50) {
        return 4;
    }
    if (f >= 0x79 && f <= 0x94) {
        return astc_h[(f - 0x79) % 14];
    }
    return 1;
}

/* Block width in pixels, as format_block_h (ASTC block sizes 4x4 .. 12x12). */
static uint32_t format_block_w(uint32_t f)
{
    static const uint8_t astc_w[14] = {4, 5, 5, 6, 6, 8, 8, 8, 10, 10, 10, 10, 12, 12};
    if (f >= 0x41 && f <= 0x50) {
        return 4;
    }
    if (f >= 0x79 && f <= 0x94) {
        return astc_w[(f - 0x79) % 14];
    }
    return 1;
}

void o2n_nvn_block_size(uint32_t format, uint32_t *bw, uint32_t *bh)
{
    *bw = format_block_w(format);
    *bh = format_block_h(format);
}

static uint32_t pick_tile(uint32_t gobs)
{
    return gobs >= 16 ? 4 : gobs >= 8 ? 3 : gobs >= 4 ? 2 : gobs >= 2 ? 1 : 0;
}

/* The block height NVN gives a 2D-per-layer block-linear texture, as
   log2 GOBs (DkTileSize). Data the game swizzled on the CPU (packaged
   assets, or its own swizzle into a pool) is laid out with it, so deko3d
   must use the same one. The NVN driver's rules (from the reference HLE): a
   packaged layout's byte 0 low nibble is the block height; else block rows
   x 1.5 / 8, truncated (deko3d rounds up, one step more at 6-10, 17-21,
   38-42 and 81-85 block rows); MINIMAL_LAYOUT keeps that only when the
   layer is no larger than with 1-GOB blocks (checked by the caller). NVN2
   is taken to use the same rules. */
static uint32_t nvn_tile_h(const NvnTex *t)
{
    if (t->has_layout) {
        uint32_t th = t->layout[0] & 0xF;
        return th <= DkTileSize_ThirtyTwoGobs ? th : DkTileSize_SixteenGobs;
    }
    uint32_t sy = t->samples >= 4 ? 2 : 1;
    uint32_t h = (uint32_t)(t->height > 0 ? t->height : 1) * sy;
    uint32_t bh = format_block_h(t->format);
    uint32_t rows = (h + bh - 1) / bh;
    return pick_tile(rows * 3 / 16);
}

bool o2n_nvn_render_format(uint32_t format)
{
    const O2nNvnFormat *f = o2n_nvn_format(format);
    if (!f || !f->image) {
        return false;
    }
    /* deko3d's format traits (maxwell/format_traits.inc): these cannot be
       render targets, and the RGB32 ones cannot use the 2D engine either. */
    uint32_t df = f->image;
    bool rgb32 = df >= DkImageFormat_RGB32_Float && df <= DkImageFormat_RGB32_Sint;
    bool no_render = rgb32 || (df >= DkImageFormat_RGBA4_Unorm && df <= DkImageFormat_RGB565_Unorm) ||
                     df == DkImageFormat_E5BGR9_Float || df == DkImageFormat_A5BGR5_Unorm;
    return !no_render && !(df >= DkImageFormat_RGB_BC1 && df <= DkImageFormat_RGBA_ASTC_12x12_sRGB);
}

/* The layout of t, from level cut on (0: the whole chain): the same maker
   (tile size from t's own size), with the sizes and level count of level
   cut. deko3d lays each level out by its own size and the chain's tile size
   (dk_image.cpp calcLevelOffset: adjustTileSize per level), so these levels
   lie as they do in the whole chain, cut levels' bytes in (tex_cut checks
   the sizes add up). */
static bool layout_make(DkDevice dev, const NvnTex *t, uint32_t cut, bool hw, DkImageLayout *out);

bool o2n_nvn_layout(const NvnTex *t, DkImageLayout *out)
{
    return __atomic_load_n(&g_nvn.device_up, __ATOMIC_ACQUIRE) &&
           o2n_nvn_layout_on_device(g_nvn.dev, t, out);
}

bool o2n_nvn_layout_cut(const NvnTex *t, DkImageLayout *out)
{
    return __atomic_load_n(&g_nvn.device_up, __ATOMIC_ACQUIRE) &&
           layout_make(g_nvn.dev, t, t->cut, false, out);
}

bool o2n_nvn_layout_on_device(DkDevice dev, const NvnTex *t, DkImageLayout *out)
{
    return layout_make(dev, t, 0, false, out);
}

bool o2n_nvn_layout_hw(const NvnTex *t, DkImageLayout *out)
{
    return layout_make(g_nvn.dev, t, 0, true, out);
}

static bool layout_make(DkDevice dev, const NvnTex *t, uint32_t cut, bool hw, DkImageLayout *out)
{
    const O2nNvnFormat *f = o2n_nvn_format(t->format);
    if (!f || !f->image || t->target > NVN_TARGET_BUFFER) {
        return false;
    }
    bool compressed = f->image >= DkImageFormat_RGB_BC1 &&
                      f->image <= DkImageFormat_RGBA_ASTC_12x12_sRGB;
    DkImageLayoutMaker m;
    dkImageLayoutMakerDefaults(&m, dev);
    m.type = (DkImageType)(t->target + 1);
    m.format = (DkImageFormat)f->image;
    m.dimensions[0] = (uint32_t)(t->width > 0 ? t->width : 1);
    m.dimensions[1] = (uint32_t)(t->height > 0 ? t->height : 1);
    bool partial;
    m.dimensions[2] = o2n_nvn_dk_depth(t->target, t->depth, &partial);
    if (partial) {
        ONCE("NVN: a cube map array texture of depth %d (not whole cubes of 6 faces); deko3d "
             "gets %u cubes",
             t->depth, m.dimensions[2]);
    }
    m.mipLevels = (uint32_t)(t->levels > 0 ? t->levels : 1);
    m.msMode = t->samples >= 8 ? DkMsMode_8x : t->samples >= 4 ? DkMsMode_4x
             : t->samples >= 2 ? DkMsMode_2x : DkMsMode_1x;
    if (t->target == NVN_TARGET_BUFFER) {
        /* A texel buffer: width texels in a row at the storage offset, no
           tiling, levels or samples (deko3d dk_image.cpp: size = bytes per
           texel x width, alignment = bytes per texel; tic_generate.cpp: TIC
           1D buffer). Block-compressed formats cannot be texel buffers. */
        if (compressed) {
            return false;
        }
        m.type = DkImageType_Buffer;
        m.dimensions[1] = m.dimensions[2] = 1;
        m.mipLevels = 1;
        m.msMode = DkMsMode_1x;
        m.flags = (t->flags & NVN_TEX_IMAGE) ? DkImageFlags_UsageLoadStore : 0;
        dkImageLayoutInitialize(out, &m);
        return true;
    }
    uint32_t fl = 0;
    bool rgb32 = f->image >= DkImageFormat_RGB32_Float && f->image <= DkImageFormat_RGB32_Sint;
    if (!compressed) {
        /* NVN has no usage flags: any texture may be rendered to or copied
           with the 2D engine (presenting copies window textures with it). */
        if (o2n_nvn_render_format(t->format)) {
            fl |= DkImageFlags_UsageRender;
        }
        if (t->target != NVN_TARGET_3D && !rgb32) {
            fl |= DkImageFlags_Usage2DEngine; /* deko3d: not with 3D images */
        }
    }
    /* Games set IMAGE on nearly every texture, BC1/BC7 ones included;
       block-compressed formats cannot be load/store images. The flag only
       feeds deko3d's debug checks. */
    if ((t->flags & NVN_TEX_IMAGE) && !compressed) {
        fl |= DkImageFlags_UsageLoadStore;
    }
    if (t->flags & NVN_TEX_DISPLAY) {
        fl |= DkImageFlags_UsagePresent;
    }
    if (t->flags & (NVN_TEX_LINEAR | NVN_TEX_LINEAR_RENDER_TARGET)) {
        fl |= DkImageFlags_PitchLinear;
        m.pitchStride = (uint32_t)(t->stride > 0 ? t->stride : 0);
        if (!m.pitchStride) {
            return false;
        }
    }
    bool per_layer_2d = t->target == NVN_TARGET_2D || t->target == NVN_TARGET_2D_ARRAY ||
                        t->target == NVN_TARGET_2D_MULTISAMPLE ||
                        t->target == NVN_TARGET_2D_MULTISAMPLE_ARRAY ||
                        t->target == NVN_TARGET_RECTANGLE || t->target == NVN_TARGET_CUBEMAP ||
                        t->target == NVN_TARGET_CUBEMAP_ARRAY;
    if (!(fl & DkImageFlags_PitchLinear)) {
        if (per_layer_2d) {
            fl |= DkImageFlags_CustomTileSize;
            m.tileSize = (DkTileSize)nvn_tile_h(t);
        } else if (t->target == NVN_TARGET_3D && t->has_layout) {
            /* deko3d takes a custom size as the block depth for 3D images
               (their block height stays one GOB). */
            fl |= DkImageFlags_CustomTileSize;
            m.tileSize = (DkTileSize)((t->layout[0] >> 4) <= 5 ? t->layout[0] >> 4 : 4);
            if (t->layout[0] & 0xF) {
                ONCE("NVN: a packaged 3D texture asks for a block height of %u GOBs; deko3d keeps "
                     "one GOB for 3D images",
                     1u << (t->layout[0] & 0xF));
            }
        }
        if (t->has_layout && (t->layout[1] & 0xF)) {
            ONCE("NVN: a packaged texture has a width alignment (%u GOBs, sparse tiles); "
                 "deko3d does not pad it",
                 1u << (t->layout[1] & 0xF));
        }
    }
    m.flags = fl | (hw ? DkImageFlags_HwCompression : 0);
    if (cut) {
        if (cut >= m.mipLevels || t->target != NVN_TARGET_2D || !(fl & DkImageFlags_CustomTileSize)) {
            return false;
        }
        m.dimensions[0] = m.dimensions[0] >> cut ? m.dimensions[0] >> cut : 1;
        m.dimensions[1] = m.dimensions[1] >> cut ? m.dimensions[1] >> cut : 1;
        m.mipLevels -= cut;
        /* The tile height the whole chain has at level cut (deko3d
           adjustTileSize: halved while half of it still covers the level's
           block rows). deko3d hands an image's first level its tile height
           as set, so the image gets the one its level has in the chain; the
           levels after it shrink from there as in the chain. */
        uint32_t bh = format_block_h(t->format), rows = (m.dimensions[1] + bh - 1) / bh;
        uint32_t th = (uint32_t)m.tileSize;
        while (th && (8u << (th - 1)) >= rows) {
            th--;
        }
        m.tileSize = (DkTileSize)th;
        dkImageLayoutInitialize(out, &m);
        return true;
    }
    dkImageLayoutInitialize(out, &m);
    if ((t->flags & NVN_TEX_MINIMAL_LAYOUT) && !t->has_layout && per_layer_2d &&
        (fl & DkImageFlags_CustomTileSize) && m.tileSize != DkTileSize_OneGob) {
        DkImageLayout one;
        m.tileSize = DkTileSize_OneGob;
        dkImageLayoutInitialize(&one, &m);
        if (dkImageLayoutGetSize(&one) != dkImageLayoutGetSize(out)) {
            *out = one;
        }
    }
    return true;
}

bool o2n_nvn_view(uint32_t tex, const NvnView *v, DkImageView *out)
{
    NvnTexHost *h = nvn_tex_host(tex);
    if (!h || !__atomic_load_n(&h->ok, __ATOMIC_ACQUIRE)) {
        return false;
    }
    dkImageViewDefaults(out, &h->img);
    if (h->has_swizzle) {
        for (int i = 0; i < 4; i++) {
            out->swizzle[i] = (DkImageSwizzle)h->swizzle[i];
        }
    }
    if (h->dsmode) {
        out->dsSource = DkDsSource_Stencil;
    }
    if (!v) {
        return true;
    }
    if (v->set & NVN_VIEW_FORMAT) {
        /* Never invent a pitch alias to reinterpret a compressed image.
           Linear and sRGB RGBA8 share the same C32 kind. */
        if (h->hw_compressed && v->format != h->format &&
            !((h->format == NVN_FORMAT_RGBA8 || h->format == NVN_FORMAT_RGBA8_SRGB) &&
              (v->format == NVN_FORMAT_RGBA8 || v->format == NVN_FORMAT_RGBA8_SRGB))) {
            ONCE("NVN: unsupported compressed view 0x%x as 0x%x; disable gpu_compression",
                 h->format, v->format);
            return false;
        }
        const O2nNvnFormat *f = o2n_nvn_format(v->format);
        if (f && f->image) {
            out->format = (DkImageFormat)f->image;
        }
    }
    /* A buffer image keeps its type: a view cannot turn texels in a row into
       a tiled image, or the reverse. */
    if (v->set & NVN_VIEW_TARGET && v->target < NVN_TARGET_BUFFER && !h->buffer) {
        out->type = (DkImageType)(v->target + 1);
    }
    if (v->set & NVN_VIEW_LEVELS) {
        uint32_t base = v->base_level, n = v->nlevels;
        if (h->cut) {
            /* Levels count from the cut (texture_size); a view from a level
               left out starts at the first one kept. */
            uint32_t last = n ? base + n - 1 : 0;
            base = base > h->cut ? base - h->cut : 0;
            if (n) {
                last = last > h->cut ? last - h->cut : 0;
                n = last >= base ? last - base + 1 : 1;
            }
        }
        out->mipLevelOffset = (uint8_t)base;
        out->mipLevelCount = (uint8_t)n;
    }
    if (v->set & NVN_VIEW_LAYERS) {
        out->layerOffset = v->min_layer;
        out->layerCount = v->nlayers;
    }
    if (v->set & NVN_VIEW_SWIZZLE) {
        for (int i = 0; i < 4; i++) {
            out->swizzle[i] = (DkImageSwizzle)v->swizzle[i];
        }
    }
    if (v->set & NVN_VIEW_DSMODE) {
        out->dsSource = v->dsmode ? DkDsSource_Stencil : DkDsSource_Depth;
    }
    return true;
}

/* --- helpers ---------------------------------------------------------------- */

#define FIRST(name)                                                                                \
    do {                                                                                           \
        static bool once_;                                                                         \
        if (!__atomic_exchange_n(&once_, true, __ATOMIC_RELAXED)) {                                \
            O2N_INFO("NVN: first call of " name);                                                  \
        }                                                                                          \
    } while (0)

uint64_t g_nvn_wait_ticks[2], g_nvn_wait_max;
NvnFeedStat g_nvn_feed;
/* NvnFeedStat: fence wait ticks by sync (all threads), the sync the
   figures follow, and when the last wait on it returned (0 once a fence on
   it was counted). */
static uint64_t g_sw_ticks[NVN_MAX_SYNCS], g_sw_seen[NVN_MAX_SYNCS];
static uint32_t g_feed_slot;
static uint64_t g_feed_ret;
/* NvnFeedStat's frame figures, on the window texture thread: when its frame
   began (now) and the frame before it (was; ticks, 0: not known), that
   frame's CPU part and its end on the GPU (ns from its begin), whether its
   window wait came and the fence wait after it did not yet, and both parts
   of the last frames counted, logged when the game changes its present
   interval. */
#define FR_LAST 8u
static struct {
    uint64_t now, was, cpu, gpu;
    bool window;
    uint32_t n;
    uint64_t last[FR_LAST][2];
} g_fr;
/* gpu_frame_ahead (nvn_priv.h). */
uint32_t g_nvn_fa_slot, g_nvn_fa_pending;
/* The fence answered early (gpu_frame_ahead), written under g_nvn_fa_seq
   (odd while written) before g_nvn_fa_pending: the settle waits for it. */
uint32_t g_nvn_fa_seq, g_nvn_fa_val;
volatile uint32_t *g_nvn_fa_sem;
uint64_t g_nvn_fa_answers, g_nvn_fa_prev_waits, g_nvn_fa_later;

/* The window texture thread comes to its next window wait at tick t0: the
   frame before the one that ends here is complete (its GPU time was read
   during this one). */
static void frame_time_window(uint64_t t0)
{
    o2n_sched_note(O2N_SCHED_WINDOW);
    if (g_fr.was) {
        const uint64_t c = g_fr.cpu, g = g_fr.gpu, m = c > g ? c : g;
        const uint32_t bin = m < 30000000u   ? 0
                             : m < 33300000u ? 1
                             : m < 36700000u ? 2
                             : m < 40000000u ? 3
                             : m < 50000000u ? 4
                                             : 5;
        __atomic_add_fetch(&g_nvn_feed.fr_n, 1, __ATOMIC_RELAXED);
        __atomic_add_fetch(&g_nvn_feed.fr_cpu, c, __ATOMIC_RELAXED);
        __atomic_add_fetch(&g_nvn_feed.fr_gpu, g, __ATOMIC_RELAXED);
        __atomic_add_fetch(&g_nvn_feed.fr_bins[bin], 1, __ATOMIC_RELAXED);
        uint64_t *l = g_fr.last[g_fr.n++ % FR_LAST];
        l[0] = c;
        l[1] = g;
    }
    g_fr.was = g_fr.now;
    g_fr.cpu = g_fr.was ? armTicksToNs(t0 - g_fr.was) : 0;
    g_fr.window = true;
}

/* Its first fence wait after that ended at tick t1: the next frame begins. */
static void frame_time_fence(uint64_t t1)
{
    o2n_sched_note(O2N_SCHED_FRAME);
    g_fr.window = false;
    g_fr.gpu = g_fr.was ? armTicksToNs(t1 - g_fr.was) : 0;
    g_fr.now = t1;
}

/* It reads a GPU time (ns): the newest one of the frame that ended. The
   GPU's clock and the CPU's count from the same moment (the frame trace's
   lists begin right after they are handed over). */
static void frame_time_gpu(uint64_t ns)
{
    static uint64_t of; /* the frame g_fr.gpu has a GPU time of */
    if (g_fr.window || !g_fr.was) {
        return;
    }
    const uint64_t from = armTicksToNs(g_fr.was);
    if (ns > from && ns <= armTicksToNs(g_fr.now)) {
        if (of != g_fr.was || ns - from > g_fr.gpu) {
            g_fr.gpu = ns - from;
        }
        of = g_fr.was;
    }
}

uint32_t o2n_nvn_feed_pick(uint64_t *ticks)
{
    uint32_t best = 0;
    uint64_t most = 0;
    for (uint32_t i = 0; i < NVN_MAX_SYNCS; i++) {
        uint64_t t = __atomic_load_n(&g_sw_ticks[i], __ATOMIC_RELAXED);
        uint64_t d = t - g_sw_seen[i];
        g_sw_seen[i] = t;
        if (d > most) {
            most = d;
            best = i + 1;
        }
    }
    if (best) {
        /* gpu_frame_ahead: the frame sync, once the same sync came out
           longest twice and the thread that waits on it also waits for
           window textures. */
        uint64_t wt = __atomic_load_n(&g_nvn_feed.wait_tls, __ATOMIC_RELAXED);
        if (!__atomic_load_n(&g_nvn_fa_slot, __ATOMIC_RELAXED) &&
            best == __atomic_load_n(&g_feed_slot, __ATOMIC_RELAXED) && wt &&
            wt == __atomic_load_n(&g_nvn_feed.win_tls, __ATOMIC_RELAXED) &&
            __atomic_load_n(&g_nvn.syncs[best - 1].used, __ATOMIC_ACQUIRE)) {
            __atomic_store_n(&g_nvn_fa_slot, best, __ATOMIC_RELAXED);
        }
        __atomic_store_n(&g_feed_slot, best, __ATOMIC_RELAXED);
    }
    *ticks = most;
    return best;
}

bool g_nvn_present_game;
uint32_t g_nvn_present_display;
bool g_nvn_present_alternate;
NvnFrameFence g_nvn_rel[NVN_FW_SLOTS];
uint64_t g_nvn_release_waits, g_nvn_release_ticks, g_nvn_release_lost;
uint64_t g_nvn_acquire_waits, g_nvn_acquire_wait_ticks;
uint32_t g_nvn_ts_want, g_nvn_ts_done;
uint32_t g_nvn_sync_hold;
/* gpu_present_wait = game: the thread that took a window texture last
   (its TLS address) and the present that frees that texture. Work that
   thread queues while that present has not run waits for it in the replay
   (NvnPostEntry.need): a game that never waits for the texture's sync
   still draws into it only after the present that shows it. */
static uint64_t g_acq_tls;
static uint32_t g_acq_need;

static uint64_t tls_self(void);

void o2n_nvn_set_present_wait(uint32_t mode)
{
    g_nvn_present_game = mode != O2N_PRESENT_WAIT_SERVICE;
    g_nvn_present_alternate = mode == O2N_PRESENT_WAIT_ALTERNATE;
    __atomic_store_n(&g_nvn_present_display,
                     mode == O2N_PRESENT_WAIT_DISPLAY || g_nvn_present_alternate,
                     __ATOMIC_RELAXED);
}

static uint32_t rpc(NvnCall *c)
{
    if (!c) {
        return MAKERESULT(Module_Libnx, LibnxError_BadInput);
    }
    uint64_t t0 = armGetSystemTick();
    uint32_t op = c->op;
    uint32_t rc = o2n_gfx_run_scoped(o2n_nvn_service, c, NVN_RPC_MS);
    uint64_t dt = armGetSystemTick() - t0;
    bool gpu = op == NC_SYNC_POLL || op == NC_QUEUE_FINISH || op == NC_PRESENT;
    __atomic_fetch_add(&g_nvn_wait_ticks[gpu ? 0 : 1], dt, __ATOMIC_RELAXED);
    uint64_t m = __atomic_load_n(&g_nvn_wait_max, __ATOMIC_RELAXED);
    while (dt > m && !__atomic_compare_exchange_n(&g_nvn_wait_max, &m, dt, true,
                                                  __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
    }
    if (rc) {
        O2N_ERR("NVN: service call %u failed: 0x%x", c->op, rc);
        c->result = rc;
    }
    /* After gfx's own line for the same call (its mailbox and answer wait). */
    static uint32_t slow_lines;
    if (armTicksToNs(dt) >= 100000000ull &&
        __atomic_fetch_add(&slow_lines, 1, __ATOMIC_RELAXED) < 32) {
        u64 tid = 0;
        svcGetThreadId(&tid, CUR_THREAD_HANDLE);
        O2N_INFO("NVN: that slow service call of thread %lu was op %u (NC_*, %lu ms)",
                 (unsigned long)tid, op, (unsigned long)(armTicksToNs(dt) / 1000000ull));
    }
    return c->result;
}

/* --- queued queue work (nvn_priv.h NvnPost) ------------------------------------------- */

NvnPost g_nvn_post;

bool o2n_nvn_post_busy(void)
{
    return __atomic_load_n(&g_nvn_post.tail, __ATOMIC_ACQUIRE) !=
           __atomic_load_n(&g_nvn_post.head, __ATOMIC_ACQUIRE);
}

static void post_lock(uint32_t *l)
{
    uint32_t v = 0;
    if (__atomic_compare_exchange_n(l, &v, 1, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
        return;
    }
    while (__atomic_exchange_n(l, 2, __ATOMIC_ACQUIRE) != 0) {
        svcWaitForAddress(l, ArbitrationType_WaitIfEqual, 2, -1);
    }
}

static void post_unlock(uint32_t *l)
{
    if (__atomic_exchange_n(l, 0, __ATOMIC_RELEASE) == 2) {
        svcSignalToAddress(l, SignalType_Signal, 0, 1);
    }
}

/* The start of a run of len entries of NvnPost.ctl at *pos, which moves
   past it: a run never wraps (one that would starts at the ring's start). */
static uint32_t post_run(uint32_t *pos, uint32_t len)
{
    if (*pos % NVN_POST_CTL + len > NVN_POST_CTL) {
        *pos += NVN_POST_CTL - *pos % NVN_POST_CTL;
    }
    uint32_t at = *pos;
    *pos += len;
    return at;
}

/* Queues c (with n handles for a submit) for the service thread and wakes
   it; false if queued work is off or the call does not fit (the caller then
   makes it synchronously, which runs everything queued before it first).
   A submit's handle list and control lists are copied (NvnPost.ctl), each
   in one run, and the copied handles name the copied lists; a list that is
   broken or too long, or more than NVN_POST_HANDLES handles, makes the
   submit synchronous, so its memory holds while the replay reads it.
   kind: 0 submit, 1 fence, 2 queue wait, 3 present, 4 texture or sync finalize. */
static bool post(const NvnCall *c, const uint64_t *h, uint32_t n, uint32_t kind)
{
    NvnPost *p = &g_nvn_post;
    uint32_t len[NVN_POST_HANDLES]; /* a list's pieces and its end entry */
    bool fits = n <= NVN_POST_HANDLES;
    int32_t why = 0;
    for (uint32_t i = 0; fits && i < n; i++) {
        int32_t k = o2n_nvn_cmd_pieces(h[i], NVN_POST_CTL / 2);
        len[i] = (uint32_t)(k + 1);
        fits = k >= 0;
        why = k < 0 ? k : why;
        if (k > 0 && (uint32_t)k > __atomic_load_n(&p->long_most, __ATOMIC_RELAXED)) {
            __atomic_store_n(&p->long_most, (uint32_t)k, __ATOMIC_RELAXED);
        }
    }
    if (!__atomic_load_n(&p->on, __ATOMIC_ACQUIRE) || !fits || o2n_gfx_stuck()) {
        if (__atomic_load_n(&p->on, __ATOMIC_RELAXED)) {
            __atomic_add_fetch(&p->sync_calls, 1, __ATOMIC_RELAXED);
            if (!fits) {
                __atomic_add_fetch(why == -2 ? &p->sync_long : &p->sync_broken, 1,
                                   __ATOMIC_RELAXED);
                NOTE_ONCE("NVN: a submit of %u command buffers is made synchronously: %s", n,
                     n > NVN_POST_HANDLES ? "more than the queue holds"
                     : why == -2          ? "a list is too long to copy"
                                          : "a list does not read as one");
            }
        }
        return false;
    }
    uint32_t pos;
    post_lock(&p->lock);
    for (;;) {
        pos = p->ctl_head;
        if (n) {
            (void)post_run(&pos, n); /* the handle list */
        }
        for (uint32_t i = 0; i < n; i++) {
            (void)post_run(&pos, len[i]);
        }
        if (pos - p->ctl_head > NVN_POST_CTL) {
            post_unlock(&p->lock);
            __atomic_add_fetch(&p->sync_calls, 1, __ATOMIC_RELAXED);
            __atomic_add_fetch(&p->sync_ring, 1, __ATOMIC_RELAXED);
            NOTE_ONCE("NVN: a submit of %u command buffers is made synchronously: its %u "
                      "control entries do not fit the copy ring (%u)",
                      n, pos - p->ctl_head, NVN_POST_CTL);
            return false;
        }
        if (p->head - __atomic_load_n(&p->tail, __ATOMIC_ACQUIRE) < NVN_POST_SLOTS &&
            pos - __atomic_load_n(&p->ctl_tail, __ATOMIC_ACQUIRE) <= NVN_POST_CTL) {
            break;
        }
        /* Full: the service thread is that far behind; wait for room. A
           stuck service thread never makes room: the call goes to rpc,
           which fails at once then. */
        post_unlock(&p->lock);
        if (o2n_gfx_stuck()) {
            return false;
        }
        __atomic_add_fetch(&p->full_waits, 1, __ATOMIC_RELAXED);
        o2n_gfx_kick();
        svcSleepThread(200000);
        post_lock(&p->lock);
    }
    NvnPostEntry *e = &p->e[p->head % NVN_POST_SLOTS];
    e->c = *c;
    /* The same runs as above, now filled. */
    pos = p->ctl_head;
    uint64_t *hl = n ? &p->ctl[post_run(&pos, n) % NVN_POST_CTL] : NULL;
    for (uint32_t i = 0; i < n; i++) {
        uint64_t *d = &p->ctl[post_run(&pos, len[i]) % NVN_POST_CTL];
        o2n_nvn_cmd_flatten(h[i], d, (int32_t)len[i] - 1);
        hl[i] = (uint64_t)(uintptr_t)d;
    }
    e->handles = hl;
    p->ctl_head = pos;
    e->ctl_end = pos;
    e->need = 0;
    if (g_nvn_present_game && tls_self() == __atomic_load_n(&g_acq_tls, __ATOMIC_ACQUIRE)) {
        uint32_t need = __atomic_load_n(&g_acq_need, __ATOMIC_ACQUIRE);
        if ((int32_t)(__atomic_load_n(&p->presents_run, __ATOMIC_ACQUIRE) - need) < 0) {
            e->need = need;
        }
    }
    if (c->op == NC_QUEUE_FENCE) {
        uint32_t s = (uint32_t)c->a[1];
        __atomic_add_fetch(&g_nvn.syncs[s - 1].posted, 1, __ATOMIC_RELEASE);
    }
    if (c->op == NC_PRESENT) {
        __atomic_store_n(&p->presents_made, o2n_fg_makes((int32_t)(c->a[2] >> 32)),
                         __ATOMIC_RELAXED);
        uint32_t seq = __atomic_add_fetch(&p->presents_posted, 1, __ATOMIC_RELEASE);
        uint32_t q = seq - __atomic_load_n(&p->presents_run, __ATOMIC_ACQUIRE);
        if (q > __atomic_load_n(&p->presents_most, __ATOMIC_RELAXED)) {
            __atomic_store_n(&p->presents_most, q, __ATOMIC_RELAXED);
        }
        /* The window texture's last present (gpu_present_wait). */
        uint64_t ws = c->a[1], ti = (uint32_t)c->a[2];
        if (ws && ws <= NVN_MAX_WINDOWS && ti < NVN_WINDOW_TEXTURES) {
            __atomic_store_n(&g_nvn.wins[ws - 1].present_seq[ti], seq, __ATOMIC_RELEASE);
        }
    }
    __atomic_store_n(&p->head, p->head + 1, __ATOMIC_RELEASE);
    p->posts[kind]++;
    post_unlock(&p->lock);
    o2n_gfx_kick();
    return true;
}

/* Before a present is queued: waits while NVN_POST_PRESENTS_AHEAD presents
   are queued and not yet run (counted as a wait for the display). */
static void present_room(void)
{
    NvnPost *p = &g_nvn_post;
    if (!__atomic_load_n(&p->on, __ATOMIC_ACQUIRE)) {
        return;
    }
    uint64_t t0 = 0;
    for (;;) {
        uint32_t run = __atomic_load_n(&p->presents_run, __ATOMIC_ACQUIRE);
        if (__atomic_load_n(&p->presents_posted, __ATOMIC_ACQUIRE) - run <
                NVN_POST_PRESENTS_AHEAD ||
            o2n_gfx_stuck()) {
            break;
        }
        if (!t0) {
            t0 = armGetSystemTick();
            __atomic_add_fetch(&p->present_waits, 1, __ATOMIC_RELAXED);
        }
        o2n_gfx_kick();
        svcWaitForAddress(&p->presents_run, ArbitrationType_WaitIfEqual, (s32)run, 100000000ll);
    }
    if (t0) {
        __atomic_fetch_add(&g_nvn_wait_ticks[0], armGetSystemTick() - t0, __ATOMIC_RELAXED);
    }
}

static void ensure_device(void)
{
    if (__atomic_load_n(&g_nvn.device_up, __ATOMIC_ACQUIRE)) {
        return;
    }
    NvnCall c = {.op = NC_DEVICE, .a = {g_nvn.origin, g_nvn.depth}};
    rpc(&c);
}

uint32_t g_nvn_pools_live, g_nvn_pools_peak;

static uint32_t take_slot(uint32_t *used, size_t stride, uint32_t n)
{
    o2n_spin_lock(&g_nvn.lock);
    for (uint32_t i = 0; i < n; i++) {
        uint32_t *u = (uint32_t *)((uint8_t *)used + i * stride);
        if (!*u) {
            *u = 1;
            if (used == &g_nvn.pools[0].used) {
                uint32_t live = __atomic_add_fetch(&g_nvn_pools_live, 1, __ATOMIC_RELAXED);
                if (live > g_nvn_pools_peak) {
                    __atomic_store_n(&g_nvn_pools_peak, live, __ATOMIC_RELAXED);
                }
            }
            o2n_spin_unlock(&g_nvn.lock);
            return i + 1;
        }
    }
    o2n_spin_unlock(&g_nvn.lock);
    return 0;
}

static NvnPoolHost *pool_host(const NvnPool *p)
{
    if (!p || p->magic != NVN_POOL_MAGIC || p->slot == 0 || p->slot > NVN_MAX_POOLS) {
        return 0;
    }
    return &g_nvn.pools[p->slot - 1];
}

static bool g_shader_code_giveback = true;

void o2n_nvn_set_shader_code_giveback(bool enabled)
{
    g_shader_code_giveback = enabled;
    if (!enabled) {
        O2N_INFO("NVN: shader_code_giveback = off, keeping original shader code in all pools");
    }
}

static void shader_pool_skip(const NvnPoolHost *h)
{
    static uint32_t logged;
    uint32_t n = __atomic_fetch_add(&logged, 1, __ATOMIC_RELAXED);
    if (n >= 16) {
        return;
    }
    O2N_INFO("NVN: mixed pool %u (%lu KiB, flags 0x%x), skipping shader code give-back "
             "to preserve data under lossless reclaim%s",
             (unsigned)(h - g_nvn.pools + 1), (unsigned long)(h->size >> 10), h->flags,
             n == 15 ? " (further mixed-pool skips suppressed)" : "");
}

bool o2n_nvn_shader_pool_data(NvnPoolHost *h)
{
    if (!h || !o2n_nvn_shader_note_data(&h->shader_giveback, h->flags)) {
        return false;
    }
    shader_pool_skip(h);
    return true;
}

static void note_shader_pool_data(const NvnPool *p)
{
    NvnPoolHost *h = pool_host(p);
    if (o2n_nvn_shader_pool_data(h) && __atomic_load_n(&h->state, __ATOMIC_ACQUIRE) == 1) {
        /* Drain any drop already in progress and retire the service-owned bitmap. */
        NvnCall c = {.op = NC_POOL_BLOCK, .a = {p->slot, NVN_POOL_BLOCK_FORGET_CODE}};
        rpc(&c);
    }
}

/* NVN also has floating-point entry points. Keep the pool failure path
   integer-only, including compiler-generated clears of RPC arguments. */
#ifdef __clang__
#define O2N_POOL_REGS __attribute__((target("no-neon,no-fp-armv8")))
#else
#define O2N_POOL_REGS __attribute__((target("general-regs-only")))
#endif

/* The GPU address of [off, off + size) of the pool in slot (1-based), 0 if
   it has none: the whole-pool block (or a shader code pool's address) if
   there is one, else a partial block, found in the pool's window index
   without a call to the service thread when one covers the range. A buffer
   (standin) whose range cannot get memory gets the service's stand-in block
   instead, so the GPU never reads at 0. */
/* Do not carry a window, range or pin pointer across pool teardown. A busy
   list falls back to the service call, never a blocking lock on a game thread. */
static uint64_t window_address(NvnPoolHost *h, uint64_t off, uint64_t size, bool shader)
{
    if ((!shader && (h->flags & NVN_POOL_SHADER_CODE)) ||
        !__atomic_load_n(&h->win, __ATOMIC_ACQUIRE) || !o2n_spin_trylock(&g_nvn.lock)) {
        return 0;
    }
    uint64_t gpu = 0;
    uint64_t w = off >> NVN_RANGE_SHIFT;
    NvnRange **win = __atomic_load_n(&h->win, __ATOMIC_ACQUIRE);
    if (win && w < h->nwin) {
        if (!nvn_range_retire_pool(h)) {
            NvnRange *e = __atomic_load_n(&win[w], __ATOMIC_ACQUIRE);
            if (e && e->lo <= off && off < e->hi && size <= e->hi - off) {
                gpu = e->gpu + (off - e->lo);
            }
        }
        if (!shader && !gpu && h->pins) {
            const O2nNvnWindowPins *pins = __atomic_load_n(&h->pins[w], __ATOMIC_ACQUIRE);
            gpu = o2n_nvn_window_gpu(pins, off, size);
        }
    }
    o2n_spin_unlock(&g_nvn.lock);
    return gpu;
}

O2N_POOL_REGS
static uint64_t slot_range_addr(uint32_t slot, int64_t off, uint64_t size, bool standin,
                                bool from_cpu, bool replay)
{
    NvnPoolHost *h = slot && slot <= NVN_MAX_POOLS ? &g_nvn.pools[slot - 1] : NULL;
    if (!h || off < 0) {
        return 0;
    }
    if (!size) {
        size = 1;
    }
    /* An address into a virtual pool goes out: MapVirtual maps every later
       run at once (nvn_vpool.c). A virtual pool with runs still to map asks
       the service thread, which maps the ones under the range first. */
    if ((h->flags & NVN_POOL_VIRTUAL) && !__atomic_load_n(&h->vraw, __ATOMIC_RELAXED)) {
        /* Either MapVirtual sees this address request or we see its
           in-progress vpend and ask the service to finish the mapping. */
        __atomic_store_n(&h->vraw, 1, __ATOMIC_RELAXED);
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
    }
    if (nvn_pool_address_ready(&h->state, &h->vpend)) {
        if ((uint64_t)off >= h->size || size > h->size - (uint64_t)off) {
            return 0;
        }
        uint64_t gpu = h->gpu;
        return (h->flags & NVN_POOL_SHADER_CODE) && gpu == NVN_SHADER_POOL_GPU(slot)
                   ? gpu + (uint64_t)off : o2n_nvn_image_address(gpu, (uint64_t)off, size);
    }
    /* A shader code pool's partial blocks (its data's, made by textures
       before the pool had its address) never go out here: the game names
       shaders by the addresses it is told, and those must stay made up
       (nvn_priv.h NVN_SHADER_POOL_GPU). Fast Fusion, seen on hardware: a
       buffer address from a partial block named a shader's code, which then
       could not be keyed. The service thread gives the pool its address. */
    /* Never read a retireable block through the ordinary window. A
       service-pinned buffer stays live until the whole pool is destroyed. */
    uint64_t cached = window_address(h, (uint64_t)off, size, false);
    if (cached) {
        return cached;
    }
    NvnCall c;
    o2n_memset(&c, 0, sizeof(c));
    c.op = NC_RANGE;
    c.a[0] = slot;
    c.a[1] = (uint64_t)off;
    c.a[2] = size;
    c.a[4] = standin;
    c.a[5] = from_cpu;
    if (replay) {
        o2n_nvn_service(&c);
    } else {
        rpc(&c);
    }
    return c.a[3];
}

/* The same for the game's pool object p. */
static uint64_t range_addr(const NvnPool *p, int64_t off, uint64_t size, bool standin)
{
    return pool_host(p) ? slot_range_addr(p->slot, off, size, standin, false, false) : 0;
}

static void range_note_buffer(const NvnPool *p, int64_t off, uint64_t size)
{
    NvnPoolHost *h = pool_host(p);
    if (h && off >= 0 && size && nvn_range_retire_pool(h)) {
        NvnCall c = {.op = NC_RANGE, .a = {p->slot, (uint64_t)off, size, 0, NVN_RANGE_NOTE_BUFFER}};
        rpc(&c);
    }
}

/* For an address that goes to the GPU: as slot_range_addr, but in a shader
   code pool its partial blocks instead of the made-up address that names its
   shaders (nvn_priv.h NVN_SHADER_POOL_GPU). */
O2N_POOL_REGS
static uint64_t slot_data_addr(uint32_t slot, int64_t off, uint64_t size, bool standin,
                                bool from_cpu, bool replay)
{
    NvnPoolHost *h = slot && slot <= NVN_MAX_POOLS ? &g_nvn.pools[slot - 1] : NULL;
    if (!h || off < 0 || !(h->flags & NVN_POOL_SHADER_CODE)) {
        return slot_range_addr(slot, off, size, standin, from_cpu, replay);
    }
    if (!size) {
        size = 1;
    }
    uint64_t cached = window_address(h, (uint64_t)off, size, true);
    if (cached) {
        return cached;
    }
    NvnCall c;
    o2n_memset(&c, 0, sizeof(c));
    c.op = NC_RANGE;
    c.a[0] = slot;
    c.a[1] = (uint64_t)off;
    c.a[2] = size;
    c.a[4] = NVN_RANGE_DATA | (standin ? NVN_RANGE_STANDIN : 0u);
    c.a[5] = from_cpu;
    if (replay) {
        o2n_nvn_service(&c);
    } else {
        rpc(&c);
    }
    return c.a[3];
}

static uint64_t data_addr(const NvnPool *p, int64_t off, uint64_t size, bool standin)
{
    return pool_host(p) ? slot_data_addr(p->slot, off, size, standin, false, false) : 0;
}

/* A made-up shader code pool address in a buffer address the game gives a
   command (a buffer of that pool, nvnBufferGetAddress): the GPU memory of
   those bytes. Returns a unchanged if it names no such pool's memory. */
static uint64_t shader_pool_data(uint64_t a, uint64_t n, const char *what, bool replay)
{
    uint64_t slot = (a - (1ull << 40)) >> 32, off = a & 0xFFFFFFFFull;
    const NvnPoolHost *h = slot && slot <= NVN_MAX_POOLS ? &g_nvn.pools[slot - 1] : NULL;
    if (!h || !__atomic_load_n(&h->used, __ATOMIC_ACQUIRE) ||
        !(h->flags & NVN_POOL_SHADER_CODE) || __atomic_load_n(&h->state, __ATOMIC_ACQUIRE) != 1 ||
        h->gpu != NVN_SHADER_POOL_GPU(slot) || off >= h->size || n > h->size - off) {
        ONCE("NVN: %s: address 0x%lx lies where shader code pools are named but in none of "
             "them; the address is left as it is",
             what, (unsigned long)a);
        return a;
    }
    uint64_t g = slot_data_addr((uint32_t)slot, (int64_t)off, n, true, false, replay);
    static bool noted;
    if (!__atomic_exchange_n(&noted, true, __ATOMIC_RELAXED)) {
        O2N_INFO("NVN: %s: address 0x%lx is data in shader code pool %u (+ 0x%lx); used as its "
                 "GPU address 0x%lx (0x%lx bytes)",
                 what, (unsigned long)a, (unsigned)slot, (unsigned long)off, (unsigned long)g,
                 (unsigned long)n);
    }
    return g ? g : a;
}

/* --- buffer addresses that are CPU pointers -----------------------------------
 *
 * A Switch 2 maps a pool whose memory the game provides at that memory's own
 * address on the GPU too (o2n/nvn_vmap.h), so a game may give a command a
 * buffer's mapped pointer instead of its GPU address (a movie player may
 * copy its pictures so). Here pools have GPU addresses of their
 * own; such an address is moved to the pool's GPU address over the bytes the
 * command touches: in copies, ClearBuffer, uniform, storage and vertex
 * buffer binds, index buffers, indirect and multi-draw arguments, indirect
 * dispatch, counter and value reports and UpdateUniformBuffer. g_cpu_map has a bit per
 * 2 MiB of the 39-bit address space that pool memory has touched so far
 * (bits are only set; g_cpu_far: some pool lies above it), g_pool_top is the
 * highest pool slot used so far: an address leaves at one bit test unless
 * pool memory shares its 2 MiB. The game's heap and modules are placed
 * above deko3d's GPU address range (o2n_loader_find), but not when there is
 * no room or the heap is not aliased, so a bound on the addresses alone
 * would not sort them. With pool memory inside that range, most of the
 * game's GPU addresses pass the bit test: they are found in g_nvn_gpu_spans
 * (a binary search over the GPU blocks the runtime gave) before any walk
 * over the pools: walking every pool and its windows for each of them is
 * far too slow at tens of thousands of binds a frame. */
#define CPU_GRAIN_SHIFT 21
#define CPU_GRAINS (1ull << (39 - CPU_GRAIN_SHIFT))
static uint64_t g_cpu_map[CPU_GRAINS / 64];
static bool g_cpu_far;
static uint32_t g_pool_top;

static void cpu_span_note(uint32_t slot, const void *mem, uint64_t size)
{
    uint64_t lo = (uint64_t)(uintptr_t)mem;
    if (mem && size) {
        uint64_t last = (lo + size - 1) >> CPU_GRAIN_SHIFT;
        for (uint64_t g = lo >> CPU_GRAIN_SHIFT; g <= last; g++) {
            if (g >= CPU_GRAINS) {
                __atomic_store_n(&g_cpu_far, true, __ATOMIC_RELEASE);
                break;
            }
            __atomic_fetch_or(&g_cpu_map[g / 64], 1ull << (g % 64), __ATOMIC_RELEASE);
        }
    }
    uint32_t t = __atomic_load_n(&g_pool_top, __ATOMIC_RELAXED);
    while (slot > t && !__atomic_compare_exchange_n(&g_pool_top, &t, slot, true,
                                                    __ATOMIC_RELEASE, __ATOMIC_RELAXED)) {
    }
}

O2nSpanSet g_nvn_gpu_spans;
uint64_t g_nvn_addr_slow, g_nvn_addr_walks, g_nvn_addr_ticks;

/* Whether a lies in a GPU mapping the runtime gave the game: a pool's
   whole-pool block (a virtual pool's range, a shader code pool's address)
   or one of its partial blocks. The index answers with a binary search;
   the walk over every pool and its blocks is left for when it cannot. The
   index also holds partial blocks a larger one replaced in the window index. */
bool o2n_nvn_gpu_given_range(uint64_t a, uint64_t size)
{
    O2nSpan span;
    int r = o2n_spanset_find_span(&g_nvn_gpu_spans, a, &span);
    if (r >= 0) {
        return r == 1 && span.tag && span.tag <= NVN_MAX_POOLS && size <= span.hi - a &&
               __atomic_load_n(&g_nvn.pools[span.tag - 1].used, __ATOMIC_ACQUIRE);
    }
    __atomic_add_fetch(&g_nvn_addr_walks, 1, __ATOMIC_RELAXED);
    uint32_t top = __atomic_load_n(&g_pool_top, __ATOMIC_ACQUIRE);
    bool found = false;
    o2n_spin_lock(&g_nvn.lock);
    for (uint32_t i = 0; i < top && !found; i++) {
        NvnPoolHost *h = &g_nvn.pools[i];
        if (!__atomic_load_n(&h->used, __ATOMIC_ACQUIRE)) {
            continue;
        }
        if (__atomic_load_n(&h->state, __ATOMIC_ACQUIRE) == 1 && h->gpu && a >= h->gpu &&
            a - h->gpu < h->size && size <= h->size - (a - h->gpu)) {
            found = true;
            break;
        }
        for (const NvnRange *e = h->ranges; e && !found; e = e->next) {
            found = !e->disp_only && a >= e->gpu && a - e->gpu < e->hi - e->lo &&
                    size <= e->hi - e->lo - (a - e->gpu);
        }
    }
    o2n_spin_unlock(&g_nvn.lock);
    return found;
}

bool o2n_nvn_gpu_given(uint64_t a)
{
    return o2n_nvn_gpu_given_range(a, 1);
}

/* Keep the high-water mark for already recorded commands. The largest
   failed pool is a candidate, never proof of which pool produced an offset. */
uint64_t g_nvn_failed_size;
static O2nSpin g_failed_lock = O2N_SPIN_INIT;
static uint32_t g_failed_slot, g_failed_flags;
static uintptr_t g_failed_caller;

O2N_POOL_REGS
static void failed_pool(const NvnPool *p, uintptr_t caller)
{
    if (p->size <= __atomic_load_n(&g_nvn_failed_size, __ATOMIC_ACQUIRE)) {
        return;
    }
    o2n_spin_lock(&g_failed_lock);
    if (p->size > __atomic_load_n(&g_nvn_failed_size, __ATOMIC_RELAXED)) {
        g_failed_slot = p->slot;
        g_failed_flags = p->flags;
        g_failed_caller = caller;
        __atomic_store_n(&g_nvn_failed_size, p->size, __ATOMIC_RELEASE);
    }
    o2n_spin_unlock(&g_failed_lock);
}

O2N_POOL_REGS
void o2n_nvn_bad_note(O2nBadBuffer kind, uint64_t offset)
{
    static const char *const names[] = {"vertex", "index", "uniform", "storage", "indirect",
                                        "shader", "transfer", "draw", "dispatch"};
    static uint32_t counts[O2N_BAD_COUNT];
    uint32_t count = __atomic_add_fetch(&counts[kind], 1, __ATOMIC_RELAXED);
    if (count & (count - 1)) {
        return;
    }
    if (kind == O2N_BAD_DISPATCH && offset == O2N_NVN_DESCRIPTOR_SKIP) {
        return;
    }
    if (kind == O2N_BAD_DRAW || kind == O2N_BAD_DISPATCH) {
        O2N_ERR("NVN: skipped %s #%u due to invalid buffer", names[kind], count);
        return;
    }
    o2n_spin_lock(&g_failed_lock);
    uint32_t slot = g_failed_slot, flags = g_failed_flags;
    uintptr_t caller = g_failed_caller;
    uint64_t size = __atomic_load_n(&g_nvn_failed_size, __ATOMIC_RELAXED);
    o2n_spin_unlock(&g_failed_lock);
    O2N_ERR("NVN: skipped %s #%u offset 0x%lx, largest failed pool %u flags 0x%x "
            "size 0x%lx caller 0x%lx", names[kind], count, (unsigned long)offset,
            slot, flags, (unsigned long)size, (unsigned long)caller);
}

O2N_POOL_REGS
bool o2n_nvn_bad_buffer(uint64_t addr, uint64_t limit, O2nBadBuffer kind)
{
    if (!o2n_nvn_bad_offset(addr, limit, o2n_nvn_gpu_given)) {
        return false;
    }
    o2n_nvn_bad_note(kind, addr);
    return true;
}

/* Whether pool memory shares a's 2 MiB (or, above the map, lies there). An
   acquire only then, for the pools read next: nearly every address of a draw
   misses, and an acquire may wait (slot_range_addr). */
static bool cpu_grain_hit(uint64_t a)
{
    uint64_t g = a >> CPU_GRAIN_SHIFT;
    bool hit = g >= CPU_GRAINS
                   ? __atomic_load_n(&g_cpu_far, __ATOMIC_RELAXED)
                   : (__atomic_load_n(&g_cpu_map[g / 64], __ATOMIC_RELAXED) >> (g % 64)) & 1;
    if (hit) {
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
    }
    return hit;
}

/* The pool (1-based slot) whose memory holds the bytes [a, a + n) (*off
   their offset), 0 if none does. *cross: one holds where they begin but not
   where they end. */
uint32_t o2n_nvn_cpu_pool(uint64_t a, uint64_t n, uint64_t *off, bool *cross)
{
    *cross = false;
    if (!cpu_grain_hit(a)) {
        return 0;
    }
    uint32_t top = __atomic_load_n(&g_pool_top, __ATOMIC_ACQUIRE);
    for (uint32_t i = 0; i < top; i++) {
        const NvnPoolHost *h = &g_nvn.pools[i];
        if (!__atomic_load_n(&h->used, __ATOMIC_ACQUIRE) || (h->flags & NVN_POOL_VIRTUAL)) {
            continue;
        }
        uint32_t r = o2n_cpuaddr_in_pool(a, n, (uint64_t)(uintptr_t)h->cpu, h->size, off);
        if (r == O2N_CPUADDR_IN) {
            return i + 1;
        }
        *cross |= r == O2N_CPUADDR_CROSS;
    }
    return 0;
}

/* A buffer address the game gives the command named what, over n bytes, as a
   GPU address (see above). *noted keeps the entry's one info line. shrink:
   bytes that begin in a pool's memory and end past it are moved over their
   first byte instead of not at all (index buffers: what the GPU reads past
   the pool's end is wrong either way, the rest is right). */
static uint64_t game_buf_addr_slow(uint64_t a, uint64_t n, const char *what, bool *noted,
                                   bool shrink, bool replay);

static uint64_t buf_addr(uint64_t a, uint64_t n, const char *what, bool *noted, bool shrink,
                         bool replay)
{
    if (a - NVN_SHADER_POOL_LO < NVN_SHADER_POOL_HI - NVN_SHADER_POOL_LO) {
        return shader_pool_data(a, n, what, replay); /* above the GPU's 40 bits */
    }
    if (!cpu_grain_hit(a)) {
        return a; /* no pool memory in its 2 MiB: one bit test */
    }
    uint64_t t0 = armGetSystemTick();
    uint64_t r = game_buf_addr_slow(a, n, what, noted, shrink, replay);
    __atomic_add_fetch(&g_nvn_addr_slow, 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&g_nvn_addr_ticks, armGetSystemTick() - t0, __ATOMIC_RELAXED);
    return r;
}

static uint64_t game_buf_addr(uint64_t a, uint64_t n, const char *what, bool *noted)
{
    return buf_addr(a, n, what, noted, false, false);
}

static uint64_t game_idx_addr(uint64_t a, uint64_t n, const char *what, bool *noted)
{
    return buf_addr(a, n, what, noted, true, false);
}

/* A GPU address the runtime gave stays as it is, whether or not pool memory
   lies at the same number; only the rest is looked up in the pools' memory. */
static uint64_t game_buf_addr_slow(uint64_t a, uint64_t n, const char *what, bool *noted,
                                   bool shrink, bool replay)
{
    uint64_t off = 0;
    bool cross;
    if (o2n_nvn_gpu_given(a)) {
        static uint32_t looks; /* the note below: only the first few look */
        if (__atomic_add_fetch(&looks, 1, __ATOMIC_RELAXED) <= 16 &&
            o2n_nvn_cpu_pool(a, n, &off, &cross)) {
            NOTE_ONCE("NVN: %s: address 0x%lx is both a pool's memory and a GPU address the "
                      "runtime gave the game; used as the GPU address",
                      what, (unsigned long)a);
        }
        return a;
    }
    uint32_t slot = o2n_nvn_cpu_pool(a, n, &off, &cross);
    if (!slot && !cross) {
        return a;
    }
    if (!slot && shrink) {
        ONCE("NVN: %s: 0x%lx bytes at 0x%lx begin in a pool's memory and end past it; the "
             "address is moved over its first byte",
             what, (unsigned long)n, (unsigned long)a);
        n = 1;
        slot = o2n_nvn_cpu_pool(a, n, &off, &cross);
    }
    if (!slot) {
        ONCE("NVN: %s: 0x%lx bytes at 0x%lx begin in a pool's memory and end past it; the "
             "address is left as it is",
             what, (unsigned long)n, (unsigned long)a);
        return a;
    }
    nvn_pool_mixed(&g_nvn.pools[slot - 1]); /* the command may write there */
    uint64_t g = slot_data_addr(slot, (int64_t)off, n, true, true, replay);
    if (!__atomic_exchange_n(noted, true, __ATOMIC_RELAXED)) {
        /* What the CPU sees in the middle of the bytes now: a movie player
           may fill its source just before the copy, so a GPU result that
           differs from it means the GPU reads other memory. A pool the
           CPU may not touch is not read (its pages may be given back). */
        if (n >= sizeof(uint32_t) && !(g_nvn.pools[slot - 1].flags & NVN_POOL_CPU_NO_ACCESS)) {
            uint64_t m = (a + n / 2) & ~3ull;
            if (m < a || m - a > n - sizeof(uint32_t)) {
                return g ? g : a;
            }
            O2N_INFO("NVN: %s: address 0x%lx is pool %u's memory + 0x%lx (a Switch 2 maps the "
                     "pool there on the GPU too); used as its GPU address 0x%lx (0x%lx bytes; "
                     "the word at +0x%lx reads %08x now)",
                     what, (unsigned long)a, slot, (unsigned long)off, (unsigned long)g,
                     (unsigned long)n, (unsigned long)(m - a),
                     *(const volatile uint32_t *)(uintptr_t)m);
        } else {
            O2N_INFO("NVN: %s: address 0x%lx is pool %u's memory + 0x%lx (a Switch 2 maps the "
                     "pool there on the GPU too); used as its GPU address 0x%lx (0x%lx bytes)",
                     what, (unsigned long)a, slot, (unsigned long)off, (unsigned long)g,
                     (unsigned long)n);
        }
    }
    return g ? g : a;
}

/* The pool (1-based slot) whose GPU block holds gpu by the index of GPU
   blocks, which holds every pool's whole-pool block and range blocks: 0 none,
   -1 the index cannot say (walk the pools). With diagnostics on, texture
   descriptors are read for each draw, and walking thousands of pools for
   each would take most of the service thread's time. */
int o2n_nvn_gpu_pool(uint64_t gpu)
{
    uint32_t slot = 0;
    int r = o2n_spanset_find(&g_nvn_gpu_spans, gpu, &slot);
    return r < 0 ? -1 : r == 1 && slot <= nvn_pools_top() ? (int)slot : 0;
}

/* The CPU address of a GPU address inside a pool that has a memory block. */
const uint8_t *o2n_nvn_gpu_to_cpu(uint64_t gpu, uint64_t size)
{
    int slot = o2n_nvn_gpu_pool(gpu);
    if (!slot) {
        return 0;
    }
    for (uint32_t i = slot > 0 ? (uint32_t)slot - 1 : 0, ptop = slot > 0 ? (uint32_t)slot : nvn_pools_top();
         i < ptop; i++) {
        NvnPoolHost *h = &g_nvn.pools[i];
        if (h->used && h->cpu && __atomic_load_n(&h->state, __ATOMIC_ACQUIRE) == 1 &&
            gpu >= h->gpu && gpu - h->gpu + size <= h->size) {
            return h->cpu + (gpu - h->gpu);
        }
    }
    return 0;
}

/* Mixed shader/data pools expose real addresses to native global loads.
   Accept both whole blocks and partial mappings. Never guess a pool from
   the low address bits: its slot can be recycled after finalization. */
static const uint8_t *shader_storage(uint64_t gpu, uint64_t size, uint32_t *slot)
{
    O2nSpan sp;
    uint64_t off;
    int found = o2n_spanset_find_span(&g_nvn_gpu_spans, gpu, &sp);
    if (found == 1 && sp.tag && sp.tag <= NVN_MAX_POOLS && sp.aux != NVN_SPAN_OFF_NONE) {
        NvnPoolHost *h = &g_nvn.pools[sp.tag - 1];
        if (__atomic_load_n(&h->used, __ATOMIC_ACQUIRE) && h->cpu &&
            o2n_shader_offset(gpu, size, sp.lo, sp.hi - sp.lo, (uint64_t)sp.aux << 12,
                              h->size, &off)) {
            *slot = sp.tag;
            return h->cpu + off;
        }
        return NULL;
    }
    const uint8_t *code = NULL;
    o2n_spin_lock(&g_nvn.lock);
    for (uint32_t i = 0, top = nvn_pools_top(); i < top && !code; i++) {
        NvnPoolHost *h = &g_nvn.pools[i];
        if (!h->used || !h->cpu) {
            continue;
        }
        if (__atomic_load_n(&h->state, __ATOMIC_ACQUIRE) == 1 &&
            o2n_shader_offset(gpu, size, h->gpu, h->size, 0, h->size, &off)) {
            code = h->cpu + off;
        }
        for (NvnRange *e = h->ranges; e && !code; e = e->next) {
            if (!e->disp_only && o2n_shader_offset(gpu, size, e->gpu, e->hi - e->lo,
                                                    e->lo, h->size, &off)) {
                code = h->cpu + off;
            }
        }
        if (code) {
            *slot = i + 1;
        }
    }
    o2n_spin_unlock(&g_nvn.lock);
    return code;
}

/* gpu_cached_pools (o2n/config.h). The Switch 2 NVN driver's
   nvnMemoryPoolFlushMappedRange and InvalidateMappedRange return at once
   (both are a bare ret), so its games treat CPU-cached pools as coherent
   with the GPU and write them without a flush: a game may have no
   CPU-uncached pool at all. The Switch 1's GPU does not see the CPU's
   caches, so a write still in a cache line never reaches it. Uncached (the
   default) maps such pools uncached for the CPU in their GPU memory blocks,
   as the Switch 1 maps a CPU-uncached pool: writes go to memory, reads are
   slow. Pools the GPU never uses (shader code, command memory: the
   runtime's own records) get no memory block and stay cached. Here, in
   game-thread code, as the game's flush calls (cache_flush) read it. */
static uint32_t g_cached_pools;

void o2n_nvn_set_cached_pools(uint32_t mode)
{
    g_cached_pools = mode;
}

bool o2n_nvn_pool_cpu_cached(uint32_t flags)
{
    return (flags & NVN_POOL_CPU_CACHED) && g_cached_pools == O2N_CACHED_POOLS_CACHED;
}

/* Set when the kernel kept a GPU memory block over a game pool cached for
   the CPU (nvn_dk.c pool_attr_check; libnx ignores the refusal, as when a
   page of the range was in an IPC call): from then on the game's flushes
   of CPU-cached pools run. */
static bool g_cached_left;

void o2n_nvn_cached_pool_left(void)
{
    __atomic_store_n(&g_cached_left, true, __ATOMIC_RELAXED);
}

static void cache_flush(const NvnPool *p, int64_t off, size_t n)
{
    NvnPoolHost *h = pool_host(p);
    /* With gpu_cached_pools = uncached (the default) there is nothing to
       clean or invalidate: memory a GPU block covers is uncached for the
       CPU, and memory no block covers is cleaned when one is made (libnx's
       nvMapCreate, and the kernel when it changes the attribute). Unless a
       block stayed cached (g_cached_left). */
    bool cached = o2n_nvn_pool_cpu_cached(h ? h->flags : 0) ||
                  (h && (h->flags & NVN_POOL_CPU_CACHED) &&
                   __atomic_load_n(&g_cached_left, __ATOMIC_RELAXED));
    if (!h || !h->cpu || !cached || off < 0 || (uint64_t)off >= h->size || !n) {
        return; /* no CPU memory (a virtual pool) or nothing cached */
    }
    if (n > h->size - (uint64_t)off) {
        n = (size_t)(h->size - (uint64_t)off);
    }
    /* Lazy memory not mapped yet holds nothing to clean, and dc civac there
       faults and maps it: a flush of a large new pool would map all of it
       and can run out of memory. Only mapped chunks are flushed. */
    const O2nCommit *c = &g_o2n_commit;
    uint64_t a = (uint64_t)(uintptr_t)(h->cpu + off), end = a + n;
    if (!o2n_commit_inside(c, a)) {
        dcache_flush(h->cpu + off, n);
        return;
    }
    uint64_t ch = 1ull << c->shift, run = 0;
    for (; a < end; a = (a & ~(ch - 1)) + ch) {
        bool m = o2n_commit_mapped(c, a);
        if (m && !run) {
            run = a;
        } else if (!m && run) {
            dcache_flush((void *)(uintptr_t)run, a - run);
            run = 0;
        }
    }
    if (run) {
        dcache_flush((void *)(uintptr_t)run, end - run);
    }
}

/* --- watched textures: how their data arrives (diagnostic) --------------------
 *
 * Watched are packaged textures and block-compressed ones (asset data). Data
 * the game puts into a texture's storage itself (a CPU write or a raw buffer
 * copy) is tiled for the Switch 2, whose GOBs swap offset bits 5 and 6
 * against the X1 (the 32-byte chunks at +32 and +64 of every 128 bytes trade
 * places); data written through the GPU or WriteTexels is tiled by whoever
 * writes it. Converting needs the moment the data is in the storage, and the
 * game writes it after nvnTextureInitialize (its loader allocates the
 * storage just before). This tracker finds out how:
 * a signature of the first 4 KiB of the storage is taken at init and compared
 * at the first registration, at each supervisor status tick and at the stop
 * (a CPU write, flushed or not), and GPU writes into the storage are noted (a
 * buffer copy over its address range, or a texture-targeted copy or
 * WriteTexels, which the GPU or the runtime tiles itself). The first
 * PKG_TRACK watched textures are tracked; nothing is changed. */

#define PKG_TRACK 256
#define PKG_SAMPLE 4096u
#define PKG_ZERO_INIT 0x1u   /* first bytes zero at nvnTextureInitialize */
#define PKG_REGISTERED 0x2u  /* registered in a texture pool */
#define PKG_DATA_AT_REG 0x4u /* changed since init by the first registration */
#define PKG_FLUSHED 0x8u     /* a FlushMappedRange covered its storage */
#define PKG_COPIED 0x10u     /* a CopyBufferToBuffer wrote into its storage */
#define PKG_CHANGED 0x20u    /* the first bytes differ from init (any check) */
#define PKG_TEX_WRITE 0x40u  /* a texture-targeted copy or WriteTexels wrote it */
#define PKG_LOG_FIRST 8u     /* per-texture lines for the first eight only */

typedef struct {
    const NvnPool *pool; /* the game's object: read only on the game thread at init */
    uint32_t tex_slot, generation;
    uint32_t pool_slot;
    uint32_t pool_serial; /* the runtime's pool record's serial at init */
    const uint8_t *cpu;   /* NULL: not CPU-visible */
    uint64_t off, size, gpu;
    uint64_t sig; /* signature of the first bytes at init (0: all zero) */
    uint32_t state;
    uint32_t ready; /* set (release) once the fields above are filled */
} PkgTrack;

static PkgTrack g_pkg[PKG_TRACK];

static bool pkg_watched(const NvnTex *t)
{
    return t->has_layout || format_block_w(t->format) > 1;
}
static uint32_t g_pkg_n; /* entries claimed */
/* Pool slots (0: a slot out of range) some entry lies in, set when the
   entry is made (entries stay): a game's flush of any other pool walks
   none of them. */
static uint8_t g_pkg_in_pool[NVN_MAX_POOLS + 1];
static uint32_t g_pkg_total;
static uint32_t g_pkg_events; /* bumped on every state change, for the status line */
static uint32_t g_pkg_ticks;  /* supervisor status checks so far */

/* The filled entry i, or NULL. */
static PkgTrack *pkg_entry(uint32_t i)
{
    return __atomic_load_n(&g_pkg[i].ready, __ATOMIC_ACQUIRE) ? &g_pkg[i] : NULL;
}

static uint32_t pkg_count(void)
{
    uint32_t n = __atomic_load_n(&g_pkg_n, __ATOMIC_RELAXED);
    return n < PKG_TRACK ? n : PKG_TRACK;
}

/* Sets bits in an entry's state; returns the bits that were already set. */
static uint32_t pkg_mark(PkgTrack *e, uint32_t bits)
{
    uint32_t old = __atomic_fetch_or(&e->state, bits, __ATOMIC_RELAXED);
    if ((old & bits) != bits) {
        __atomic_add_fetch(&g_pkg_events, 1, __ATOMIC_RELAXED);
    }
    return old;
}

/* Signature of the first 4 KiB (or less) of a storage range; 0 only when all
   of it is zero (or practically never otherwise). */
static uint64_t pkg_sig(const uint8_t *p, uint64_t n)
{
    if (!p) {
        return 0;
    }
    return o2n_s2tile_sig(p, n < PKG_SAMPLE ? n : PKG_SAMPLE);
}

/* Whether the entry's pool is still the one it was made on. Asked from the
   runtime's own pool record: the supervisor thread must not read the game's
   NvnPool object, whose memory the game may have freed and unmapped. */
static bool pkg_pool_alive(const PkgTrack *e)
{
    uint32_t s = e->pool_slot;
    if (!s || s > NVN_MAX_POOLS) {
        return false;
    }
    const NvnPoolHost *h = &g_nvn.pools[s - 1];
    return __atomic_load_n(&h->used, __ATOMIC_ACQUIRE) &&
           __atomic_load_n(&h->serial, __ATOMIC_RELAXED) == e->pool_serial;
}

/* Whether the bytes pkg_check reads (the signature sample, and the 72 bytes
   of its log line) are mapped readable now. The supervisor thread has no
   fault handler for lazy or given-back memory of a live pool. */
static bool pkg_mapped(const PkgTrack *e)
{
    uint64_t want = e->size < PKG_SAMPLE ? e->size : PKG_SAMPLE;
    want = ((want < 72 ? 72 : want) + 15) & ~15ull; /* as pkg_check's safe copy reads */
    uint64_t a = (uint64_t)(uintptr_t)e->cpu, end = a + want;
    while (a < end) {
        MemoryInfo mi;
        u32 pi;
        /* Mapped for the GPU (DeviceShared) or uncached for the CPU (the
           default gpu_cached_pools) is still plain memory to read;
           IPC-locked or borrowed is passed over. */
        if (R_FAILED(svcQueryMemory(&mi, &pi, a)) || !(mi.perm & Perm_R) || mi.type == 0 ||
            mi.addr + mi.size <= a ||
            (mi.attr & ~(u32)(MemAttr_IsDeviceMapped | MemAttr_IsUncached))) {
            return false;
        }
        a = mi.addr + mi.size;
    }
    return true;
}

const char *o2n_nvn_unflushed(uint32_t slot, const NvnTexHost *t)
{
    for (uint32_t i = pkg_count(); i; i--) {
        PkgTrack *e = pkg_entry(i - 1);
        if (e && e->tex_slot == slot && e->generation == t->gen && e->pool_slot == t->pool &&
            e->pool_serial == t->pool_serial && e->off == (uint64_t)t->poff && e->cpu) {
            uint32_t s = __atomic_load_n(&e->state, __ATOMIC_RELAXED);
            return (s & PKG_CHANGED) && !(s & (PKG_FLUSHED | PKG_COPIED | PKG_TEX_WRITE))
                       ? "yes" : "not observed";
        }
    }
    return "unknown";
}

static void pkg_summary(const char *why)
{
    uint32_t n = pkg_count();
    uint32_t zi = 0, reg = 0, dr = 0, ch = 0, fl = 0, cp = 0, tw = 0, unconv = 0;
    for (uint32_t i = 0; i < n; i++) {
        PkgTrack *e = pkg_entry(i);
        if (!e) {
            continue;
        }
        uint32_t s = __atomic_load_n(&e->state, __ATOMIC_RELAXED);
        zi += !!(s & PKG_ZERO_INIT);
        reg += !!(s & PKG_REGISTERED);
        dr += !!(s & PKG_DATA_AT_REG);
        ch += !!(s & PKG_CHANGED);
        fl += !!(s & PKG_FLUSHED);
        cp += !!(s & PKG_COPIED);
        tw += !!(s & PKG_TEX_WRITE);
        /* This tracks writes, not the outcome of a later sampled bind. */
        unconv += e->cpu && (s & PKG_CHANGED) &&
                  !(s & (PKG_FLUSHED | PKG_COPIED | PKG_TEX_WRITE));
    }
    static bool unconv_said;
    if (unconv && !__atomic_exchange_n(&unconv_said, true, __ATOMIC_RELAXED)) {
        for (uint32_t i = 0, logged = 0; i < n && logged < 16; i++) {
            PkgTrack *e = pkg_entry(i);
            if (!e || !e->cpu) {
                continue;
            }
            uint32_t state = __atomic_load_n(&e->state, __ATOMIC_RELAXED);
            if ((state & PKG_CHANGED) && !(state & (PKG_FLUSHED | PKG_COPIED | PKG_TEX_WRITE))) {
                O2N_INFO("NVN: unflushed slot=%u pool=%u/%u+%lx bytes=%lu", e->tex_slot,
                         e->pool_slot, e->pool_serial, (unsigned long)e->off, (unsigned long)e->size);
                logged++;
            }
        }
        O2N_INFO("NVN: %u watched CPU-visible textures changed after init without a flush "
                 "(before accounting for bind conversion)",
                unconv);
    }
    O2N_INFO("NVN: watched textures (%s): %u made, %u tracked; empty at init %u; registered "
             "%u, changed by then %u; changed at any check %u; flushed by the game %u; GPU "
             "buffer copy into the storage %u; texture copy or WriteTexels %u",
             why, __atomic_load_n(&g_pkg_total, __ATOMIC_RELAXED), n, zi, reg, dr, ch, fl, cp,
             tw);
}

/* skip: bytes of levels left out at the storage's start (tex_cut): the
   entry watches the storage from the cut on, since those bytes are given
   back and a read would map them again. */
static void pkg_init(const NvnTex *t, uint64_t skip)
{
    uint32_t total = __atomic_add_fetch(&g_pkg_total, 1, __ATOMIC_RELAXED);
    if (total == 64 || total == 512 || total % 4096 == 0) {
        pkg_summary("so far");
    }
    const NvnPool *p = t->pool;
    if (!p || p->magic != NVN_POOL_MAGIC) {
        return;
    }
    uint32_t i = __atomic_fetch_add(&g_pkg_n, 1, __ATOMIC_RELAXED);
    if (i >= PKG_TRACK) {
        return;
    }
    PkgTrack *e = &g_pkg[i];
    e->pool = p;
    e->tex_slot = t->slot;
    const NvnTexHost *host = nvn_tex_host(t->slot);
    e->generation = host ? host->gen : 0;
    e->pool_slot = p->slot;
    e->pool_serial = p->slot && p->slot <= NVN_MAX_POOLS
                         ? __atomic_load_n(&g_nvn.pools[p->slot - 1].serial, __ATOMIC_RELAXED)
                         : 0;
    skip = skip < t->storage_size ? skip : 0;
    e->off = (uint64_t)t->off + skip;
    e->size = t->storage_size - skip;
    e->cpu = (p->flags & NVN_POOL_CPU_NO_ACCESS) || !p->mem ? NULL : p->mem + t->off + skip;
    e->gpu = t->gpu;
    e->sig = pkg_sig(e->cpu, e->size);
    e->state = e->cpu && !e->sig ? PKG_ZERO_INIT : 0;
    __atomic_store_n(&g_pkg_in_pool[p->slot <= NVN_MAX_POOLS ? p->slot : 0], 1,
                     __ATOMIC_RELAXED);
    __atomic_store_n(&e->ready, 1, __ATOMIC_RELEASE);
    if (i < PKG_LOG_FIRST) {
        O2N_INFO("NVN: watched texture %u (format 0x%x, %dx%d, %d levels, %s): pool %u flags "
                 "0x%x, offset 0x%lx, 0x%lx bytes, layout bytes %02x %02x; storage %s at init",
                 t->slot, t->format, t->width, t->height, t->levels,
                 t->has_layout ? "packaged" : "compressed", p->slot, p->flags,
                 (unsigned long)t->off, (unsigned long)t->storage_size, t->layout[0],
                 t->layout[1],
                 !e->cpu ? "not CPU-visible" : (e->state & PKG_ZERO_INIT) ? "empty" : "filled");
    }
}

/* Compares the entry's first bytes with init; logs the first change. when
   and tick (the supervisor's status count, 0 before the first) say where.
   safe: the supervisor's status check, which reads a copy made with the
   safe read (o2n_safe_copy, passed in) into its own buffer: a plain read of lazy
   memory that faults would take the supervisor itself into the lazy fault
   path, where a map that fails waits for the supervisor's own pass. */
static void pkg_check(PkgTrack *e, uint32_t i, const char *when, uint32_t tick,
                      int (*safe)(void *, const void *, size_t))
{
    if (!e->cpu || (__atomic_load_n(&e->state, __ATOMIC_RELAXED) & PKG_CHANGED)) {
        return;
    }
    static uint8_t copy[PKG_SAMPLE] __attribute__((aligned(16))); /* supervisor only */
    const uint8_t *b = e->cpu;
    uint64_t n = e->size;
    if (safe) {
        uint64_t want = n < PKG_SAMPLE ? n : PKG_SAMPLE;
        want = ((want < 72 ? 72 : want) + 15) & ~15ull; /* the safe copy reads 16 bytes a step */
        if (safe(copy, b, want) != 0) {
            return; /* not readable now: checked again at the next status */
        }
        b = copy;
        n = n < PKG_SAMPLE ? n : PKG_SAMPLE;
    }
    if (pkg_sig(b, n) == e->sig ||
        (pkg_mark(e, PKG_CHANGED) & PKG_CHANGED) || i >= PKG_LOG_FIRST) {
        return;
    }
    O2N_INFO("NVN: watched texture %u changed since init (%s, status tick %u): %08x %08x %08x "
             "%08x | +32: %08x %08x | +64: %08x %08x",
             e->tex_slot, when, tick, o2n_rd32(b), o2n_rd32(b + 4),
             o2n_rd32(b + 8), o2n_rd32(b + 12), o2n_rd32(b + 32), o2n_rd32(b + 36),
             o2n_rd32(b + 64), o2n_rd32(b + 68));
}

static void pkg_register(uint32_t tex_slot)
{
    uint32_t n = pkg_count();
    for (uint32_t i = 0; i < n; i++) {
        PkgTrack *e = pkg_entry(i);
        if (!e || e->tex_slot != tex_slot || (pkg_mark(e, PKG_REGISTERED) & PKG_REGISTERED)) {
            continue;
        }
        bool before = __atomic_load_n(&e->state, __ATOMIC_RELAXED) & PKG_CHANGED;
        pkg_check(e, i, "at its first registration",
                  __atomic_load_n(&g_pkg_ticks, __ATOMIC_RELAXED), NULL);
        if (!before && (__atomic_load_n(&e->state, __ATOMIC_RELAXED) & PKG_CHANGED)) {
            pkg_mark(e, PKG_DATA_AT_REG);
        } else if (i < PKG_LOG_FIRST) {
            O2N_INFO("NVN: watched texture %u registered; storage %s", tex_slot,
                     !e->cpu ? "not CPU-visible"
                     : before ? "changed before" : "as at init");
        }
        if (i == 15) {
            pkg_summary("16 tracked registered");
        }
    }
}

static void pkg_flush(const NvnPool *p, int64_t off, size_t n)
{
    if (!p || !__atomic_load_n(&g_pkg_in_pool[p->slot <= NVN_MAX_POOLS ? p->slot : 0],
                               __ATOMIC_RELAXED)) {
        return;
    }
    uint32_t cnt = pkg_count();
    for (uint32_t i = 0; i < cnt && p; i++) {
        PkgTrack *e = pkg_entry(i);
        if (e && e->pool_slot == p->slot && (uint64_t)off < e->off + e->size &&
            (uint64_t)off + n > e->off && !(pkg_mark(e, PKG_FLUSHED) & PKG_FLUSHED) &&
            i < PKG_LOG_FIRST) {
            O2N_INFO("NVN: watched texture %u: the game flushed its storage (CPU write)",
                     e->tex_slot);
        }
    }
}

static void pkg_copy(uint64_t dst, size_t n)
{
    uint32_t cnt = pkg_count();
    for (uint32_t i = 0; i < cnt; i++) {
        PkgTrack *e = pkg_entry(i);
        if (e && e->gpu && dst < e->gpu + e->size && dst + n > e->gpu &&
            !(pkg_mark(e, PKG_COPIED) & PKG_COPIED) && i < PKG_LOG_FIRST) {
            O2N_INFO("NVN: watched texture %u: a GPU buffer copy writes into its storage "
                     "(0x%lx bytes)",
                     e->tex_slot, (unsigned long)n);
        }
    }
}

/* --- Switch 2 tiled data the CPU writes ---------------------------------------
 *
 * The game loads its block-linear textures by writing their file data, which
 * its tools tiled for the Switch 2, straight into the storage and flushing
 * it. The Switch 2's GOBs swap offset bits 5 and 6 against the X1's (as an
 * emulator's decoder, NativeGobOffset, has it): of every 128 bytes, the
 * 32-byte chunks at +32 and +64 trade places. At the game's flush the
 * runtime exchanges them in place. Block heights and mip offsets are taken
 * to be equal (the runtime gives textures NVN's block heights, and NVN2 is
 * taken to pick the same ones).
 *
 * A texture is a candidate from nvnTextureInitialize until its whole storage
 * has been converted: block-linear, not a render target (COMPRESSIBLE,
 * DISPLAY), in a CPU-visible pool. It stops being one when the GPU writes it
 * (a texture copy, WriteTexels, a render target or image binding) or it is
 * finalized. A flush converts the part of a candidate's storage it covers;
 * the converted range is kept so no byte is exchanged twice, and a part the
 * exchange leaves unchanged (both chunks equal, zeros) does not count as
 * converted.
 *
 * A game may also write the data before nvnTextureInitialize and never
 * flush after. So an asset texture (packaged or block-compressed) whose
 * storage is not empty at init is converted there (raw_init), its whole
 * storage at once. Its mark after the exchange (RawMark: raw_sig's
 * samples and two probes) is kept twice: in the candidate, so a later flush
 * of the same data converts nothing and a flush of data the game wrote again
 * is converted as any; and in a table by CPU address, so a texture made again
 * over data already converted (after the first was finalized, or in a pool
 * made again over the same memory) is not exchanged a second time.
 *
 * Storage a flush converted whole goes into that table too (raw_flush). A
 * game may load a texture into the same storage more than once, each time
 * making the texture, writing the file's bytes and flushing. Without that
 * entry the next init would find the converted copy and exchange it back,
 * and the flush of the same bytes would then find nothing to convert. With
 * it, the init leaves the old copy, and the flush sees the new copy by the
 * probes below.
 *
 * The samples alone cannot tell converted data from the same data written
 * again in the Switch 2's order wherever the exchange changes nothing (both
 * chunks equal: flat colour). So the mark also keeps two probes: words of
 * 128-byte units whose chunks differ, as they read after the exchange. Data
 * counts as converted only where its samples and both probes match
 * (raw_holds): the same data in the Switch 2's order reads the probes'
 * words exchanged. Data with no unequal chunks has no
 * probe and never counts as converted (converting it again changes
 * nothing; other data written over it since is converted).
 *
 * A texture with levels left out (texture_size, tex_cut) is a candidate for
 * the part from the cut on only: that part is what is converted, signed and
 * compared, and the bytes of the levels left out are never read, since they
 * are given back after the texture's image is made (a read would map them
 * again as zero). Its entries keep where its storage starts (base, and the
 * table's cpu), so a texture made over the same storage still meets them. */

/*
 * tex_bind_convert: a third title writes textures after nvnTextureInitialize
 * and never flushes them (the Switch 2's GPU sees the CPU's caches): neither
 * of the two ways above converts those. Found by WhiteCoreWebUI in Ocarina of
 * Time (fork issue 1: 260x260 terrain heights and weights, spikes and steps in
 * the ground, magenta blocks), whose idea this is: the service thread looks at
 * a candidate when a command binds it, before the GPU gets the command. Here
 * it is done a GOB at a time (o2n/rawgob.h), so that a texture the game fills
 * in parts, or writes over in place, is exchanged exactly where it was
 * written. It is looked at once a present: whole at the first
 * RAW_BIND_WHOLE ones, then by samples (raw_bind_probe). */

#define RAW_BIND_WHOLE 4u
#define RAW_GOBS 65536u /* hashes: 32 MiB of textures converted at a bind */
#define RAW_BIND_PROBES 16u
#define RAW_LOG_FIRST 8u
#define RAW_LOG_MORE 32u /* lines for rarer events (raw_init, raw_flush) */

#endif /* !O2N_NVN_HOST_TEST */

/* What converted storage reads as (raw_mark, raw_holds). */
#define RAW_PROBES 2u
#define RAW_NO_PROBE 0xFFFFFFFFu
typedef struct {
    uint64_t sig; /* raw_sig after the exchange */
    /* Probes: the word index (from the storage's start) of a word at +32 of
       a 128-byte unit, a its value there and b the word 32 bytes on, with
       a != b; RAW_NO_PROBE: none. */
    uint32_t at[RAW_PROBES], a[RAW_PROBES], b[RAW_PROBES];
} RawMark;

typedef struct {
    uint32_t slot, generation, pool_slot, pool_serial;
    uint64_t off, end; /* the storage from its cut on (all of it if none), pool offsets */
    uint64_t lo, hi;   /* its converted part (lo == hi: none yet) */
    uint64_t gpu;
    RawMark mark; /* converted at init (raw_init): the storage after the exchange */
    uint64_t base; /* where the storage starts (off without the levels left out) */
    /* Converted at a bind (raw_bound): the hashes' first index (-1: none
       yet), presents left to look at all of it, raw_bind_probe of it at the last
       look, whether any GOB was exchanged; sig is then raw_sig after it, and
       cpu where base is. */
    uint64_t sig;
    int32_t gob;
    uint8_t whole;
    bool at_init, bound;
    bool again; /* raw_init found it converted before and left it */
    uint64_t flush_id, probe, cpu;
} RawTex;

_Static_assert((NVN_TEX_BLOCK * sizeof(NvnTexHost)) % _Alignof(RawTex) == 0,
               "raw texture slab alignment");

/* The dense table grows with the host texture slabs. Each live slot can
   register one candidate, so no live entry needs to be evicted. */
size_t o2n_nvn_raw_slab_bytes(void)
{
    return NVN_TEX_BLOCK * sizeof(RawTex);
}

static RawTex *raw_at(uint32_t i)
{
    NvnTexHost *slab = nvn_tex_host(i - i % NVN_TEX_BLOCK + 1);
    return (RawTex *)(slab + NVN_TEX_BLOCK) + i % NVN_TEX_BLOCK;
}

static O2nSpin g_raw_lock = O2N_SPIN_INIT;
static uint64_t g_raw_gone;

/* Independent of the host record, since that record is cleared on reuse.
   A producer must claim IDLE under g_raw_lock before accessing an untracked
   slot. BUSY covers both registration and table/alias ownership. Only the
   allocator opens a closed slot, after publishing its new generation. */
enum { RAW_SLOT_CLOSED, RAW_SLOT_IDLE, RAW_SLOT_BUSY };
static uint8_t g_raw_slots[NVN_TEX_CAPACITY];

static bool raw_slot_busy(uint32_t slot)
{
    return __atomic_load_n(&g_raw_slots[slot - 1], __ATOMIC_ACQUIRE) == RAW_SLOT_BUSY;
}

void o2n_nvn_raw_texture_open(uint32_t slot)
{
    __atomic_store_n(&g_raw_slots[slot - 1], RAW_SLOT_IDLE, __ATOMIC_RELEASE);
}

static bool raw_slot_claim(uint32_t slot)
{
    uint8_t idle = RAW_SLOT_IDLE;
    return __atomic_compare_exchange_n(&g_raw_slots[slot - 1], &idle, RAW_SLOT_BUSY,
                                       false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED);
}

/* If there is no producer or candidate, closing the slot needs no table
   lock. A delayed registration either claimed it first or sees CLOSED. */
static bool raw_slot_close_idle(uint32_t slot)
{
    uint8_t idle = RAW_SLOT_IDLE;
    return __atomic_compare_exchange_n(&g_raw_slots[slot - 1], &idle, RAW_SLOT_CLOSED,
                                       false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED);
}

static bool raw_owns_slot(const RawTex *e, uint32_t slot, const NvnTexHost *h)
{
    return e->slot == slot && e->generation == h->gen;
}

static NvnTexHost *raw_owner(const RawTex *e)
{
    NvnTexHost *h = nvn_tex_host(e->slot);
    return h && raw_slot_busy(e->slot) && __atomic_load_n(&h->used, __ATOMIC_ACQUIRE) &&
                   raw_owns_slot(e, e->slot, h)
               ? h : NULL;
}

static uint32_t g_raw_n;
/* A release can move the last candidate behind a scan's cursor. Revisit
   that position and use flush_id to avoid exchanging a page twice. */
typedef struct {
    uint32_t cursor;
    bool scanning, converting;
} RawWork;
static RawWork g_raw_work[NVN_MAX_POOLS + 1];

static bool raw_try_claim(uint32_t pool)
{
    bool idle = false;
    return __atomic_compare_exchange_n(&g_raw_work[pool].converting, &idle, true, false,
                                       __ATOMIC_ACQUIRE, __ATOMIC_RELAXED);
}

static void raw_finish(uint32_t pool)
{
    __atomic_store_n(&g_raw_work[pool].converting, false, __ATOMIC_RELEASE);
}
static RawTex *raw_current(const RawTex *snapshot)
{
    NvnTexHost *h = raw_owner(snapshot);
    if (!h || __atomic_load_n(&h->raw, __ATOMIC_RELAXED) == NVN_RAW_NO ||
        h->raw_i >= __atomic_load_n(&g_raw_n, __ATOMIC_RELAXED)) {
        return NULL;
    }
    RawTex *e = raw_at(h->raw_i);
    return raw_owns_slot(e, snapshot->slot, h) && e->pool_slot == snapshot->pool_slot &&
           e->pool_serial == snapshot->pool_serial && e->base == snapshot->base &&
           e->off == snapshot->off && e->end == snapshot->end ? e : NULL;
}
/* A single pool can own all 65536 texture slots. A flush of a pool without
   candidates tests its count before taking the lock. */
static uint32_t g_raw_in_pool[NVN_MAX_POOLS + 1];

#ifndef O2N_NVN_HOST_TEST

/* Storage converted whole, at init (raw_init) or by the game's flushes
   (raw_flush), by CPU address: a table of RAW_INIT_MAX slots, each address in
   a window of RAW_INIT_WAYS slots from its hash; a full window replaces its
   entry noted first. 56 bytes a slot. Under g_raw_lock. */
#define RAW_INIT_MAX 16384u
#define RAW_INIT_WAYS 8u
typedef struct {
    uint64_t cpu;        /* the storage's start; 0: a free slot */
    uint32_t size, skip; /* bytes; skip: levels left out at its start (tex_cut) */
    uint32_t stamp;      /* when it was noted */
    bool flush;          /* converted by flushes (raw_flush), not at init */
    RawMark mark;        /* of the storage from skip on */
} RawInit;
static RawInit g_raw_init[RAW_INIT_MAX];
static uint32_t g_raw_init_stamp;
static uint64_t g_raw_init_done, g_raw_init_bytes, g_raw_init_again, g_raw_init_flushed,
    g_raw_init_rewritten, g_raw_init_overlaps, g_raw_init_grown, g_raw_taken,
    g_raw_init_noted_flush, g_raw_init_big_logged, g_raw_init_again_rewritten;

bool g_nvn_raw_bind;
static uint32_t g_raw_gob[RAW_GOBS][O2N_RAWGOB_UNITS];
static uint64_t g_raw_gob_used[RAW_GOBS / O2N_RAWGOB_RUN / 64u];
/* For the log: textures converted at a bind, GOBs exchanged
   for them, looks that found newly written GOBs in one already converted,
   textures with no room for their hashes, looks left out as the lock was
   held, textures over storage converted before, images that were candidates;
   o2n_rawgob_edge's sums. */
static uint64_t g_raw_bind_n, g_raw_bind_gobs, g_raw_bind_more, g_raw_bind_full, g_raw_bind_busy,
    g_raw_bind_again, g_raw_bind_img, g_raw_bind_now, g_raw_bind_then, g_raw_bind_ns;

static O2nSpin g_descriptor_lock = O2N_SPIN_INIT;

/* Serialize overlapping aliases within a pool. Release can unlink a
   candidate at any point. Teardown drains that pool's producer before
   the game can free the backing storage. */
static uint64_t g_raw_flush_id;

static void raw_claim(uint32_t pool)
{
    while (!raw_try_claim(pool)) {
        o2n_spin_yield();
    }
}

/* Producers update conversion counters atomically. Table and lifetime
   counters are protected by g_raw_lock. */
static uint64_t g_raw_made, g_raw_done, g_raw_partial, g_raw_bytes,
    g_raw_split, g_raw_alias, g_raw_copies;
static uint64_t g_raw_logged; /* g_raw_done when the last summary was written */
static uint64_t g_raw_init_logged; /* inits counted then (raw_init) */

bool g_nvn_tiled_use;
uint32_t g_nvn_tiled_ver;
static uint64_t g_tiled_deferred, g_tiled_converted, g_tiled_unused;
static uint64_t g_raw_swap_ticks;

#endif /* !O2N_NVN_HOST_TEST */

/* Exchanges the 32-byte chunks at +32 and +64 of every 128 bytes; whether
   any pair differed. */
static bool raw_swap(uint8_t *p, uint64_t n)
{
#if defined(__aarch64__)
    uint64_t start = armGetSystemTick();
#endif
#if defined(__aarch64__) && defined(__ARM_NEON)
    /* The two 32-byte halves are contiguous. Use paired vector loads and
       stores, with independent reductions so the loop has no serial OR
       chain across both halves. NVN's per-object flags permit NEON. */
    uint8x16_t changed0 = vdupq_n_u8(0), changed1 = vdupq_n_u8(0);
    for (uint64_t units = n / 128; units; units--, p += 128) {
        uint8x16x2_t x = vld1q_u8_x2(p + 32);
        uint8x16x2_t y = vld1q_u8_x2(p + 64);
        changed0 = vorrq_u8(changed0, veorq_u8(x.val[0], y.val[0]));
        changed1 = vorrq_u8(changed1, veorq_u8(x.val[1], y.val[1]));
        vst1q_u8_x2(p + 32, y);
        vst1q_u8_x2(p + 64, x);
    }
    uint64_t diff = vmaxvq_u8(vorrq_u8(changed0, changed1));
#else
    uint64_t diff = 0;
    for (uint64_t units = n / 128; units; units--, p += 128) {
        uint64_t *a = (uint64_t *)(p + 32), *b = (uint64_t *)(p + 64);
        for (int k = 0; k < 4; k++) {
            uint64_t x = a[k], y = b[k];
            diff |= x ^ y;
            a[k] = y;
            b[k] = x;
        }
    }
#endif
#if defined(__aarch64__)
    __asm__ volatile("dsb sy" ::: "memory");
    __atomic_fetch_add(&g_raw_swap_ticks, armGetSystemTick() - start, __ATOMIC_RELAXED);
#endif
    return diff != 0;
}

#ifndef O2N_NVN_HOST_TEST
/* A signature of n bytes of storage: 16 samples of 512 bytes spread evenly
   from its start to its end (pkg_sig), so data written over any sizeable
   part of it changes the signature; 0 if every sample is zero. */
#define RAW_SIG_SAMPLES 16u
#define RAW_SIG_BYTES 512u
static uint64_t raw_sig(const uint8_t *p, uint64_t n)
{
    if (n <= RAW_SIG_SAMPLES * RAW_SIG_BYTES) {
        return pkg_sig(p, n);
    }
    uint64_t h = 0, any = 0, span = n - RAW_SIG_BYTES;
    for (uint64_t i = 0; i < RAW_SIG_SAMPLES; i++) {
        uint64_t at = (span * i / (RAW_SIG_SAMPLES - 1)) & ~127ull;
        uint64_t v = pkg_sig(p + at, RAW_SIG_BYTES);
        any |= v;
        h = (h << 23 | h >> 41) ^ (v + 0x632BE59BD9B4E019ull * (i + 1));
        h *= 0x9E3779B97F4A7C15ull;
    }
    return any ? (h ? h : 1) : 0;
}

static bool page_mapped(const void *p);

/* raw_sig, but only where every byte it reads is mapped: false (and nothing
   read) if a sample lies in memory never mapped or given back, which a read
   would map again as zero. */
static bool raw_sig_mapped(const uint8_t *p, uint64_t n, uint64_t *out)
{
    if (n <= RAW_SIG_SAMPLES * RAW_SIG_BYTES) {
        uint64_t lim = n < PKG_SAMPLE ? n : PKG_SAMPLE;
        if (!lim || !page_mapped(p) || !page_mapped(p + lim - 1)) {
            return false;
        }
    } else {
        uint64_t span = n - RAW_SIG_BYTES;
        for (uint64_t i = 0; i < RAW_SIG_SAMPLES; i++) {
            uint64_t at = (span * i / (RAW_SIG_SAMPLES - 1)) & ~127ull;
            if (!page_mapped(p + at) || !page_mapped(p + at + RAW_SIG_BYTES - 1)) {
                return false;
            }
        }
    }
    *out = raw_sig(p, n);
    return true;
}

/* A probe for raw_mark: the first word pair from byte `from` (a multiple of
   128) on that differs between the chunks at +32 and +64 of a 128-byte unit,
   in pages that are mapped (a read elsewhere would map them again as zero). */
static bool raw_probe(const uint8_t *p, uint64_t n, uint64_t from, uint32_t *at, uint32_t *a,
                      uint32_t *b)
{
    bool mapped = false;
    for (uint64_t i = from; i + 128 <= n; i += 128) {
        if (i == from || !(((uintptr_t)(p + i)) & 0xFFF)) {
            mapped = page_mapped(p + i);
        }
        if (!mapped || o2n_s2tile_equal(p + i)) {
            continue;
        }
        const volatile uint32_t *x = (const volatile uint32_t *)(p + i + 32);
        const volatile uint32_t *y = (const volatile uint32_t *)(p + i + 64);
        for (uint32_t k = 0; k < 8; k++) {
            uint32_t u = x[k], v = y[k];
            if (u != v && (i + 32) / 4 + k < RAW_NO_PROBE) {
                *at = (uint32_t)((i + 32) / 4 + k);
                *a = u;
                *b = v;
                return true;
            }
        }
    }
    return false;
}

/* The mark of n bytes of converted storage: raw_sig, and probes from its
   start and from its middle on. */
static void raw_mark(const uint8_t *p, uint64_t n, RawMark *m)
{
    m->sig = raw_sig(p, n);
    for (uint32_t i = 0; i < RAW_PROBES; i++) {
        m->at[i] = RAW_NO_PROBE;
        m->a[i] = m->b[i] = 0;
    }
    if (!raw_probe(p, n, 0, &m->at[0], &m->a[0], &m->b[0])) {
        return; /* no unequal chunks: the exchange changes nothing */
    }
    uint64_t mid = (n / 2) & ~127ull;
    if ((uint64_t)m->at[0] * 4 < mid) {
        raw_probe(p, n, mid, &m->at[1], &m->a[1], &m->b[1]);
    }
}

/* Whether n bytes of storage still hold what their mark was taken from:
   the same samples, and every probe's words as they were (not exchanged).
   A mark with no probe never holds: its data read the same in both orders,
   so converting it again changes nothing, and data written over it since
   (in places no sample reads) is converted. mapped: only where every byte
   read is mapped (raw_sig_mapped). */
static bool raw_holds(const uint8_t *p, uint64_t n, const RawMark *m, bool mapped)
{
    uint64_t s = 0;
    if (mapped) {
        if (!raw_sig_mapped(p, n, &s)) {
            return false;
        }
    } else {
        s = raw_sig(p, n);
    }
    if (s != m->sig || m->at[0] == RAW_NO_PROBE) {
        return false;
    }
    for (uint32_t i = 0; i < RAW_PROBES; i++) {
        if (m->at[i] == RAW_NO_PROBE) {
            continue;
        }
        const uint8_t *w = p + (uint64_t)m->at[i] * 4;
        if ((uint64_t)m->at[i] * 4 + 36 > n || !page_mapped(w)) {
            return false;
        }
        if (*(const volatile uint32_t *)w != m->a[i] ||
            *(const volatile uint32_t *)(w + 32) != m->b[i]) {
            return false;
        }
    }
    return true;
}

/* The first slot of an address's window in g_raw_init. */
static uint32_t raw_init_hash(uint64_t cpu)
{
    return (uint32_t)(((cpu >> 7) * 0x9E3779B97F4A7C15ull) >> 40) & (RAW_INIT_MAX - 1);
}

/* Notes storage converted whole (from skip on, its mark taken after the
   exchange): a slot of the same storage is taken again, else a free one, else
   the one noted first in the window. Lock held. */
static void raw_init_note(uint64_t cpu, uint64_t size, uint64_t skip, const RawMark *m,
                          bool flush)
{
    if (!cpu || size > UINT32_MAX || skip >= size) {
        return;
    }
    uint32_t h0 = raw_init_hash(cpu), pick = RAW_INIT_MAX, oldest = RAW_INIT_MAX;
    for (uint32_t k = 0; k < RAW_INIT_WAYS && pick == RAW_INIT_MAX; k++) {
        uint32_t i = (h0 + k) & (RAW_INIT_MAX - 1);
        const RawInit *r = &g_raw_init[i];
        if (r->cpu == cpu && r->size == size && r->skip == skip) {
            pick = i;
        } else if (!r->cpu) {
            oldest = oldest == RAW_INIT_MAX || g_raw_init[oldest].cpu ? i : oldest;
        } else if (oldest == RAW_INIT_MAX ||
                   (g_raw_init[oldest].cpu &&
                    g_raw_init_stamp - r->stamp > g_raw_init_stamp - g_raw_init[oldest].stamp)) {
            oldest = i;
        }
    }
    if (pick == RAW_INIT_MAX) {
        pick = oldest;
    }
    g_raw_init[pick] = (RawInit){.cpu = cpu,
                                 .size = (uint32_t)size,
                                 .skip = (uint32_t)skip,
                                 .stamp = g_raw_init_stamp++,
                                 .flush = flush,
                                 .mark = *m};
}

/* The GOBs of a candidate's storage, the last one perhaps short. */
static uint32_t raw_gobs(const RawTex *e)
{
    return (uint32_t)((e->end - e->off + O2N_RAWGOB - 1) / O2N_RAWGOB);
}

/* How much of the storage at s (room bytes of its pool left there) was put in
   the X1's order before, by a texture made there earlier, and still holds
   that data. Copy the address history before probing potentially cold pages. */
static uint64_t raw_covered(const uint8_t *s, uint64_t room, bool *by_flush)
{
    if (!s) {
        return 0;
    }
    uint64_t covered = 0;
    uint32_t h0 = raw_init_hash((uint64_t)(uintptr_t)s);
    RawInit history[RAW_INIT_WAYS];
    o2n_spin_lock(&g_raw_lock);
    for (uint32_t k = 0; k < RAW_INIT_WAYS; k++) {
        history[k] = g_raw_init[(h0 + k) & (RAW_INIT_MAX - 1)];
    }
    o2n_spin_unlock(&g_raw_lock);
    for (uint32_t k = 0; k < RAW_INIT_WAYS; k++) {
        const RawInit *r = &history[k];
        if (r->cpu == (uint64_t)(uintptr_t)s && r->size > covered && r->size <= room &&
            r->skip < r->size && raw_holds(s + r->skip, r->size - r->skip, &r->mark, true)) {
            covered = r->size;
            if (by_flush) {
                *by_flush = r->flush;
            }
        }
    }
    return covered;
}

/* Published after pool setup and cleared before teardown under g_raw_lock.
   The host slot stays used during the finalization RPC, so used alone cannot
   prevent a delayed texture init from registering after raw_pool_gone. */
static uint32_t g_raw_serial[NVN_MAX_POOLS + 1];

static bool raw_pool_live(const RawTex *e)
{
    if (!e || !e->pool_slot || e->pool_slot > NVN_MAX_POOLS || !e->pool_serial ||
        g_raw_serial[e->pool_slot] != e->pool_serial) {
        return false;
    }
    const NvnPoolHost *h = &g_nvn.pools[e->pool_slot - 1];
    return h->serial == e->pool_serial && e->base <= e->off && e->off < e->end &&
           e->end <= h->size;
}

static bool raw_matches(const RawTex *e, const NvnPool *p)
{
    return p && p->mem && e->pool_slot == p->slot && e->end <= p->size &&
           raw_pool_live(e) && raw_owner(e) && g_nvn.pools[p->slot - 1].cpu == p->mem;
}

static bool raw_storage(const NvnTex *t, const NvnTexHost *h)
{
    if (!t || !h || !raw_slot_busy(t->slot) ||
        !__atomic_load_n(&h->used, __ATOMIC_ACQUIRE) || t->generation != h->gen) {
        return false;
    }
    const NvnPool *p = t->pool;
    uint64_t off = (uint64_t)t->off;
    if (!p || !p->slot || p->slot > NVN_MAX_POOLS || !h->pool_serial ||
        h->pool != p->slot || g_raw_serial[p->slot] != h->pool_serial) {
        return false;
    }
    const NvnPoolHost *pool = &g_nvn.pools[p->slot - 1];
    if (pool->serial != h->pool_serial || !p->mem || pool->cpu != p->mem) {
        return false;
    }
    uint64_t size = p->size < pool->size ? p->size : pool->size;
    return off <= size && t->storage_size <= size - off && p->size == pool->size;
}

#endif /* !O2N_NVN_HOST_TEST */

/* Writers hold g_raw_lock. Only the empty-list fast paths read without it. */
static uint32_t raw_count_locked(void)
{
    return __atomic_load_n(&g_raw_n, __ATOMIC_RELAXED);
}

static void raw_append(const RawTex *e, NvnTexHost *h, uint32_t count)
{
    o2n_memcpy(raw_at(count), e, sizeof(*e));
    __atomic_fetch_add(&g_raw_in_pool[e->pool_slot], 1, __ATOMIC_RELAXED);
    h->raw_i = count;
    __atomic_store_n(&h->raw_seen, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&h->raw, NVN_RAW_WAITS, __ATOMIC_RELAXED);
    __atomic_store_n(&g_raw_n, count + 1, __ATOMIC_RELEASE);
}

/* Swap the last entry into the hole and keep its owner's index current. */
static uint32_t raw_unlink(RawTex *e, uint32_t i)
{
    NvnTexHost *h = raw_owner(e);
    uint32_t removed = h ? e->slot : 0;
    if (h) {
        h->raw_i = 0;
        __atomic_store_n(&h->raw, NVN_RAW_NO, __ATOMIC_RELAXED);
    }
    __atomic_fetch_sub(&g_raw_in_pool[e->pool_slot], 1, __ATOMIC_RELAXED);
    uint32_t last = raw_count_locked() - 1;
    if (i < last) {
        o2n_memcpy(e, raw_at(last), sizeof(*e));
        RawWork *work = &g_raw_work[e->pool_slot];
        if (work->scanning && i < work->cursor) {
            work->cursor = i;
        }
        if ((h = raw_owner(e)) != NULL) {
            h->raw_i = i;
        }
    }
    __atomic_store_n(&g_raw_n, last, __ATOMIC_RELEASE);
    /* Publish IDLE only once no table operation can refer to this owner. */
    if (removed) {
        o2n_nvn_raw_texture_open(removed);
    }
    return last;
}

/* Removes candidate i. Lock held. */
static void raw_remove(uint32_t i)
{
    RawTex *e = raw_at(i);
#ifndef O2N_NVN_HOST_TEST
    if (e->gob >= 0) {
        o2n_rawgob_free(g_raw_gob_used, e->gob, raw_gobs(e));
        if (e->bound && e->sig && raw_pool_live(e)) {
            raw_init_note(e->cpu, e->end - e->base, e->off - e->base, &e->mark, true);
        }
    }
#endif
    raw_unlink(e, i);
}

/* raw_drop's part under the lock. A texture over a candidate's storage that
   the GPU writes ends that candidate. */
static void raw_drop_locked(uint32_t slot, NvnTexHost *h, uint8_t raw, bool gpu_write)
{
    if (raw != NVN_RAW_ALIAS || gpu_write) {
        uint32_t i = raw == NVN_RAW_ALIAS ? 0 : h->raw_i;
        for (; i < raw_count_locked(); i++) {
            RawTex *e = raw_at(i);
            bool match = raw == NVN_RAW_ALIAS
                             ? e->pool_slot == h->pool && e->pool_serial == h->pool_serial &&
                                   (int64_t)e->base == h->poff
                             : raw_owns_slot(e, slot, h);
            if (match) {
                g_raw_gone += gpu_write;
                if (gpu_write) {
                    e->sig = 0; /* what the GPU writes is not noted */
                }
                raw_remove(i);
                if (raw != NVN_RAW_ALIAS) {
                    return; /* raw_unlink already published IDLE */
                }
                break;
            }
            if (raw != NVN_RAW_ALIAS) {
                break;
            }
        }
    }
    __atomic_store_n(&h->raw, NVN_RAW_NO, __ATOMIC_RELAXED);
    o2n_nvn_raw_texture_open(slot);
}

/* Backstop before a host texture slot can be recycled. Most finalizes have
   already dropped their candidate on the game thread. Never wait for an
   unrelated pool producer in that case. A registration still in progress
   or a live candidate must finish or be cancelled under the table lock. */
void o2n_nvn_raw_texture_release(uint32_t slot, NvnTexHost *h)
{
    while (!raw_slot_close_idle(slot)) {
        if (!o2n_spin_trylock(&g_raw_lock)) {
            /* The owner may finish while we wait. Retry the idle close
               before competing with another producer for the lock. */
            o2n_spin_yield();
            continue;
        }
        uint8_t raw = __atomic_load_n(&h->raw, __ATOMIC_RELAXED);
        if (raw != NVN_RAW_NO) {
            raw_drop_locked(slot, h, raw, false);
        }
        __atomic_store_n(&g_raw_slots[slot - 1], RAW_SLOT_CLOSED, __ATOMIC_RELEASE);
        o2n_spin_unlock(&g_raw_lock);
        break;
    }
    __atomic_store_n(&h->used, 0, __ATOMIC_RELEASE);
}

#ifndef O2N_NVN_HOST_TEST

/* A pool producer owns the cursor. Let release run between batches,
   including scans that find no matching pixels. */
static void raw_scan_begin(uint32_t pool)
{
    g_raw_work[pool].cursor = 0;
    g_raw_work[pool].scanning = true;
}

static bool raw_scan_next(uint32_t pool, uint32_t *index)
{
    RawWork *work = &g_raw_work[pool];
    while (work->cursor < raw_count_locked()) {
        if (work->cursor && !(work->cursor & 63u)) {
            o2n_spin_unlock(&g_raw_lock);
            o2n_spin_lock(&g_raw_lock);
            if (work->cursor >= raw_count_locked()) {
                break;
            }
        }
        uint32_t i = work->cursor++;
        if (raw_at(i)->pool_slot == pool) {
            *index = i;
            return true;
        }
    }
    return false;
}

static void raw_scan_end(uint32_t pool)
{
    g_raw_work[pool].scanning = false;
}

static void raw_remove_current(const RawTex *snapshot)
{
    RawTex *live = raw_current(snapshot);
    if (live && raw_pool_live(live)) {
        raw_remove(nvn_tex_host(live->slot)->raw_i);
    }
}

/* Whether candidate o, converted at its init, still holds what it was left
   with (its mark). The caller passes a snapshot. */
static bool raw_intact(const NvnPool *p, const RawTex *o)
{
    return raw_holds(p->mem + o->off, o->end - o->off, &o->mark, false);
}

/* Whether the texture became a candidate (not one over a candidate's
   storage). at_init: raw_init runs for it next (pkg_watched). skip: bytes of
   levels left out at the storage's start (tex_cut), never read. */
static bool raw_add(const NvnTex *t, bool at_init, uint64_t skip)
{
    if (!t) {
        return false;
    }
    const NvnPool *p = t->pool;
    if (t->target == NVN_TARGET_BUFFER || !p || p->magic != NVN_POOL_MAGIC || !p->mem ||
        (p->flags & NVN_POOL_CPU_NO_ACCESS) || t->off < 0 || (t->off & 127) ||
        t->storage_size < 128 || (t->storage_size & 127) || (skip & 127) ||
        skip >= t->storage_size ||
        (t->flags & (NVN_TEX_LINEAR | NVN_TEX_LINEAR_RENDER_TARGET | NVN_TEX_COMPRESSIBLE |
                     NVN_TEX_DISPLAY))) {
        return false;
    }
    NvnTexHost *h = nvn_tex_host(t->slot);
    if (!h) {
        return false;
    }
    uint64_t off = (uint64_t)t->off;
    o2n_spin_lock(&g_raw_lock);
    if (!raw_slot_claim(t->slot)) {
        o2n_spin_unlock(&g_raw_lock);
        return false;
    }
    if (!raw_storage(t, h)) {
        o2n_nvn_raw_texture_open(t->slot);
        o2n_spin_unlock(&g_raw_lock);
        return false;
    }
    uint32_t serial = h->pool_serial;
    uint32_t i;
    raw_scan_begin(p->slot);
    while (raw_scan_next(p->slot, &i)) {
        if (!raw_storage(t, h)) {
            break;
        }
        RawTex *e = raw_at(i);
        if (!raw_pool_live(e) || !raw_owner(e)) {
            raw_remove(i);
            continue;
        }
        /* A second texture over the same storage is converted by the first
           unless its init finds new data or reaches further. */
        if (e->slot == t->slot) {
            raw_scan_end(p->slot);
            o2n_spin_unlock(&g_raw_lock);
            return false;
        }
        if (e->base == off && e->pool_serial == serial) {
            if (g_nvn_tiled_use && at_init && !e->at_init && e->gob < 0) {
                /* The earlier descriptor saw empty or partially flushed
                   storage. Let this use fill any gaps in its coverage. */
                if (e->lo == e->hi) {
                    raw_remove(i);
                    break;
                }
                continue;
            }
            if (at_init && e->at_init) {
                RawTex snapshot = *e;
                o2n_spin_unlock(&g_raw_lock);
                bool replace = off + t->storage_size > snapshot.end ||
                               (g_nvn_tiled_use && off + skip < snapshot.off) ||
                               !raw_intact(p, &snapshot);
                o2n_spin_lock(&g_raw_lock);
                e = raw_current(&snapshot);
                if (!e || !raw_storage(t, h)) {
                    break;
                }
                if (replace) {
                    g_raw_taken++;
                    raw_remove_current(&snapshot);
                    break;
                }
            }
            if (!raw_storage(t, h)) {
                break;
            }
            g_raw_alias++;
            if (g_nvn_raw_bind) {
                __atomic_store_n(&h->raw, NVN_RAW_ALIAS, __ATOMIC_RELAXED);
            } else {
                o2n_nvn_raw_texture_open(t->slot);
            }
            raw_scan_end(p->slot);
            o2n_spin_unlock(&g_raw_lock);
            return false;
        }
    }
    raw_scan_end(p->slot);
    if (!raw_storage(t, h)) {
        /* A scan can yield to release and reuse. Only cancel our own claim. */
        if (raw_slot_busy(t->slot) && h->gen == t->generation &&
            __atomic_load_n(&h->raw, __ATOMIC_RELAXED) == NVN_RAW_NO) {
            o2n_nvn_raw_texture_open(t->slot);
        }
        o2n_spin_unlock(&g_raw_lock);
        return false;
    }
    /* New game texture slots enter here once. The service allocates storage
       for every candidate that can be live before making its slot available. */
    const RawTex entry = {.slot = t->slot,
                          .generation = t->generation,
                          .pool_slot = p->slot,
                          .pool_serial = h->pool_serial,
                          .off = off + skip,
                          .end = off + t->storage_size,
                          .gpu = t->gpu,
                          .base = off,
                          .gob = -1};
    raw_append(&entry, h, raw_count_locked());
    g_raw_made++;
    o2n_spin_unlock(&g_raw_lock);
    return true;
}

/* The pool producer claim serializes swaps, including flushes. For
   shifted aliases the base-address hash alone cannot find the overlap.
   Snapshot one intersecting mark at a time before touching guest pages. */
static bool raw_swap_gaps(uint8_t *s, uint64_t from, uint64_t n, const NvnPool *p)
{
    bool changed = false;
    uint64_t base = (uintptr_t)s, end = base + n;
    for (uint64_t at = base + from; at < end;) {
        uint64_t covered = at, limit = end;
        o2n_spin_lock(&g_raw_lock);
        /* A live texture may outlast its entry in the bounded history. */
        uint32_t index;
        raw_scan_begin(p->slot);
        while (raw_scan_next(p->slot, &index)) {
            const RawTex *e = raw_at(index);
            if (!raw_matches(e, p)) {
                continue;
            }
            if (!e->at_init && e->lo < e->hi) {
                o2n_nvn_swap_gap(at, (uintptr_t)p->mem + e->lo, (uintptr_t)p->mem + e->hi,
                                 &covered, &limit);
            } else if (e->at_init) {
                uint64_t lo = (uintptr_t)p->mem + e->off, hi = (uintptr_t)p->mem + e->end;
                if (lo < limit && hi > at) {
                    RawMark mark = e->mark;
                    o2n_spin_unlock(&g_raw_lock);
                    if (raw_holds((const uint8_t *)(uintptr_t)lo, hi - lo, &mark, true)) {
                        o2n_nvn_swap_gap(at, lo, hi, &covered, &limit);
                    }
                    o2n_spin_lock(&g_raw_lock);
                }
            }
        }
        raw_scan_end(p->slot);
        for (uint32_t i = 0; i < RAW_INIT_MAX && covered < end; i++) {
            if (i && !(i & 255u)) {
                o2n_spin_unlock(&g_raw_lock);
                o2n_spin_lock(&g_raw_lock);
            }
            const RawInit *r = &g_raw_init[i];
            if (!r->cpu || r->cpu < (uintptr_t)p->mem ||
                r->cpu + r->size > (uintptr_t)p->mem + p->size ||
                r->cpu + r->size <= at || r->cpu + r->skip >= limit) {
                continue;
            }
            RawInit prior = *r;
            o2n_spin_unlock(&g_raw_lock);
            uint64_t lo = prior.cpu + prior.skip, hi = prior.cpu + prior.size;
            if (raw_holds((const uint8_t *)(uintptr_t)lo, hi - lo, &prior.mark, true)) {
                o2n_nvn_swap_gap(at, lo, hi, &covered, &limit);
            }
            o2n_spin_lock(&g_raw_lock);
        }
        o2n_spin_unlock(&g_raw_lock);
        if (covered > at) {
            at = covered;
        } else {
            /* A lazy hole represents zeros. Neither exchange nor cache
               maintenance should fault the discarded pages back in. */
            uint64_t run = at;
            while (at < limit) {
                uint64_t next = (at | 4095ull) + 1;
                if (next > limit) {
                    next = limit;
                }
                if (page_mapped((uint8_t *)(uintptr_t)at)) {
                    at = next;
                    /* Append another page only if it fits in 64 KiB and
                       starts on a complete 128-byte exchange unit. */
                    if (at < limit && at - run <= (64u << 10) - 4096 && !((at - run) & 127)) {
                        continue;
                    }
                }
                if (at > run) {
                    uint8_t *start = (uint8_t *)(uintptr_t)run;
                    changed |= raw_swap(start, at - run);
                    dcache_flush(start, at - run);
                }
                at = next;
                run = at;
            }
        }
    }
    return changed;
}

/* An asset texture just made a candidate (raw_add) whose storage holds data
   at nvnTextureInitialize: converted there, except for what an earlier init
   at the same address converted and still holds (the list's signature over
   that init's size: a texture over the same data with fewer levels, or more,
   is not converted twice). Storage that starts elsewhere but overlaps a
   candidate converted at its init is counted and logged, not handled.
   skip: bytes of levels left out at the storage's start (tex_cut): not
   read, not converted. An earlier init's part counts as converted up to
   its end, the levels it left out included (they were given back, and an
   exchange would map them again). Game thread. */
static void raw_init(const NvnTex *t, uint64_t skip)
{
    if (!t || !t->pool) {
        return;
    }
    const NvnPool *p = t->pool;
    uint64_t n = t->storage_size;
    o2n_spin_lock(&g_raw_lock);
    NvnTexHost *host = nvn_tex_host(t->slot);
    if (skip >= n || !raw_storage(t, host)) {
        o2n_spin_unlock(&g_raw_lock);
        return;
    }
    uint32_t count = raw_count_locked(), index = host->raw_i;
    RawTex *e = index < count ? raw_at(index) : NULL;
    if (!e || e->slot != t->slot || !raw_matches(e, p) || e->base != (uint64_t)t->off ||
        e->off != e->base + skip || e->end != e->base + n) {
        o2n_spin_unlock(&g_raw_lock);
        return;
    }
    RawTex snapshot = *e;
    uint8_t *s = p->mem + e->base;
    uint64_t room = p->size - e->base;
    o2n_spin_unlock(&g_raw_lock);
    uint64_t kn = n - skip;
    uint32_t probe, a, b;
    if (g_nvn_tiled_use ? !raw_probe(s + skip, kn, 0, &probe, &a, &b)
                         : !pkg_sig(s + skip, kn < PKG_SAMPLE ? kn : PKG_SAMPLE)) {
        return; /* empty: the game fills it later, a flush converts it */
    }
    uint64_t cpu = (uint64_t)(uintptr_t)s;
    bool swapped = false, by_flush = false;
    RawMark mark;
    /* A shorter cut can expose an unconverted prefix at the same base. */
    uint64_t covered = g_nvn_tiled_use ? 0 : raw_covered(s, room, &by_flush);
    uint64_t from = covered > skip ? covered : skip;
    bool again = from >= n;
    if (again) {
        __atomic_fetch_add(&g_raw_init_again, 1, __ATOMIC_RELAXED);
    } else {
        if (g_nvn_tiled_use) {
            swapped = raw_swap_gaps(s, from, n, p);
        } else {
            swapped = raw_swap(s + from, n - from);
            dcache_flush(s + from, n - from);
        }
        __atomic_fetch_add(&g_raw_init_done, 1, __ATOMIC_RELAXED);
        __atomic_fetch_add(&g_raw_init_bytes, n - from, __ATOMIC_RELAXED);
        __atomic_fetch_add(&g_raw_init_grown, covered != 0, __ATOMIC_RELAXED);
    }
    raw_mark(s + skip, kn, &mark);
    o2n_spin_lock(&g_raw_lock);
    if (!again && raw_pool_live(&snapshot)) {
        raw_init_note(cpu, n, skip, &mark, false);
    }
    e = raw_current(&snapshot);
    if (!e || !raw_matches(e, p)) {
        o2n_spin_unlock(&g_raw_lock);
        return;
    }
    e->lo = e->off;
    e->hi = e->end;
    e->at_init = true;
    e->again = again;
    e->mark = mark;
    __atomic_store_n(&host->init_swap, again ? 2 : swapped, __ATOMIC_RELAXED);
    __atomic_store_n(&host->raw, NVN_RAW_INIT, __ATOMIC_RELAXED);

    /* Overlap with a candidate converted at its init that starts elsewhere. */
    uint32_t o_slot = 0;
    uint64_t o_off = 0, o_end = 0;
    uint32_t i;
    raw_scan_begin(p->slot);
    while (!o_slot && raw_scan_next(p->slot, &i)) {
        const RawTex *o = raw_at(i);
        if (o->at_init && raw_matches(o, p) && o->off != snapshot.off &&
            o->off < snapshot.end && o->end > snapshot.off) {
            o_slot = o->slot;
            o_off = o->off;
            o_end = o->end;
        }
    }
    raw_scan_end(p->slot);
    uint64_t ko = o_slot ? ++g_raw_init_overlaps : 0;
    /* Lines: the first RAW_LOG_FIRST conversions (the self-test's among
       them), then up to RAW_LOG_MORE more of 512 KiB or larger; up to
       RAW_LOG_MORE textures found converted before. */
    bool log = again ? __atomic_load_n(&g_raw_init_again, __ATOMIC_RELAXED) <= RAW_LOG_MORE
                     : __atomic_load_n(&g_raw_init_done, __ATOMIC_RELAXED) <= RAW_LOG_FIRST ||
                           (n >= 0x80000 && ++g_raw_init_big_logged <= RAW_LOG_MORE);
    o2n_spin_unlock(&g_raw_lock);
    if (log) {
        O2N_INFO("NVN: texture %u (format 0x%x, %dx%d, %d levels): Switch 2 tiled data in its "
                 "storage at %s (pool %u + 0x%lx, 0x%lx bytes): %s",
                 t->slot, t->format, t->width, t->height, t->levels,
                 g_nvn_tiled_use ? "first use or init" : "init", p->slot,
                 (unsigned long)t->off, (unsigned long)n,
                 again && by_flush ? "converted before by a flush, left as it is"
                 : again           ? "converted before at an init, left as it is"
                 : covered         ? "converted past the part converted before"
                 : swapped         ? "converted there"
                                   : "converted there (the exchange changed nothing)");
    }
    if (!g_nvn_tiled_use && ko && ko <= RAW_LOG_FIRST) {
        O2N_INFO("NVN: texture %u (pool %u + 0x%lx..0x%lx) overlaps texture %u (+ 0x%lx..0x%lx), "
                 "both converted at their init: the shared part was converted again if "
                 "it still held the other's data",
                 t->slot, p->slot, (unsigned long)t->off, (unsigned long)(t->off + (int64_t)n),
                 o_slot, (unsigned long)o_off, (unsigned long)o_end);
    }
}

/* The texture is no candidate any more (finalized, or the GPU writes it). */
static void raw_drop(const NvnTex *t, bool gpu_write)
{
    if (!t || t->magic != NVN_TEX_MAGIC) {
        return;
    }
    NvnTexHost *h = nvn_tex_host(t->slot);
    if (!h || !raw_slot_busy(t->slot)) {
        return;
    }
    o2n_spin_lock(&g_raw_lock);
    if (raw_slot_busy(t->slot) && __atomic_load_n(&h->used, __ATOMIC_ACQUIRE) &&
        h->gen == t->generation) {
        uint8_t raw = __atomic_load_n(&h->raw, __ATOMIC_RELAXED);
        if (raw != NVN_RAW_NO) {
            raw_drop_locked(t->slot, h, raw, gpu_write);
        }
    }
    o2n_spin_unlock(&g_raw_lock);
}

/* nvnMemoryPoolFinalize: nothing of the pool is looked at any more. */
static void raw_pool_gone(uint32_t pool_slot)
{
    raw_claim(pool_slot);
    o2n_spin_lock(&g_descriptor_lock);
    o2n_spin_lock(&g_raw_lock);
    uint32_t i;
    raw_scan_begin(pool_slot);
    while (g_raw_in_pool[pool_slot] && raw_scan_next(pool_slot, &i)) {
        raw_remove(i);
    }
    raw_scan_end(pool_slot);
    g_raw_serial[pool_slot] = 0;
    o2n_spin_unlock(&g_raw_lock);
    o2n_spin_unlock(&g_descriptor_lock);
    raw_finish(pool_slot);
}

void o2n_nvn_set_tex_bind_convert(bool on)
{
    g_nvn_raw_bind = on;
}

void o2n_nvn_raw_image(uint32_t slot, NvnTexHost *t)
{
    if (!t) {
        return;
    }
    uint8_t raw = __atomic_load_n(&t->raw, __ATOMIC_RELAXED);
    if (raw == NVN_RAW_NO) {
        return;
    }
    o2n_spin_lock(&g_raw_lock);
    raw = __atomic_load_n(&t->raw, __ATOMIC_RELAXED);
    if (raw != NVN_RAW_NO) {
        g_raw_bind_img++;
        raw_drop_locked(slot, t, raw, true);
    }
    o2n_spin_unlock(&g_raw_lock);
}

/* 16 samples of 64 bytes spread over n bytes of storage, hashed; the pages
   are mapped or their samples left out. */
static uint64_t raw_bind_probe(const uint8_t *p, uint64_t n)
{
    uint64_t h = 1;
    for (uint64_t i = 0; i < RAW_BIND_PROBES; i++) {
        uint64_t at = ((n - 64) * i / (RAW_BIND_PROBES - 1)) & ~63ull;
        h = (h << 5 | h >> 59) ^ (page_mapped(p + at) ? o2n_rawgob_hash(p + at, 64) : 0);
        h *= 0x9E3779B97F4A7C15ull;
    }
    return h;
}

static void raw_bind_swap(uint8_t *p, uint32_t len)
{
    uint64_t now = 0, then = 0;
    o2n_rawgob_edge(p, len, &now, &then);
    __atomic_fetch_add(&g_raw_bind_now, now, __ATOMIC_RELAXED);
    __atomic_fetch_add(&g_raw_bind_then, then, __ATOMIC_RELAXED);
    raw_swap(p, len);
}

/* Every GOB of candidate e that the game wrote since it was last looked at is
   exchanged; how many. A GOB whose page is not mapped was not written yet (or
   its data is away: it is looked at again). Lock held. */
static uint32_t raw_gob_pass(RawTex *e, uint8_t *s)
{
    uint32_t (*have)[O2N_RAWGOB_UNITS] = g_raw_gob + e->gob;
    uint64_t n = e->end - e->off;
    uint32_t done = 0;
    for (uint64_t at = 0; at < n; at += O2N_RAWGOB) {
        uint32_t len = n - at < O2N_RAWGOB ? (uint32_t)(n - at) : O2N_RAWGOB;
        uint8_t *p = s + at;
        if ((!at || !((uintptr_t)p & 0xFFF)) && !page_mapped(p)) {
            /* s is 512-byte aligned: on to the next page's first GOB. */
            at += (4096 - ((uintptr_t)p & 0xFFF)) - O2N_RAWGOB;
            continue;
        }
        uint64_t start = e->off + at;
        uint32_t lo = e->lo <= start ? 0 : e->lo >= start + len ? len : (uint32_t)(e->lo - start);
        uint32_t hi = e->hi <= start ? 0 : e->hi >= start + len ? len : (uint32_t)(e->hi - start);
        if (o2n_rawgob_convert(p, len, have[at / O2N_RAWGOB], lo, hi, raw_bind_swap)) {
            dcache_flush(p, len);
            done++;
        }
    }
    /* What a flush converted before counts once: from here on the hashes
       tell. */
    e->lo = e->hi = 0;
    return done;
}

uint64_t g_nvn_raw_bind_ticks;

bool o2n_nvn_raw_bound(uint32_t slot, NvnTexHost *t, uint64_t n)
{
    if (__atomic_load_n(&t->raw_seen, __ATOMIC_RELAXED) == (uint32_t)n + 1) {
        return false;
    }
    /* Bound the service thread's wait for another pixel producer. */
    uint32_t pool = t->pool;
    if (!pool || pool > NVN_MAX_POOLS) {
        return false;
    }
    uint64_t t0 = armGetSystemTick();
    while (!raw_try_claim(pool)) {
        if (armTicksToNs(armGetSystemTick() - t0) > 2000000ull) {
            __atomic_add_fetch(&g_raw_bind_busy, 1, __ATOMIC_RELAXED);
            return false;
        }
        o2n_spin_yield();
    }
    o2n_spin_lock(&g_raw_lock);
    uint32_t done = 0;
    uint32_t i = t->raw_i;
    RawTex *e = i < raw_count_locked() ? raw_at(i) : NULL;
    if (__atomic_load_n(&t->raw, __ATOMIC_RELAXED) == NVN_RAW_WAITS &&
        e && e->slot == slot && e->pool_slot == pool &&
        raw_owner(e) == t) {
        __atomic_store_n(&t->raw_seen, (uint32_t)n + 1, __ATOMIC_RELAXED);
        const NvnPoolHost *h = e->pool_slot && e->pool_slot <= NVN_MAX_POOLS
                                   ? &g_nvn.pools[e->pool_slot - 1]
                                   : NULL;
        uint8_t *s = h && __atomic_load_n(&h->used, __ATOMIC_ACQUIRE) && h->cpu &&
                             raw_pool_live(e) && t->pool == e->pool_slot &&
                             t->pool_serial == e->pool_serial &&
                             !(((uintptr_t)h->cpu + e->off) & (O2N_RAWGOB - 1))
                         ? h->cpu + e->off
                         : NULL;
        RawTex snapshot = *e;
        /* Transfer ownership of the hashes to the snapshot. A concurrent
           release must leave them allocated until the producer finishes. */
        e->gob = -1;
        e = &snapshot;
        uint64_t size = e->end - e->off;
        uint64_t room = s ? h->size - e->base : 0;
        uint8_t *base = s ? h->cpu + e->base : NULL;
        uint32_t format = t->format, width = t->width, height = t->height;
        o2n_spin_unlock(&g_raw_lock);
        uint64_t probe = s ? raw_bind_probe(s, size) : 0;
        if (s && (e->gob < 0 || e->whole || probe != e->probe)) {
            bool first = e->gob < 0;
            if (first) {
                o2n_spin_lock(&g_raw_lock);
                e->gob = o2n_rawgob_take(g_raw_gob_used,
                                         (uint32_t)(sizeof(g_raw_gob_used) / 8), raw_gobs(e));
                o2n_spin_unlock(&g_raw_lock);
                if (e->gob >= 0) {
                    o2n_memset(g_raw_gob + e->gob, 0, raw_gobs(e) * sizeof(g_raw_gob[0]));
                    /* A texture made here before left it converted. */
                    e->cpu = (uint64_t)(uintptr_t)base;
                    uint64_t had = raw_covered(base, room, NULL);
                    if (had > e->off - e->base) {
                        e->lo = e->off;
                        e->hi = e->base + had < e->end ? e->base + had : e->end;
                        e->bound = true;
                        __atomic_fetch_add(&g_raw_bind_again, 1, __ATOMIC_RELAXED);
                        if (raw_sig_mapped(s, size, &e->sig)) {
                            raw_mark(s, size, &e->mark);
                        }
                    }
                }
                e->whole = RAW_BIND_WHOLE;
            }
            if (e->gob < 0) {
                /* Not looked at again (its data stays in the wrong order). */
                __atomic_fetch_add(&g_raw_bind_full, 1, __ATOMIC_RELAXED);
            } else {
                bool had = e->bound;
                uint64_t before = __atomic_load_n(&g_raw_bind_now, __ATOMIC_RELAXED),
                         after = __atomic_load_n(&g_raw_bind_then, __ATOMIC_RELAXED);
                done = raw_gob_pass(e, s);
                if (done && first && n < 120 && __atomic_load_n(&g_raw_bind_n, __ATOMIC_RELAXED) < 64) {
                    O2N_INFO("NVN: bind slot=%u fmt=%x byte edge proxy=%lu/%lu", slot, format,
                             (unsigned long)(__atomic_load_n(&g_raw_bind_now, __ATOMIC_RELAXED) - before),
                             (unsigned long)(__atomic_load_n(&g_raw_bind_then, __ATOMIC_RELAXED) - after));
                }
                e->whole -= e->whole != 0;
                e->probe = probe;
                if (done) {
                    __atomic_fetch_add(&g_raw_bind_gobs, done, __ATOMIC_RELAXED);
                    __atomic_fetch_add(&g_raw_bind_n, !had, __ATOMIC_RELAXED);
                    __atomic_fetch_add(&g_raw_bind_more, had, __ATOMIC_RELAXED);
                    e->bound = true;
                    e->probe = raw_bind_probe(s, size);
                    e->whole = RAW_BIND_WHOLE;
                    e->sig = 0;
                    if (raw_sig_mapped(s, size, &e->sig)) {
                        raw_mark(s, size, &e->mark);
                    }
                    if (!had && __atomic_load_n(&g_raw_bind_n, __ATOMIC_RELAXED) <= 2 * RAW_LOG_FIRST) {
                        O2N_INFO("NVN: texture %u (format 0x%x, %ux%u, pool %u + 0x%lx, 0x%lx "
                                 "bytes): Switch 2 tiled data the game never flushed, converted "
                                 "as a command binds it (%u of %u GOBs) at present %lu",
                                 slot, format, width, height, e->pool_slot,
                                 (unsigned long)e->off, (unsigned long)size, done, raw_gobs(e),
                                 (unsigned long)n);
                    }
                }
            }
        }
        o2n_spin_lock(&g_raw_lock);
        RawTex *live = raw_current(e);
        if (live && raw_pool_live(e) && e->pool_slot == pool) {
            *live = *e;
            if (s && e->gob < 0) {
                __atomic_store_n(&t->raw, NVN_RAW_INIT, __ATOMIC_RELAXED);
            }
        } else if (e->gob >= 0) {
            o2n_rawgob_free(g_raw_gob_used, e->gob, raw_gobs(e));
        }
    }
    uint64_t elapsed = armGetSystemTick() - t0;
    g_nvn_raw_bind_ticks += elapsed;
    g_raw_bind_ns += armTicksToNs(elapsed);
    o2n_spin_unlock(&g_raw_lock);
    raw_finish(pool);
    return done != 0;
}

/* nvnMemoryPoolFlushMappedRange: converts what the range covers of each
   candidate's storage, before the flush itself. */
static void raw_flush(const NvnPool *p, int64_t off, size_t n)
{
    if (!__atomic_load_n(&g_raw_n, __ATOMIC_ACQUIRE) || !p) {
        return;
    }
    NvnPool storage;
    o2n_memcpy(&storage, p, sizeof(storage));
    p = &storage;
    if (p->magic != NVN_POOL_MAGIC || !p->mem || off < 0 || !n ||
        (uint64_t)off > p->size || n > p->size - (uint64_t)off ||
        !p->slot || p->slot > NVN_MAX_POOLS ||
        !__atomic_load_n(&g_raw_in_pool[p->slot], __ATOMIC_RELAXED)) {
        return;
    }
    uint64_t f0 = (uint64_t)off, f1 = f0 + n;
    uint32_t pool = p->slot;
    raw_claim(pool);
    o2n_spin_lock(&g_raw_lock);
    raw_scan_begin(pool);
    uint64_t flush_id = ++g_raw_flush_id;
    uint32_t i;
    while (raw_scan_next(pool, &i)) {
        RawTex *e = raw_at(i);
        if (e->flush_id == flush_id) {
            continue;
        }
        NvnTexHost *owner = raw_owner(e);
        if (!owner || !raw_pool_live(e)) {
            raw_remove(i);
            continue;
        }
        if (f0 >= e->end || f1 <= e->off || e->end > p->size ||
            g_nvn.pools[p->slot - 1].cpu != p->mem) {
            continue;
        }
        nvn_note_writer(owner, NVN_WRITE_FLUSH);
        uint32_t format = owner->format, width = owner->width, height = owner->height;
        e->flush_id = flush_id;
        RawTex snapshot = *e;
        e->gob = -1;
        e = &snapshot;
        o2n_spin_unlock(&g_raw_lock);
        if (e->at_init) {
            /* Converted at init (raw_init): the same data flushed converts
               nothing; data the game wrote again since is converted. */
            if (raw_holds(p->mem + e->off, e->end - e->off, &e->mark, false)) {
                if (__atomic_add_fetch(&g_raw_init_flushed, 1, __ATOMIC_RELAXED) <= RAW_LOG_MORE) {
                    O2N_INFO("NVN: texture %u (format 0x%x, %ux%u; pool %u + 0x%lx, 0x%lx "
                             "bytes): flushed holding what it held after init%s: nothing "
                             "converted",
                             e->slot, format, width, height,
                             e->pool_slot, (unsigned long)e->base,
                             (unsigned long)(e->end - e->base),
                             e->again ? " (found converted there)" : "");
                }
                o2n_spin_lock(&g_raw_lock);
                raw_remove_current(e);
                continue;
            }
            __atomic_fetch_add(&g_raw_init_rewritten, 1, __ATOMIC_RELAXED);
            if (e->again &&
                __atomic_add_fetch(&g_raw_init_again_rewritten, 1, __ATOMIC_RELAXED) <= RAW_LOG_MORE) {
                O2N_INFO("NVN: texture %u (format 0x%x, %ux%u; pool %u + 0x%lx): found converted "
                         "at init, written again by its flush: converted there",
                         e->slot, format, width, height,
                         e->pool_slot, (unsigned long)e->base);
            }
            e->at_init = false;
            e->again = false;
            e->lo = e->hi = 0;
        }
        if (e->gob >= 0) { /* a bind converted it: what was written since */
            uint32_t k = raw_gob_pass(e, p->mem + e->off);
            if (k) {
                __atomic_fetch_add(&g_raw_bind_gobs, k, __ATOMIC_RELAXED);
                __atomic_fetch_add(&g_raw_bind_more, 1, __ATOMIC_RELAXED);
                e->bound = true;
                e->sig = 0;
                if (raw_sig_mapped(p->mem + e->off, e->end - e->off, &e->sig)) {
                    raw_mark(p->mem + e->off, e->end - e->off, &e->mark);
                }
            }
            o2n_spin_lock(&g_raw_lock);
            RawTex *live = raw_current(e);
            if (live && raw_matches(live, p)) {
                *live = *e;
            } else {
                o2n_rawgob_free(g_raw_gob_used, e->gob, raw_gobs(e));
            }
            continue;
        }
        if (g_nvn_raw_bind && e->lo == e->hi) {
            /* Made again over data a texture left converted, flushed as it is. */
            uint64_t had = raw_covered(p->mem + e->base, p->size - e->base, NULL);
            if (had > e->off - e->base) {
                e->lo = e->off;
                e->hi = e->base + had < e->end ? e->base + had : e->end;
            }
        }
        /* The covered part, widened to whole 128-byte units of the storage. */
        uint64_t a = f0 > e->off ? f0 : e->off, b = f1 < e->end ? f1 : e->end;
        a = e->off + ((a - e->off) & ~127ull);
        b = e->off + ((b - e->off + 127) & ~127ull);
        bool changed = false;
        if (e->lo == e->hi) {
            changed = raw_swap(p->mem + a, b - a);
            if (changed) {
                e->lo = a;
                e->hi = b;
            }
        } else {
            if (a < e->lo) {
                changed |= raw_swap(p->mem + a, (b < e->lo ? b : e->lo) - a);
            }
            if (b > e->hi) {
                uint64_t s = a > e->hi ? a : e->hi;
                changed |= raw_swap(p->mem + s, b - s);
            }
            if (changed && a <= e->hi && b >= e->lo) {
                e->lo = a < e->lo ? a : e->lo;
                e->hi = b > e->hi ? b : e->hi;
            } else if (changed) {
                /* Two converted parts with a gap: only one range is kept;
                   the gap would be converted by a later flush over it, and
                   the part not kept a second time. */
                __atomic_fetch_add(&g_raw_split, 1, __ATOMIC_RELAXED);
                if (b - a > e->hi - e->lo) {
                    e->lo = a;
                    e->hi = b;
                }
            }
        }
        if (changed) {
            __atomic_fetch_add(&g_raw_bytes, b - a, __ATOMIC_RELAXED);
        }
        if (e->lo == e->off && e->hi == e->end) {
            if (g_raw_done < RAW_LOG_FIRST) {
                O2N_INFO("NVN: texture %u (format 0x%x, %ux%u): Switch 2 tiled data converted at "
                         "the game's flush (pool %u offset 0x%lx, 0x%lx bytes; flush 0x%lx + "
                         "0x%lx)",
                         e->slot, format, width, height,
                         e->pool_slot, (unsigned long)e->off, (unsigned long)(e->end - e->off),
                         (unsigned long)f0, (unsigned long)n);
            }
            /* Noted by address, as at init: a texture made again over this
               data must not exchange it back. */
            RawMark mk;
            raw_mark(p->mem + e->off, e->end - e->off, &mk);
            o2n_spin_lock(&g_raw_lock);
            if (raw_pool_live(e)) {
                raw_init_note((uint64_t)(uintptr_t)(p->mem + e->base), e->end - e->base,
                              e->off - e->base, &mk, true);
            }
            g_raw_init_noted_flush++;
            g_raw_done++;
            raw_remove_current(e);
            continue;
        }
        if (changed && __atomic_fetch_add(&g_raw_partial, 1, __ATOMIC_RELAXED) < RAW_LOG_FIRST) {
            O2N_INFO("NVN: texture %u: a flush covers part of its storage (0x%lx..0x%lx of "
                     "0x%lx..0x%lx); that part converted",
                     e->slot, (unsigned long)a, (unsigned long)b, (unsigned long)e->off,
                     (unsigned long)e->end);
        }
        o2n_spin_lock(&g_raw_lock);
        RawTex *live = raw_current(e);
        if (live && raw_matches(live, p)) {
            *live = *e;
        }
    }
    raw_scan_end(pool);
    o2n_spin_unlock(&g_raw_lock);
    raw_finish(pool);
}

/* A range overlap alone does not tell us whether these bytes contain
   tiled image data. Distinguish uploads from readbacks and buffer clears. */
static void raw_copy(uint64_t dst, size_t n, const char *op)
{
    if (!__atomic_load_n(&g_raw_n, __ATOMIC_ACQUIRE)) {
        return;
    }
    o2n_spin_lock(&g_raw_lock);
    for (uint32_t i = 0; i < raw_count_locked(); i++) {
        if (i && !(i & 63u)) {
            /* This is an overlap diagnostic. Do not monopolize the table. */
            o2n_spin_unlock(&g_raw_lock);
            o2n_spin_lock(&g_raw_lock);
            if (i >= raw_count_locked()) {
                break;
            }
        }
        const RawTex *e = raw_at(i);
        if (e->gpu && n && raw_pool_live(e) && raw_owner(e) &&
            (dst < e->gpu ? e->gpu - dst < n : dst - e->gpu < e->end - e->off)) {
            uint64_t k = ++g_raw_copies;
            if (g_o2n_gfx.diagnostics && (k <= RAW_LOG_FIRST ||
                (k <= 65536 && !(k & (k - 1))))) {
                RawTex snapshot = *e;
                e = &snapshot;
                o2n_spin_unlock(&g_raw_lock);
                O2N_INFO("NVN: raw overlap %lu %s dst %lx bytes %lx texture %u pool %u "
                         "storage %lx bytes %lx converted at init %u",
                         (unsigned long)k, op, (unsigned long)dst, (unsigned long)n, e->slot,
                         e->pool_slot, (unsigned long)e->gpu, (unsigned long)(e->end - e->off),
                         e->at_init);
                return;
            }
            break;
        }
    }
    o2n_spin_unlock(&g_raw_lock);
}

/* The supervisor samples counters without waiting for a producer
   faulting on a cold page. */
static void raw_summary(bool final)
{
    static uint64_t last_deferred;
    uint64_t deferred = __atomic_load_n(&g_tiled_deferred, __ATOMIC_RELAXED);
    if (g_nvn_tiled_use && (final || deferred != last_deferred)) {
        last_deferred = deferred;
        O2N_INFO("NVN: tiled_data use deferred=%lu converted_on_use=%lu skipped_unused=%lu "
                 "raw_swap=%lu us",
                 (unsigned long)deferred,
                 (unsigned long)__atomic_load_n(&g_tiled_converted, __ATOMIC_RELAXED),
                 (unsigned long)__atomic_load_n(&g_tiled_unused, __ATOMIC_RELAXED),
                 (unsigned long)(armTicksToNs(__atomic_load_n(&g_raw_swap_ticks,
                                                              __ATOMIC_RELAXED)) / 1000u));
    }
    o2n_spin_lock(&g_raw_lock);
    bool show = final ? g_raw_made != 0 : g_raw_done != g_raw_logged;
    uint64_t made = g_raw_made, done = g_raw_done, gone = g_raw_gone,
             bytes = __atomic_load_n(&g_raw_bytes, __ATOMIC_RELAXED),
             split = __atomic_load_n(&g_raw_split, __ATOMIC_RELAXED), alias = g_raw_alias, copies = g_raw_copies;
    uint64_t idone = __atomic_load_n(&g_raw_init_done, __ATOMIC_RELAXED),
             ibytes = __atomic_load_n(&g_raw_init_bytes, __ATOMIC_RELAXED),
             iagain = __atomic_load_n(&g_raw_init_again, __ATOMIC_RELAXED),
             iflushed = __atomic_load_n(&g_raw_init_flushed, __ATOMIC_RELAXED),
             irewritten = __atomic_load_n(&g_raw_init_rewritten, __ATOMIC_RELAXED),
             ioverlaps = g_raw_init_overlaps,
             igrown = __atomic_load_n(&g_raw_init_grown, __ATOMIC_RELAXED), taken = g_raw_taken,
             noted = g_raw_init_noted_flush;
    uint32_t left = raw_count_locked(), converted = 0;
    if (final) {
        for (uint32_t i = 0; i < left; i++) {
            const RawTex *e = raw_at(i);
            converted += e->at_init || e->bound;
        }
    }
    show = show || (!final && idone + iagain != g_raw_init_logged);
    g_raw_logged = done;
    g_raw_init_logged = idone + iagain;
    bool log_bind = g_nvn_raw_bind && (show || final);
    uint64_t bind_n = __atomic_load_n(&g_raw_bind_n, __ATOMIC_RELAXED),
             gobs = __atomic_load_n(&g_raw_bind_gobs, __ATOMIC_RELAXED),
             more = __atomic_load_n(&g_raw_bind_more, __ATOMIC_RELAXED),
             again = __atomic_load_n(&g_raw_bind_again, __ATOMIC_RELAXED),
             full_bind = __atomic_load_n(&g_raw_bind_full, __ATOMIC_RELAXED), images = g_raw_bind_img,
             us = g_raw_bind_ns / 1000,
             now = __atomic_load_n(&g_raw_bind_now, __ATOMIC_RELAXED),
             then = __atomic_load_n(&g_raw_bind_then, __ATOMIC_RELAXED),
             busy = __atomic_load_n(&g_raw_bind_busy, __ATOMIC_RELAXED);
    o2n_spin_unlock(&g_raw_lock);
    if (log_bind) {
        O2N_INFO("NVN: bind conversion: %lu textures, %lu GOBs, %lu updates, %lu reused, "
                 "%lu hash allocation failures, %lu busy, %lu image binds, %lu us, "
                 "edge distance %lu before and %lu after",
                 (unsigned long)bind_n, (unsigned long)gobs, (unsigned long)more,
                 (unsigned long)again, (unsigned long)full_bind, (unsigned long)busy,
                 (unsigned long)images, (unsigned long)us, (unsigned long)now, (unsigned long)then);
    }
    if (show) {
        uint64_t raw_swap_us =
            armTicksToNs(__atomic_load_n(&g_raw_swap_ticks, __ATOMIC_RELAXED)) / 1000u;
        O2N_INFO("NVN: Switch 2 tiled CPU data: %lu candidate textures, %lu converted whole at a "
                 "flush (%lu MiB exchanged), %u tracked, %lu written by the GPU, "
                 "%lu with split parts, %lu aliases, %lu GPU destination overlaps",
                 (unsigned long)made, (unsigned long)done, (unsigned long)(bytes >> 20), left,
                 (unsigned long)gone, (unsigned long)split,
                 (unsigned long)alias, (unsigned long)copies);
        if (final) {
            O2N_INFO("NVN: tiled CPU candidates still tracked: %u converted at init or bind, "
                     "%u without init or bind conversion", converted, left - converted);
        }
        O2N_INFO("NVN: Switch 2 tiled raw_swap: %lu us", (unsigned long)raw_swap_us);
        /* Short: a log line holds O2N_LOG_LINE_MAX bytes. */
        O2N_INFO("NVN: tiled CPU data at init: %lu converted (%lu MiB, %lu past an earlier "
                 "part), %lu found converted, %lu took over, %lu overlaps; then %lu flushed "
                 "unchanged, %lu written again; %lu flush conversions noted",
                 (unsigned long)idone, (unsigned long)(ibytes >> 20), (unsigned long)igrown,
                 (unsigned long)iagain, (unsigned long)taken, (unsigned long)ioverlaps,
                 (unsigned long)iflushed, (unsigned long)irewritten, (unsigned long)noted);
    }
}

/* --- Switch 2 tiled data already in CPU-inaccessible storage -----------------
 *
 * The CPU may not touch a pool made without CPU access once
 * nvnMemoryPoolInitialize has run (NVN flushes it there), so whatever data
 * such a pool holds is in it from then on: the game reads a texture file,
 * makes a pool over it and the texture in it (packaged textures, for
 * example, in pools of flags 0x21, each the size of its texture). No flush
 * follows, so raw_flush never sees that data; it is converted from the
 * Switch 2's GOB order at nvnTextureInitialize instead, before the texture's
 * memory block is made. Only packaged and block-compressed textures (asset
 * data): render targets and textures the GPU fills have no data at init.
 * Each range of a pool is converted once per pool lifetime (a second
 * texture over the same storage, as a view, finds it done), and pages of
 * lazy memory never mapped (never written: zeros) are left alone.
 *
 * Data that arrives later. A page the exchange left unchanged at init (lazy
 * memory never mapped, or every chunk pair equal, as in zeros) stays pending:
 * its data may come later. At each submit (service thread, before the commands
 * that may read them) one 128-byte unit of each pending texture is probed;
 * once one has unequal chunk pairs, every pending page of that texture is
 * exchanged, and a page the exchange changes is done and cleaned from the
 * CPU's cache (the Switch 2 is coherent, so the game cleans nothing).
 * Exchanging a page whose pairs are all equal changes nothing, so a pending
 * page can be tried again safely. Not covered: a page the game has written
 * only partly when it is exchanged (the rest stays in Switch 2 order), and new
 * data whose pairs are all equal (it reads the same either way, but stays
 * uncleaned). Pages under a GPU copy, clear or resolve into the storage
 * (through any texture over it), of a finalized texture or pool, and of a
 * texture still unchanged after NOCPU_PEND_SWEEPS submits are not tried any
 * more. Textures shaders may store to or the video decoder writes get no
 * pending pages. */

#define NOCPU_MAX 16384u
#define NOCPU_PEND_MAX 512u
#define NOCPU_PEND_WORDS 8192u    /* 64-bit words of page bits: 512 Ki pages */
#define NOCPU_PEND_SWEEPS 4096u   /* submits a texture with no new data is probed */
#define NOCPU_SWEEP_BYTES (4u << 20) /* exchanged per submit at most */

typedef struct {
    uint32_t pool_slot, serial;
    uint64_t off, end;
} NoCpuRange;

/* A texture with pending pages: bit i of its words is page i of its storage
   (the first and last pages may be partial). */
typedef struct {
    uint8_t *base;
    uint64_t off, size; /* in the pool */
    uint32_t id, pool_slot, serial, tex;
    uint32_t word0, nwords, npages, left;
    uint32_t cursor, sweeps;
    bool ready; /* every page was tried at init (until then the sweep leaves it) */
    bool hot;   /* new data seen: its pending pages are being exchanged */
} NoCpuPend;

static NoCpuRange g_nocpu[NOCPU_MAX];
static uint32_t g_nocpu_n;
static O2nSpin g_nocpu_lock = O2N_SPIN_INIT;
static uint64_t g_nocpu_tex, g_nocpu_bytes, g_nocpu_again, g_nocpu_zero;
/* Under g_nocpu_lock: */
static NoCpuPend g_pend[NOCPU_PEND_MAX];
static uint32_t g_pend_n, g_pend_ids, g_pend_words;
static uint64_t g_pend_bits[NOCPU_PEND_WORDS];
/* Relaxed atomics (o2n_nvn_pkg_status logs them): textures with pending
   pages, converted later (and bytes), given up (and pages), stopped (GPU
   write, finalize) and not tracked (table full). */
static uint64_t g_pend_made, g_pend_late, g_pend_late_bytes, g_pend_gaveup, g_pend_gaveup_pages,
    g_pend_stopped, g_pend_full;
/* Set once the first texture has pending pages: before, nothing looks. */
static uint32_t g_pend_n_seen;

/* Forgets the ranges of pools gone (or made again). Lock held. */
static void nocpu_compact(void)
{
    uint32_t k = 0;
    for (uint32_t i = 0; i < g_nocpu_n; i++) {
        const NvnPoolHost *h = &g_nvn.pools[g_nocpu[i].pool_slot - 1];
        if (__atomic_load_n(&h->used, __ATOMIC_RELAXED) && h->serial == g_nocpu[i].serial) {
            g_nocpu[k++] = g_nocpu[i];
        }
    }
    g_nocpu_n = k;
}

/* Page i of a pending texture: its bytes and length. */
static uint8_t *pend_page(const NoCpuPend *e, uint32_t i, uint64_t *len)
{
    uintptr_t b = (uintptr_t)e->base, end = b + e->size;
    uintptr_t lo = i ? (b & ~(uintptr_t)0xFFF) + ((uintptr_t)i << 12) : b;
    uintptr_t hi = (lo | 0xFFF) + 1;
    *len = (hi < end ? hi : end) - lo;
    return (uint8_t *)lo;
}

static bool pend_bit(const NoCpuPend *e, uint32_t i)
{
    return (g_pend_bits[e->word0 + (i >> 6)] >> (i & 63)) & 1;
}

/* Whether the page holds what was written there: not lazy memory never
   mapped, nor a chunk given back (both read zero, and a touch would map
   them). */
static bool page_mapped(const void *p)
{
    uint64_t a = (uint64_t)(uintptr_t)p;
    return (!o2n_commit_inside(&g_o2n_commit, a) || o2n_commit_mapped(&g_o2n_commit, a)) &&
           !o2n_nvn_gb_out(a);
}

/* Removes pending texture i. Lock held. */
static void pend_remove(uint32_t i)
{
    NoCpuPend *e = &g_pend[i];
    NvnPoolHost *pool = &g_nvn.pools[e->pool_slot - 1];
    if (pool->serial == e->serial) {
        __atomic_sub_fetch(&pool->cold_pending, 1, __ATOMIC_RELEASE);
    }
    if (e->word0 + e->nwords == g_pend_words) {
        g_pend_words = e->word0; /* the last bits made: free them */
    }
    g_pend[i] = g_pend[--g_pend_n];
    if (!g_pend_n) {
        g_pend_words = 0;
    }
}

/* Moves the page bits of the pending textures together, so the space of
   those removed is used again (in the order of their words: each moves
   down, never over one not moved yet). Lock held. */
static void pend_pack(void)
{
    uint32_t w = 0;
    for (uint32_t k = 0; k < g_pend_n; k++) {
        int best = -1;
        for (uint32_t i = 0; i < g_pend_n; i++) {
            if (g_pend[i].word0 >= w && (best < 0 || g_pend[i].word0 < g_pend[best].word0)) {
                best = (int)i;
            }
        }
        if (best < 0) {
            break;
        }
        NoCpuPend *e = &g_pend[best];
        for (uint32_t j = 0; j < e->nwords; j++) {
            g_pend_bits[w + j] = g_pend_bits[e->word0 + j];
            __asm__ volatile("" ::: "memory"); /* no memmove call (game threads) */
        }
        e->word0 = w;
        w += e->nwords;
    }
    g_pend_words = w;
}

/* A pending texture for the pool storage [off, off + size) at base, not
   ready yet; its id, or 0 when the table is full. Lock held. */
static uint32_t pend_add(uint8_t *base, uint64_t off, uint64_t size, uint32_t pool_slot,
                         uint32_t serial)
{
    uintptr_t b = (uintptr_t)base;
    uint32_t npages = (uint32_t)(((b + size - 1) >> 12) - (b >> 12) + 1);
    uint32_t nwords = (npages + 63) / 64;
    if (nwords > NOCPU_PEND_WORDS - g_pend_words) {
        pend_pack();
    }
    if (g_pend_n == NOCPU_PEND_MAX || nwords > NOCPU_PEND_WORDS - g_pend_words) {
        return 0;
    }
    uint32_t id = ++g_pend_ids ? g_pend_ids : ++g_pend_ids;
    g_pend[g_pend_n++] = (NoCpuPend){.base = base, .off = off, .size = size, .id = id,
                                     .pool_slot = pool_slot, .serial = serial,
                                     .word0 = g_pend_words, .nwords = nwords, .npages = npages};
    o2n_memset(&g_pend_bits[g_pend_words], 0, nwords * sizeof(uint64_t));
    __atomic_add_fetch(&g_nvn.pools[pool_slot - 1].cold_pending, 1, __ATOMIC_RELEASE);
    g_pend_words += nwords;
    return id;
}

static int pend_find(uint32_t id)
{
    for (uint32_t i = 0; i < g_pend_n; i++) {
        if (g_pend[i].id == id) {
            return (int)i;
        }
    }
    return -1;
}

/* nvnTextureInitialize after its call: the texture slot of a pending
   texture (slot 0: the texture was not made, so it goes). */
static void nocpu_pend_bind(uint32_t id, uint32_t slot)
{
    if (!id) {
        return;
    }
    o2n_spin_lock(&g_nocpu_lock);
    int i = pend_find(id);
    if (i >= 0) {
        if (slot) {
            g_pend[i].tex = slot;
        } else {
            pend_remove((uint32_t)i);
        }
    }
    o2n_spin_unlock(&g_nocpu_lock);
}

/* The texture is finalized (by_storage false: its own pages), or the GPU
   writes it (true: the pages of every pending texture over its storage,
   which a view shares; the GPU tiles what it writes itself). Those pages
   are not tried any more. */
static void nocpu_pend_tex_gone(const NvnTex *t, bool by_storage)
{
    if (!t || !__atomic_load_n(&g_pend_n_seen, __ATOMIC_RELAXED)) {
        return;
    }
    const NvnPoolHost *h = by_storage ? pool_host(t->pool) : NULL;
    if (by_storage && (!h || t->off < 0)) {
        return;
    }
    uint64_t off = (uint64_t)t->off, end = off + t->storage_size;
    o2n_spin_lock(&g_nocpu_lock);
    for (uint32_t i = 0; i < g_pend_n;) {
        const NoCpuPend *e = &g_pend[i];
        bool hit = by_storage ? e->pool_slot == t->pool->slot && e->serial == h->serial &&
                                    off < e->off + e->size && e->off < end
                              : t->slot && e->tex == t->slot;
        if (hit) {
            __atomic_add_fetch(&g_pend_stopped, 1, __ATOMIC_RELAXED);
            pend_remove(i);
        } else {
            i++;
        }
    }
    o2n_spin_unlock(&g_nocpu_lock);
}

/* nvnMemoryPoolFinalize, before the game may free the memory: nothing reads
   it any more (a sweep in progress holds the lock). */
static void nocpu_pend_pool_gone(uint32_t pool_slot)
{
    if (!__atomic_load_n(&g_pend_n_seen, __ATOMIC_RELAXED)) {
        return;
    }
    o2n_spin_lock(&g_nocpu_lock);
    for (uint32_t i = 0; i < g_pend_n;) {
        if (g_pend[i].pool_slot == pool_slot) {
            __atomic_add_fetch(&g_pend_stopped, 1, __ATOMIC_RELAXED);
            pend_remove(i);
        } else {
            i++;
        }
    }
    o2n_spin_unlock(&g_nocpu_lock);
}

/* Whether the pool in slot (with its serial) has converted ranges. */
static bool nocpu_pool_has(uint32_t slot, uint32_t serial)
{
    if (!__atomic_load_n(&g_nocpu_tex, __ATOMIC_RELAXED)) {
        return false;
    }
    bool has = false;
    o2n_spin_lock(&g_nocpu_lock);
    for (uint32_t i = 0; i < g_nocpu_n && !has; i++) {
        has = g_nocpu[i].pool_slot == slot && g_nocpu[i].serial == serial;
    }
    o2n_spin_unlock(&g_nocpu_lock);
    return has;
}

/* Under g_nocpu_lock: bytes put back, pools. */
static uint64_t g_nocpu_back_bytes;
static uint32_t g_nocpu_back_pools;

/* The pool in slot is finalized: its converted ranges go back to the Switch
   2's order (o2n/nvn_priv.h). On the console a finalized pool's memory keeps
   its bytes, and a game may make a pool over them again with its textures over
   the same data without writing it; the new pool's textures are converted at
   nvnTextureInitialize, and the exchange is its own inverse, so data left in
   the Switch 1's order would go back to the Switch 2's (a lattice of swapped
   32-byte chunks). Pages never exchanged stay as they are: lazy memory never
   mapped, chunks given back, and pages still pending (their data has not
   arrived, or the sweep has not exchanged it yet). A page the GPU wrote goes
   back as well: the Switch 2 order of what it wrote, which the new pool's
   conversion turns back. Service thread, after the pool's GPU blocks are gone
   and before its memory is noted or given back (fin_keep); the sweep runs on
   this thread too, so no exchange is under way. */
void o2n_nvn_nocpu_pool_gone(uint32_t slot)
{
    if (!slot || slot > NVN_MAX_POOLS || !__atomic_load_n(&g_nocpu_tex, __ATOMIC_RELAXED)) {
        return;
    }
    const NvnPoolHost *h = &g_nvn.pools[slot - 1];
    uint32_t serial = h->serial;
    uint8_t *mem = h->cpu;
    uint64_t back = 0;
    o2n_spin_lock(&g_nocpu_lock);
    uint32_t k = 0;
    for (uint32_t i = 0; i < g_nocpu_n; i++) {
        const NoCpuRange r = g_nocpu[i];
        if (r.pool_slot != slot || r.serial != serial) {
            g_nocpu[k++] = r;
            continue;
        }
        if (!mem) {
            continue;
        }
        const NoCpuPend *e = NULL; /* its pending pages, if any */
        for (uint32_t j = 0; j < g_pend_n && !e; j++) {
            if (g_pend[j].pool_slot == slot && g_pend[j].serial == serial &&
                g_pend[j].off == r.off) {
                e = &g_pend[j];
            }
        }
        uint32_t page = 0;
        for (uint64_t a = r.off; a < r.end; page++) {
            uint64_t addr = (uint64_t)(uintptr_t)(mem + a);
            uint64_t len = ((addr | 0xFFF) + 1) - addr;
            if (len > r.end - a) {
                len = r.end - a;
            }
            if (page_mapped(mem + a) && !(e && page < e->npages && pend_bit(e, page))) {
                dcache_flush(mem + a, len);
                raw_swap(mem + a, len);
                dcache_flush(mem + a, len);
                back += len;
            }
            a += len;
        }
    }
    g_nocpu_n = k;
    for (uint32_t i = 0; i < g_pend_n;) {
        if (g_pend[i].pool_slot == slot) {
            __atomic_add_fetch(&g_pend_stopped, 1, __ATOMIC_RELAXED);
            pend_remove(i);
        } else {
            i++;
        }
    }
    if (back) {
        g_nocpu_back_bytes += back;
        g_nocpu_back_pools++;
    }
    o2n_spin_unlock(&g_nocpu_lock);
}

/* Whether one 128-byte unit of a pending page (the cursor's) has unequal
   chunk pairs: new data. Lock held. */
static bool pend_probe(NoCpuPend *e)
{
    for (uint32_t k = 0; k < e->npages; k++) {
        uint32_t i = (e->cursor + k) % e->npages;
        if (!pend_bit(e, i)) {
            continue;
        }
        e->cursor = i + 1;
        uint64_t len;
        uint8_t *p = pend_page(e, i, &len);
        if (len < 128 || !page_mapped(p)) {
            return false;
        }
        uint64_t unit = (uint64_t)(e->sweeps * 7u) % (len / 128);
        return !o2n_s2tile_equal(p + unit * 128);
    }
    return false;
}

/* Exchanges the pending pages of a texture with new data, up to *budget
   bytes; whether it got through them all. Lock held. */
static bool pend_exchange(NoCpuPend *e, uint64_t *budget)
{
    for (uint32_t i = 0; i < e->npages; i++) {
        if (!pend_bit(e, i)) {
            continue;
        }
        uint64_t len;
        uint8_t *p = pend_page(e, i, &len);
        if (!page_mapped(p)) {
            continue;
        }
        if (len > *budget) {
            return false;
        }
        *budget -= len;
        dcache_flush(p, len);
        if (raw_swap(p, len)) {
            dcache_flush(p, len);
            if (g_nvn_tiled_use) {
                __atomic_add_fetch(&g_nvn_tiled_ver, 1, __ATOMIC_RELEASE);
            }
            o2n_nvn_cold_written(e->pool_slot, p, len);
            g_pend_bits[e->word0 + (i >> 6)] &= ~(1ull << (i & 63));
            e->left--;
            e->sweeps = 0;
            __atomic_add_fetch(&g_pend_late_bytes, len, __ATOMIC_RELAXED);
        }
    }
    return true;
}

/* Service thread, at each submit: converts pending pages whose data has
   arrived since. */
void o2n_nvn_nocpu_sweep(void)
{
    if (!__atomic_load_n(&g_pend_n_seen, __ATOMIC_RELAXED)) {
        return;
    }
    uint64_t budget = NOCPU_SWEEP_BYTES;
    o2n_spin_lock(&g_nocpu_lock);
    for (uint32_t i = 0; i < g_pend_n;) {
        NoCpuPend *e = &g_pend[i];
        if (!e->ready) {
            i++;
            continue;
        }
        const NvnPoolHost *h = &g_nvn.pools[e->pool_slot - 1];
        if (!__atomic_load_n(&h->used, __ATOMIC_ACQUIRE) || h->serial != e->serial) {
            __atomic_add_fetch(&g_pend_stopped, 1, __ATOMIC_RELAXED);
            pend_remove(i);
            continue;
        }
        if (!e->hot) {
            if (++e->sweeps > NOCPU_PEND_SWEEPS) {
                __atomic_add_fetch(&g_pend_gaveup, 1, __ATOMIC_RELAXED);
                __atomic_add_fetch(&g_pend_gaveup_pages, e->left, __ATOMIC_RELAXED);
                pend_remove(i);
                continue;
            }
            e->hot = pend_probe(e);
        }
        if (e->hot && budget) {
            if (pend_exchange(e, &budget)) {
                e->hot = false; /* through them all: what is left waits for more data */
            }
            if (!e->left) {
                __atomic_add_fetch(&g_pend_late, 1, __ATOMIC_RELAXED);
                pend_remove(i);
                continue;
            }
        }
        i++;
    }
    o2n_spin_unlock(&g_nocpu_lock);
}

/* Converts the texture's storage; the id of its pending pages (0: none). */
/* skip: bytes at the start of the storage that are never read (levels a
   texture leaves out, tex_cut): not converted, never pending. */
static uint32_t nocpu_convert(const NvnTex *t, uint64_t skip, uint64_t size, bool *failed)
{
    const NvnPool *p = t->pool;
    NvnPoolHost *h = pool_host(p);
    uint32_t bw = 1, bh = 1;
    o2n_nvn_block_size(t->format, &bw, &bh);
    size &= ~127ull;
    if (!h || !p->mem || !(p->flags & NVN_POOL_CPU_NO_ACCESS) || (p->flags & NVN_POOL_VIRTUAL) ||
        t->target == NVN_TARGET_BUFFER || (!t->has_layout && bw == 1 && bh == 1) ||
        (t->flags & (NVN_TEX_LINEAR | NVN_TEX_LINEAR_RENDER_TARGET | NVN_TEX_COMPRESSIBLE |
                     NVN_TEX_DISPLAY)) ||
        t->off < 0 || (t->off & 127) || size < 128 || (uint64_t)t->off > p->size ||
        size > p->size - (uint64_t)t->off || skip >= size) {
        return 0;
    }
    uint64_t off = (uint64_t)t->off + skip, end = (uint64_t)t->off + size;
    size = end - off;
    o2n_spin_lock(&g_nocpu_lock);
    for (uint32_t i = 0; i < g_nocpu_n; i++) {
        const NoCpuRange *r = &g_nocpu[i];
        if (r->pool_slot == p->slot && r->serial == h->serial && off < r->end && r->off < end) {
            g_nocpu_again++;
            o2n_spin_unlock(&g_nocpu_lock);
            return 0;
        }
    }
    if (g_nocpu_n == NOCPU_MAX) {
        nocpu_compact();
    }
    if (g_nocpu_n == NOCPU_MAX) {
        o2n_spin_unlock(&g_nocpu_lock);
        ONCE("NVN: more than %u textures with Switch 2 tiled data in live CPU-inaccessible "
             "pools; the next ones are not converted",
             NOCPU_MAX);
        if (failed) {
            *failed = true;
        }
        return 0;
    }
    g_nocpu[g_nocpu_n++] = (NoCpuRange){p->slot, h->serial, off, end};
    /* Pages the exchange leaves unchanged stay pending (not in pools that
       give memory back, whose pages are the GPU's, nor in textures shaders
       may store to or the video decoder writes: the GPU tiles those). */
    uint32_t id = 0;
    if (!(p->flags & (NVN_POOL_COMPRESSIBLE | NVN_POOL_PHYSICAL)) &&
        !(t->flags & (NVN_TEX_IMAGE | NVN_TEX_VIDEO_DECODE))) {
        id = pend_add(p->mem + off, off, size, p->slot, h->serial);
        if (!id) {
            __atomic_add_fetch(&g_pend_full, 1, __ATOMIC_RELAXED);
        }
    }
    o2n_spin_unlock(&g_nocpu_lock);
    /* Page by page: a page in a chunk of lazy memory never mapped holds
       zeros (a page reclaim gave back faults in as zeros again). Any line
       still in the CPU's cache goes to memory first and the result after,
       since the pool's memory block may make the pages uncached. */
    uint64_t done = 0, acc = 0; /* acc: pending page bits of word page / 64 */
    uint32_t page = 0, left = 0;
    bool zero = true; /* the first page reads 0: the data may not be there yet */
    for (uint64_t a = off; a < end; page++) {
        uint64_t addr = (uint64_t)(uintptr_t)(p->mem + a);
        uint64_t len = ((addr | 0xFFF) + 1) - addr;
        if (len > end - a) {
            len = end - a;
        }
        bool changed = false;
        if (page_mapped(p->mem + a)) {
            dcache_flush(p->mem + a, len);
            if (a == off) {
                const uint64_t *w = (const uint64_t *)(p->mem + a);
                for (uint64_t i = 0; i < len / 8 && zero; i++) {
                    zero = w[i] == 0;
                }
            }
            changed = raw_swap(p->mem + a, len);
            dcache_flush(p->mem + a, len);
            done += len;
        }
        if (!changed && id) {
            acc |= 1ull << (page & 63);
            left++;
        }
        a += len;
        if (acc && ((page & 63) == 63 || a >= end)) {
            /* Under the lock: the entry's words may move (pend_pack) or the
               entry may go (a GPU write, a finalize). */
            o2n_spin_lock(&g_nocpu_lock);
            int i = pend_find(id);
            if (i >= 0) {
                g_pend_bits[g_pend[i].word0 + (page >> 6)] |= acc;
            }
            o2n_spin_unlock(&g_nocpu_lock);
            acc = 0;
        }
    }
    if (id) {
        o2n_spin_lock(&g_nocpu_lock);
        int i = pend_find(id);
        if (i >= 0 && left) {
            g_pend[i].left = left;
            g_pend[i].ready = true;
            __atomic_store_n(&g_pend_n_seen, 1, __ATOMIC_RELAXED);
            __atomic_add_fetch(&g_pend_made, 1, __ATOMIC_RELAXED);
        } else if (i >= 0) {
            pend_remove((uint32_t)i);
            id = 0;
        }
        o2n_spin_unlock(&g_nocpu_lock);
    }
    /* Data a reclaim gave back under it reads zero now (the game may still
       write it later). */
    uint64_t lost = o2n_nvn_lost_zero(p->mem + off, size);
    if (lost) {
        static uint32_t told;
        if (__atomic_fetch_add(&told, 1, __ATOMIC_RELAXED) < 64) {
            O2N_ERR("NVN: a texture (format 0x%x, %dx%d, pool %u + 0x%lx, 0x%lx bytes) reads zero "
                    "over %lu KiB that a reclaim gave back from data a finalized pool left",
                    t->format, t->width, t->height, p->slot, (unsigned long)off,
                    (unsigned long)size, (unsigned long)(lost >> 10));
        }
    }
    uint64_t k = __atomic_add_fetch(&g_nocpu_tex, 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&g_nocpu_bytes, done, __ATOMIC_RELAXED);
    uint64_t z = zero ? __atomic_add_fetch(&g_nocpu_zero, 1, __ATOMIC_RELAXED)
                      : __atomic_load_n(&g_nocpu_zero, __ATOMIC_RELAXED);
    if (k <= RAW_LOG_FIRST || !(k & (k - 1))) {
        O2N_INFO("NVN: texture %lu with Switch 2 tiled data in a CPU-inaccessible pool (format "
                 "0x%x, %dx%d, pool %u + 0x%lx, 0x%lx bytes%s) converted at "
                 "%s (%lu MiB so far; %lu over storage done before, %lu whose "
                 "first page read 0)",
                 (unsigned long)k, t->format, t->width, t->height, p->slot, (unsigned long)off,
                 (unsigned long)size, zero ? ", first page 0: data not there yet?" : "",
                 g_nvn_tiled_use ? "first use or init" : "nvnTextureInitialize",
                 (unsigned long)(__atomic_load_n(&g_nocpu_bytes, __ATOMIC_RELAXED) >> 20),
                 (unsigned long)__atomic_load_n(&g_nocpu_again, __ATOMIC_RELAXED),
                 (unsigned long)z);
    }
    return id;
}

/* A texture-targeted write (CopyBufferToTexture, CopyTextureToTexture,
   WriteTexels): the GPU or the runtime tiles that data itself. */
static void pkg_tex_write(const NvnTex *t, const char *how, uint8_t writer)
{
    if (t && t->magic == NVN_TEX_MAGIC) {
        nvn_note_writer(nvn_tex_host(t->slot), writer);
    }
    raw_drop(t, true);
    nocpu_pend_tex_gone(t, true);
    if (!t || !pkg_watched(t)) {
        return;
    }
    uint32_t cnt = pkg_count();
    for (uint32_t i = 0; i < cnt; i++) {
        PkgTrack *e = pkg_entry(i);
        if (e && e->tex_slot == t->slot && !(pkg_mark(e, PKG_TEX_WRITE) & PKG_TEX_WRITE) &&
            i < PKG_LOG_FIRST) {
            O2N_INFO("NVN: watched texture %u: written by %s", t->slot, how);
        }
    }
}

/* Supervisor thread: the pending pages' line, when anything changed (always
   at the stop once there were any). */
static void pend_summary(bool final)
{
    static uint64_t last = ~0ull;
    uint64_t made = __atomic_load_n(&g_pend_made, __ATOMIC_RELAXED),
             late = __atomic_load_n(&g_pend_late, __ATOMIC_RELAXED),
             bytes = __atomic_load_n(&g_pend_late_bytes, __ATOMIC_RELAXED),
             gaveup = __atomic_load_n(&g_pend_gaveup, __ATOMIC_RELAXED),
             pages = __atomic_load_n(&g_pend_gaveup_pages, __ATOMIC_RELAXED),
             stopped = __atomic_load_n(&g_pend_stopped, __ATOMIC_RELAXED),
             full = __atomic_load_n(&g_pend_full, __ATOMIC_RELAXED);
    uint64_t sum = made + late * 3 + bytes + gaveup * 5 + stopped * 7 + full * 11;
    if ((!made && !full) || (!final && sum == last)) {
        return;
    }
    last = sum;
    uint32_t open = g_pend_n; /* no lock: raw_summary */
    O2N_INFO("NVN: Switch 2 tiled textures with pages the exchange left unchanged at "
             "nvnTextureInitialize (no data yet?): %lu; their data arrived and was converted "
             "later in %lu (%lu KiB), still unchanged after %u submits in %lu (%lu pages), "
             "stopped by a GPU write or finalize in %lu, still waiting %u%s",
             (unsigned long)made, (unsigned long)late, (unsigned long)(bytes >> 10),
             NOCPU_PEND_SWEEPS, (unsigned long)gaveup, (unsigned long)pages,
             (unsigned long)stopped, open, full ? "; the table was full for some" : "");
}

/* Supervisor thread: the line of converted textures put back in the Switch
   2's order at finalize (o2n_nvn_nocpu_pool_gone), when it changed. */
static void back_summary(bool final)
{
    static uint64_t last;
    uint64_t bytes = g_nocpu_back_bytes; /* no lock: raw_summary */
    uint32_t pools = g_nocpu_back_pools;
    if (!bytes || (!final && bytes == last)) {
        return;
    }
    last = bytes;
    O2N_INFO("NVN: Switch 2 tiled textures in CPU-inaccessible pools put back in the Switch 2 "
             "order when their pool was finalized: %lu KiB in %u pools",
             (unsigned long)(bytes >> 10), pools);
}

/* Creation traffic, not live storage. Never sample guest data or alter a layout.
   Estimate the ordinary BC/ASTC subset before the pool compressibility veto.
   A candidate still needs layout, residency, ownership and CPU data checks. */
typedef struct {
    uint64_t made, mipped, pool_compressible, sparse, candidate_512, candidate_256;
} MipTraffic;

static MipTraffic g_mip_traffic[5];

static void mip_traffic(const NvnTex *t)
{
    if (t->width <= 0 || t->height <= 0 || !t->storage_size ||
        !t->pool || t->pool->magic != NVN_POOL_MAGIC) {
        return;
    }
    uint32_t w = t->width, h = t->height, side = w > h ? w : h;
    if (side < 256) {
        return;
    }
    unsigned i = side >= 4096 ? 4 : side >= 2048 ? 3 : side >= 1024 ? 2 : side >= 512 ? 1 : 0;
    MipTraffic *b = &g_mip_traffic[i];
    uint32_t flags = t->pool->flags;
    uint64_t bytes = t->storage_size;
    __atomic_add_fetch(&b->made, bytes, __ATOMIC_RELAXED);
    if (flags & NVN_POOL_COMPRESSIBLE) {
        __atomic_add_fetch(&b->pool_compressible, bytes, __ATOMIC_RELAXED);
    }
    if (t->flags & NVN_TEX_SPARSE) {
        __atomic_add_fetch(&b->sparse, bytes, __ATOMIC_RELAXED);
    }
    if (t->levels < 2) {
        return;
    }
    __atomic_add_fetch(&b->mipped, bytes, __ATOMIC_RELAXED);
    const O2nNvnFormat *f = o2n_nvn_format(t->format);
    if (!f || f->image < DkImageFormat_RGB_BC1 ||
        f->image > DkImageFormat_RGBA_ASTC_12x12_sRGB || t->target != NVN_TARGET_2D ||
        t->samples > 1 || !t->pool->mem || t->off < 0 ||
        (flags & (NVN_POOL_VIRTUAL | NVN_POOL_PHYSICAL)) ||
        (t->flags & (NVN_TEX_LINEAR | NVN_TEX_LINEAR_RENDER_TARGET | NVN_TEX_COMPRESSIBLE |
                     NVN_TEX_DISPLAY | NVN_TEX_VIDEO_DECODE | NVN_TEX_IMAGE | NVN_TEX_SPARSE)) ||
        ((t->flags & NVN_TEX_MINIMAL_LAYOUT) && !t->has_layout)) {
        return;
    }
    if (o2n_texture_mip_cut(w, h, t->levels, 512)) {
        __atomic_add_fetch(&b->candidate_512, bytes, __ATOMIC_RELAXED);
    }
    if (o2n_texture_mip_cut(w, h, t->levels, 256)) {
        __atomic_add_fetch(&b->candidate_256, bytes, __ATOMIC_RELAXED);
    }
}

static void mip_report(bool final)
{
    static uint64_t last[5];
    for (unsigned i = 0; i < 5; i++) {
        MipTraffic *b = &g_mip_traffic[i];
        uint64_t made = __atomic_load_n(&b->made, __ATOMIC_RELAXED);
        if (!made || (!final && made == last[i])) {
            continue;
        }
        last[i] = made;
#define MIP_KIB(field) ((unsigned long)(__atomic_load_n(&b->field, __ATOMIC_RELAXED) >> 10))
        O2N_INFO("NVN: mip creation KiB side bucket %u made %lu mipped %lu pool_compressible "
                 "%lu sparse %lu candidate_512 %lu candidate_256 %lu (full bytes before pool veto)",
                 256u << i, (unsigned long)(made >> 10), MIP_KIB(mipped),
                 MIP_KIB(pool_compressible), MIP_KIB(sparse), MIP_KIB(candidate_512),
                 MIP_KIB(candidate_256));
#undef MIP_KIB
    }
}

/* With diagnostics on: what the game reads back from the GPU
   (nvnMemoryPoolInvalidateMappedRange), by the place it asks from: how
   often, and how often the range's first word was 0. A count the GPU writes
   each frame reads 0 when the game looks before the GPU has written it. */
#define READBACK_SITES 8
static struct {
    uint64_t site, calls, zero;
} g_readback[READBACK_SITES];

static void readback_note(const NvnPool *p, int64_t off, size_t n, uint64_t site)
{
    NvnPoolHost *h = g_o2n_gfx.diagnostics ? pool_host(p) : NULL;
    if (!h || !h->cpu || off < 0 || (off & 3) || n < 4 || h->size < 4 ||
        (uint64_t)off > h->size - 4) {
        return;
    }
    const bool zero = !*(const volatile uint32_t *)(const void *)(h->cpu + off);
    for (int k = 0; k < READBACK_SITES; k++) {
        uint64_t have = __atomic_load_n(&g_readback[k].site, __ATOMIC_RELAXED);
        if (!have && __atomic_compare_exchange_n(&g_readback[k].site, &have, site, false,
                                                 __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
            have = site;
        }
        if (have == site) {
            __atomic_add_fetch(&g_readback[k].calls, 1, __ATOMIC_RELAXED);
            __atomic_add_fetch(&g_readback[k].zero, zero, __ATOMIC_RELAXED);
            return;
        }
    }
}

bool o2n_nvn_readback(uint32_t k, uint64_t *site, uint64_t *calls, uint64_t *zero)
{
    if (k >= READBACK_SITES || !__atomic_load_n(&g_readback[k].site, __ATOMIC_RELAXED)) {
        return false;
    }
    *site = g_readback[k].site;
    *calls = __atomic_load_n(&g_readback[k].calls, __ATOMIC_RELAXED);
    *zero = __atomic_load_n(&g_readback[k].zero, __ATOMIC_RELAXED);
    return true;
}

/* Supervisor thread: re-checks the tracked storage and logs a summary when
   anything changed since the last one (always when final). */
void o2n_nvn_pkg_status(bool final, int (*copy)(void *dst, const void *src, size_t n))
{
    if (g_o2n_gfx.diagnostics) {
        mip_report(final);
    }
    static uint32_t last_events = ~0u;
    uint32_t ticks = __atomic_add_fetch(&g_pkg_ticks, 1, __ATOMIC_RELAXED);
    uint32_t n = pkg_count();
    /* No reads of game memory while a game thread waits for memory or has
       waited since the last check, or under O2N_RPACE_LOW free: a read that
       faults enters the exception entry, one thread at a time, behind the
       waiting thread, which waits for this thread's pass: a deadlock. The
       entries are checked again at the next status line. */
    static uint64_t waits_seen;
    O2nCommit *c = &g_o2n_commit;
    uint64_t waits = __atomic_load_n(&c->oom_waits, __ATOMIC_ACQUIRE);
    bool waited = waits != waits_seen;
    waits_seen = waits;
    u64 used = 0, total = 0;
    svcGetInfo(&used, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0);
    svcGetInfo(&total, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0);
    bool read = copy && !__atomic_load_n(&c->oom_want, __ATOMIC_ACQUIRE) &&
                (final || (!waited && total >= used + O2N_RPACE_LOW));
    for (uint32_t i = 0; read && i < n; i++) {
        if (__atomic_load_n(&c->oom_want, __ATOMIC_ACQUIRE) ||
            __atomic_load_n(&c->oom_waits, __ATOMIC_ACQUIRE) != waits) {
            break; /* a thread began to wait: the rest at the next check */
        }
        PkgTrack *e = pkg_entry(i);
        if (e && e->cpu && pkg_pool_alive(e) && pkg_mapped(e)) {
            pkg_check(e, i, final ? "at the stop" : "status check", ticks, copy);
        }
    }
    uint32_t ev = __atomic_load_n(&g_pkg_events, __ATOMIC_RELAXED);
    if (n && (final || ev != last_events)) {
        last_events = ev;
        pkg_summary(final ? "at the stop" : "status");
    }
    raw_summary(final);
    pend_summary(final);
    back_summary(final);
}

/* --- device ------------------------------------------------------------------ */

static void nvnDeviceBuilderSetDefaults(NvnDevBuilder *b)
{
    FIRST("nvnDeviceBuilderSetDefaults");
    b->flags = 0;
}

static void nvnDeviceBuilderSetFlags(NvnDevBuilder *b, int f)
{
    b->flags = (uint32_t)f;
}

/* The clock of the recorder's callback times (o2n/nvn_cmd.h). */
static uint64_t cb_clock(void)
{
    return armGetSystemTick();
}

static bool nvnDeviceInitialize(NvnDev *d, const NvnDevBuilder *b)
{
    FIRST("nvnDeviceInitialize");
    g_o2n_nvn_cb_clock = cb_clock;
    o2n_memset(d, 0, sizeof(*d));
    d->magic = NVN_DEV_MAGIC;
    d->flags = b->flags;
    d->origin = NVN_ORIGIN_LOWER_LEFT;
    d->depth = NVN_DEPTH_NEAR_IS_MINUS_W;
    g_nvn.origin = d->origin;
    g_nvn.depth = d->depth;
    O2N_INFO("NVN: device initialized (flags 0x%x); the deko3d device is made at first use",
             b->flags);
    return true;
}

static void nvnDeviceFinalize(NvnDev *d)
{
    FIRST("nvnDeviceFinalize");
    d->magic = 0;
}

static void nvnDeviceGetInteger(const NvnDev *d, int what, int *out)
{
    (void)d;
    int32_t v = 0;
    if (!o2n_nvn_device_info((uint32_t)what, &v)) {
        static uint32_t unknown[9];
        unsigned item = (unsigned)what < 256 ? (unsigned)what : 256;
        uint32_t bit = 1u << (item % 32);
        if (!(__atomic_fetch_or(&unknown[item / 32], bit, __ATOMIC_RELAXED) & bit)) {
            O2N_ERR("NVN: nvnDeviceGetInteger item 0x%x has no answer here; returning 0", what);
        }
        v = 0;
    } else {
        if (what == 0x04) {
            NOTE_ONCE("NVN: uniform buffer alignment queried, returning %d", v);
        } else if (what == 0x7c) {
            NOTE_ONCE("NVN: device item 0x7c queried, returning %d", v);
        }
        if (o2n_log_get_level() >= O2N_LOG_DEBUG) {
            static O2nQueryLog queries[256];
            uint32_t calls = (unsigned)what < 256 ? o2n_query_note(&queries[what], v) : 1;
            if (calls) {
                O2N_DEBUG("NVN: nvnDeviceGetInteger 0x%x -> %d calls=%u", what, v, calls);
            }
        }
    }
    if (out) {
        *out = v;
    }
}

static void nvnDeviceSetWindowOriginMode(NvnDev *d, int m)
{
    FIRST("nvnDeviceSetWindowOriginMode");
    d->origin = (uint32_t)m;
    if (__atomic_load_n(&g_nvn.device_up, __ATOMIC_ACQUIRE) && g_nvn.origin != (uint32_t)m) {
        ONCE("NVN: window origin mode changed to %d after the deko3d device was made; ignored",
             m);
        return;
    }
    g_nvn.origin = (uint32_t)m;
}

static void nvnDeviceSetDepthMode(NvnDev *d, int m)
{
    FIRST("nvnDeviceSetDepthMode");
    d->depth = (uint32_t)m;
    if (__atomic_load_n(&g_nvn.device_up, __ATOMIC_ACQUIRE) && g_nvn.depth != (uint32_t)m) {
        ONCE("NVN: depth mode changed to %d after the deko3d device was made; ignored", m);
        return;
    }
    g_nvn.depth = (uint32_t)m;
}

static uint64_t nvnDeviceGetTextureHandle(const NvnDev *d, int tex, int samp)
{
    (void)d;
    return (uint64_t)(uint32_t)tex | (uint64_t)(uint32_t)samp << 20;
}

static uint64_t nvnDeviceGetImageHandle(const NvnDev *d, int id)
{
    (void)d;
    return (uint64_t)(uint32_t)id;
}

static void nvnDeviceFinalizeCommandHandle(NvnDev *d, uint64_t h)
{
    (void)d;
    (void)h;
    /* Submits replay synchronously, so a handle holds nothing afterwards:
       nothing failed, so this is a note, not an error. */
    NOTE_ONCE("NVN: FinalizeCommandHandle: nothing to release (replay is synchronous)");
}

/* --- queues ------------------------------------------------------------------- */

static void nvnQueueBuilderSetDefaults(NvnQueueBuilder *b)
{
    FIRST("nvnQueueBuilderSetDefaults");
    void *dev = b->dev; /* games set the device before the defaults */
    o2n_memset(b, 0, sizeof(*b));
    b->dev = dev;
}

static void nvnQueueBuilderSetDevice(NvnQueueBuilder *b, void *d)
{
    b->dev = d;
}

static void nvnQueueBuilderSetFlags(NvnQueueBuilder *b, int f)
{
    b->flags = (uint32_t)f;
}

static void nvnQueueBuilderSetCommandMemorySize(NvnQueueBuilder *b, size_t n)
{
    b->cmd_size = n > UINT32_MAX ? UINT32_MAX : (uint32_t)n;
}

static void nvnQueueBuilderSetComputeMemorySize(NvnQueueBuilder *b, size_t n)
{
    b->comp_size = (uint32_t)n;
}

static void nvnQueueBuilderSetControlMemorySize(NvnQueueBuilder *b, size_t n)
{
    b->ctl_size = (uint32_t)n;
}

static void nvnQueueBuilderSetCommandFlushThreshold(NvnQueueBuilder *b, size_t n)
{
    b->flush = (uint32_t)n;
}

static void nvnQueueBuilderSetPrimaryQueue(NvnQueueBuilder *b, void *q)
{
    b->primary = q;
}

static bool nvnQueueInitialize(NvnQueue *q, const NvnQueueBuilder *b)
{
    FIRST("nvnQueueInitialize");
    o2n_memset(q, 0, sizeof(*q));
    ensure_device();
    uint32_t slot = take_slot(&g_nvn.queues[0].used, sizeof(NvnQueueHost), NVN_MAX_QUEUES);
    if (!slot) {
        O2N_ERR("NVN: more than %u queues", NVN_MAX_QUEUES);
        return false;
    }
    NvnCall c = {.op = NC_QUEUE_INIT, .a = {slot, b->flags, b->cmd_size}};
    if (rpc(&c) != 0) {
        g_nvn.queues[slot - 1].used = 0;
        return false;
    }
    q->magic = NVN_QUEUE_MAGIC;
    q->slot = slot;
    q->dev = b->dev;
    O2N_INFO("NVN: queue %u up (flags 0x%x, command memory 0x%x, control 0x%x, compute 0x%x)",
             slot, b->flags, b->cmd_size, b->ctl_size, b->comp_size);
    return true;
}

static bool queue_ok(const NvnQueue *q)
{
    return q && q->magic == NVN_QUEUE_MAGIC && q->slot && q->slot <= NVN_MAX_QUEUES;
}

static void nvnQueueFinalize(NvnQueue *q)
{
    FIRST("nvnQueueFinalize");
    if (!queue_ok(q)) {
        return;
    }
    NvnCall c = {.op = NC_QUEUE_FINI, .a = {q->slot}};
    rpc(&c);
    q->magic = 0;
}

static uint64_t pgate_submit_flags(void);

/* The frame trace's calls (below, "frame trace"). */
enum {
    FT_GATE,    /* a: 1 the frame is shown; b: the gate's frame number */
    FT_FENCE,   /* a: sync slot; b: bit 0 queued in a shown frame of the gate's thread,
                   bits 8.. the queue */
    FT_WAIT,    /* a: sync slot; b: bit 0 a wait gpu_sync_ahead may answer, bit 1 the
                   sync's last fence came from a shown frame, bits 8..15 its fences
                   queued and not run, bits 16.. the timeout in ms */
    FT_WAITED,  /* a: NVN_SYNC_* result; b: microseconds waited */
    FT_QWAIT,   /* a: sync slot; b: the queue */
    FT_SUBMIT,  /* a: lists, bits 24.. the queue; b: NVN_SUBMIT_* flags */
    FT_ACQUIRE, /* a: sync slot */
    FT_PRESENT,
    FT_FINISH,
    FT_STEPS,      /* a: the steps frame_steps gave; b: microseconds since the last such frame */
    FT_SV_ACQUIRE, /* service thread: a: microseconds its image acquire waited; b: the image */
    FT_SV_REPLAY,  /* service thread: a: lists; b: microseconds the replay of a submit took */
    FT_SV_CPU,     /* that replay (nvn_priv.h NVN_FT_SV_CPU): a: CPU time; b: ring waits */
    FT_SV_GPU,     /* a: hand-offs to the GPU; b: GPU blocks made (NVN_FT_NUS) */
    FT_SV_LOAD,    /* a: shader loads (NVN_FT_NUS); b: their shader pack reads */
    FT_SV_FRAME,   /* a frame's timestamps read: a: its GPU busy time; b: time since its present */
    FT_SV_FENCE,   /* service thread: a: sync slot; b: the queue it was fenced on */
    FT_SV_QWAIT,   /* service thread: a: sync slot; b: the queue that waits for it */
    FT_KINDS,
};
/* Counted between those calls, not logged one by one. */
enum { FT_REC_BEGIN, FT_REC_END, FT_FLUSH, FT_COUNTED };
static void ft_ev(uint32_t kind, uint32_t a, uint32_t b);
static void ft_count(uint32_t kind);
static void ft_gate(bool show, bool steps);

static uint64_t g_submits_since_present;

static void nvnQueueSubmitCommands(NvnQueue *q, int n, const uint64_t *h)
{
    FIRST("nvnQueueSubmitCommands");
    if (!queue_ok(q) || n <= 0 || !h) {
        return;
    }
    q->submits++;
    __atomic_add_fetch(&g_submits_since_present, 1u, __ATOMIC_RELAXED);
    /* A handle whose first control word is neither a piece nor a link at
       submit time (the replay drops it as "list broken"): its caller, the
       first 4. */
    static uint32_t bad;
    for (int i = 0; i < n && __atomic_load_n(&bad, __ATOMIC_RELAXED) < 4; i++) {
        uint64_t w = h[i] && !(h[i] & 7) ? *(const uint64_t *)(uintptr_t)h[i] : 0;
        if (w && w >> 62 != O2N_NVN_CTL_PIECE && w >> 62 != O2N_NVN_CTL_LINK &&
            __atomic_fetch_add(&bad, 1, __ATOMIC_RELAXED) < 4) {
            O2N_ERR("NVN: nvnQueueSubmitCommands(queue %u, handle %d of %d = 0x%lx): word 0x%lx is "
                    "not a command list of the runtime's; called from 0x%lx",
                    q->slot, i, n, (unsigned long)h[i], (unsigned long)w,
                    (unsigned long)(uintptr_t)__builtin_return_address(0));
        }
    }
    bool deferred = false;
    for (int i = 0; i < n && !deferred; i++) {
        deferred = o2n_nvn_cmd_has_deferred(h[i]);
    }
    uint64_t flags = pgate_submit_flags() | (deferred ? NVN_SUBMIT_DEFERRED : 0);
    NvnCall c = {.op = NC_SUBMIT, .a = {q->slot, (uint64_t)n, flags}, .p = {h}};
    ft_ev(FT_SUBMIT, (uint32_t)n, (uint32_t)c.a[2]);
    bool posted = !deferred && post(&c, h, (uint32_t)n, 0);
    if (!posted) {
        rpc(&c);
    }
    static bool submit_done;
    if (!__atomic_exchange_n(&submit_done, true, __ATOMIC_RELAXED)) {
        O2N_INFO("NVN: first nvnQueueSubmitCommands %s", posted ? "posted" : "completed");
    }
    if (__atomic_load_n(&g_o2n_gfx.nvn_window, __ATOMIC_RELAXED)) {
        static bool win_submit_done;
        if (!__atomic_exchange_n(&win_submit_done, true, __ATOMIC_RELAXED)) {
            O2N_INFO("NVN: first nvnQueueSubmitCommands after window open %s",
                     posted ? "posted" : "completed");
        }
    }
}

static void nvnQueueFlush(NvnQueue *q)
{
    (void)q; /* every submit is flushed */
}

static uint64_t g_finish_sites[O2N_NVN_FINISH_SITES];

static void nvnQueueFinish(NvnQueue *q)
{
    FIRST("nvnQueueFinish");
    if (!queue_ok(q)) {
        return;
    }
    ft_ev(FT_FINISH, 0, 0);
    uint64_t start = armGetSystemTick();
    uint64_t submits = __atomic_load_n(&g_submits_since_present, __ATOMIC_RELAXED);
    /* Fenced once, then waited for in slices: the mailbox is free for other
       threads between them. */
    for (uint64_t again = 0;; again = 1) {
        NvnCall c = {.op = NC_QUEUE_FINISH, .a = {q->slot, again}};
        if (rpc(&c) != 1) {
            break;
        }
    }
    uint64_t ns = armTicksToNs(armGetSystemTick() - start);
    uint64_t pc = (uintptr_t)__builtin_return_address(0) - 4u;
    if (o2n_nvn_finish_site(g_finish_sites, pc, ns)) {
        char caller[64];
        uint64_t tid = 0;
        svcGetThreadId(&tid, CUR_THREAD_HANDLE);
        o2n_gate_describe(pc, caller, sizeof(caller));
        O2N_INFO("NVN: nvnQueueFinish caller=%s tid=%lu queue=%u submits_since_present=%lu "
                 "wait_ms=%lu.%02lu",
                 caller, (unsigned long)tid, q->slot, (unsigned long)submits,
                 (unsigned long)(ns / 1000000u), (unsigned long)(ns / 10000u % 100u));
    }
}

static uint32_t pgate_frame(void);

static uint32_t sync_slot(const NvnSync *s)
{
    return s && s->magic == NVN_SYNC_MAGIC && s->slot <= NVN_MAX_SYNCS ? s->slot : 0;
}

/* A fence of sync slot (queued or in a command buffer) replaces a window
   texture's condition (state 3, gpu_present_wait = game): a wait on the sync then
   waits for the fence, in its turn, as for a sync never fenced. */
static void sync_fenced(uint32_t slot)
{
    uint32_t three = 3;
    if (slot) {
        __atomic_compare_exchange_n(&g_nvn.syncs[slot - 1].state, &three, 0u, false,
                                    __ATOMIC_ACQ_REL, __ATOMIC_RELAXED);
    }
}

static void nvnQueueFenceSync(NvnQueue *q, NvnSync *s, int cond, int flags)
{
    (void)cond;
    (void)flags;
    if (!queue_ok(q) || !sync_slot(s)) {
        return;
    }
    sync_fenced(s->slot);
    if (s->slot == __atomic_load_n(&g_feed_slot, __ATOMIC_RELAXED)) {
        /* The frame hand-off (NvnFeedStat): the thread that fences it. */
        uint64_t me = tls_self();
        if (__atomic_exchange_n(&g_o2n_feed_tls, me, __ATOMIC_RELAXED) != me) {
            uint64_t tid = 0;
            svcGetThreadId(&tid, CUR_THREAD_HANDLE);
            __atomic_store_n(&g_nvn_feed.feed_tid, tid, __ATOMIC_RELAXED);
        }
        uint64_t ret = __atomic_exchange_n(&g_feed_ret, 0, __ATOMIC_ACQ_REL);
        if (ret) {
            uint64_t gap = armGetSystemTick() - ret;
            uint64_t ms = armTicksToNs(gap) / 1000000u;
            __atomic_add_fetch(&g_nvn_feed.fences, 1, __ATOMIC_RELAXED);
            __atomic_add_fetch(&g_nvn_feed.gap_ticks, gap, __ATOMIC_RELAXED);
            uint32_t bin = ms < 1 ? 0 : ms < 3 ? 1 : ms < 6 ? 2 : ms < 10 ? 3 : ms < 20 ? 4 : 5;
            __atomic_add_fetch(&g_nvn_feed.bins[bin], 1, __ATOMIC_RELAXED);
        }
    }
    /* gpu_sync_ahead: whether a shown frame of the present gate queues it
       (nvn_dk.c sync_poll). */
    __atomic_store_n(&g_nvn.syncs[s->slot - 1].ahead, pgate_frame() == 1 ? 1u : 0u,
                     __ATOMIC_RELEASE);
    ft_ev(FT_FENCE, (uint32_t)s->slot, (pgate_frame() == 1) | (uint32_t)q->slot << 8);
    NvnCall c = {.op = NC_QUEUE_FENCE, .a = {q->slot, s->slot}};
    if (!post(&c, NULL, 0, 1)) {
        rpc(&c);
    }
}

static bool nvnQueueWaitSync(NvnQueue *q, const NvnSync *s)
{
    if (!queue_ok(q) || !sync_slot(s)) {
        return false;
    }
    ft_ev(FT_QWAIT, (uint32_t)s->slot, (uint32_t)q->slot);
    NvnCall c = {.op = NC_QUEUE_WAIT, .a = {q->slot, s->slot}};
    if (!post(&c, NULL, 0, 2)) {
        rpc(&c);
    }
    return true;
}

/* --- syncs ---------------------------------------------------------------------- */

static bool nvnSyncInitialize(NvnSync *s, void *d)
{
    (void)d;
    FIRST("nvnSyncInitialize");
    uint32_t slot = take_slot(&g_nvn.syncs[0].used, sizeof(NvnSyncHost), NVN_MAX_SYNCS);
    if (!slot) {
        ONCE("NVN: more than %u syncs", NVN_MAX_SYNCS);
        return false;
    }
    NvnSyncHost *h = &g_nvn.syncs[slot - 1];
    h->state = 0;
    h->present_at = 0;
    o2n_memset(&h->fence, 0, sizeof(h->fence));
    __atomic_store_n(&h->wsem, NULL, __ATOMIC_RELAXED);
    __atomic_store_n(&h->psem, NULL, __ATOMIC_RELAXED); /* none from the slot's last user */
    __atomic_store_n(&h->cmd_fenced, 0u, __ATOMIC_RELEASE);
    h->completed = false;
    __atomic_add_fetch(&h->lifetime, 1, __ATOMIC_RELEASE);
    s->magic = NVN_SYNC_MAGIC;
    s->slot = slot;
    s->reserved = 0;
    return true;
}

static void nvnSyncFinalize(NvnSync *s)
{
    uint32_t slot = sync_slot(s);
    if (slot) {
        /* The slot may go to another sync. */
        uint32_t want = slot;
        __atomic_compare_exchange_n(&g_nvn_fa_slot, &want, 0u, false, __ATOMIC_RELAXED,
                                    __ATOMIC_RELAXED);
        want = slot;
        __atomic_compare_exchange_n(&g_feed_slot, &want, 0u, false, __ATOMIC_RELAXED,
                                    __ATOMIC_RELAXED);
    }
    /* Queued fences and waits may still name the slot: it is freed in its
       turn, so a sync made meanwhile gets another. */
    NvnCall c = {.op = NC_SYNC_FINI, .a = {slot}};
    if (slot && !post(&c, NULL, 0, 4)) {
        __atomic_store_n(&g_nvn.syncs[slot - 1].used, 0, __ATOMIC_RELEASE);
    }
    s->magic = 0;
}

/* A frame bench runs (g_nvn_sync_hold): no sync wait ends now, unless the
   graphics service has given up. */
static bool sync_held(void)
{
    return __atomic_load_n(&g_nvn_sync_hold, __ATOMIC_SEQ_CST) && !o2n_gfx_stuck();
}

/* A moment of that, which does not count as time waited since *t0. */
static void sync_held_sleep(uint64_t *t0)
{
    const uint64_t from = armGetSystemTick();
    svcSleepThread(1000000);
    *t0 += armGetSystemTick() - from;
}

/* A sync wait spins this long, then looks at the fence every SYNC_LOOK_NS. */
#define SYNC_SPIN_NS 20000ull
#define SYNC_LOOK_NS 100000ull

/* The fence of present n in slots (NvnFrameFence): 1 passed (or none to wait
   for), 0 not yet (*at: when it was published), -1 not published yet, or
   another present's by now. */
static int frame_fence_passed(const NvnFrameFence *slots, uint32_t n, uint64_t *at)
{
    const NvnFrameFence *s = &slots[n % NVN_FW_SLOTS];
    for (int t = 0; t < 8; t++) {
        uint32_t q = __atomic_load_n(&s->seq, __ATOMIC_ACQUIRE);
        if (q & 1u) {
            continue;
        }
        uint32_t p = __atomic_load_n(&s->present, __ATOMIC_RELAXED);
        volatile uint32_t *sem = __atomic_load_n(&s->sem, __ATOMIC_RELAXED);
        uint32_t val = __atomic_load_n(&s->val, __ATOMIC_RELAXED);
        uint64_t when = __atomic_load_n(&s->at, __ATOMIC_RELAXED);
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (__atomic_load_n(&s->seq, __ATOMIC_RELAXED) != q) {
            continue;
        }
        if (p != n) {
            return -1;
        }
        *at = when;
        return !sem || (int32_t)(*sem - val) >= 0 ? 1 : 0;
    }
    return -1;
}

/* A display that has not let go of an image in this long since its present
   ran is not waited for any longer (counted). */
#define RELEASE_LIMIT_NS (1000ull * 1000000ull)

/* gpu_present_wait = display: whether present n, which has run, still waits
   for the display to let go of its swapchain image (g_nvn_rel). */
static bool release_waits(uint32_t n)
{
    uint64_t at = 0;
    if (!__atomic_load_n(&g_nvn_present_display, __ATOMIC_RELAXED) ||
        frame_fence_passed(g_nvn_rel, n, &at) != 0) {
        return false;
    }
    if (armTicksToNs(armGetSystemTick() - at) < RELEASE_LIMIT_NS) {
        return true;
    }
    static uint32_t lost; /* the present given up last */
    if (__atomic_exchange_n(&lost, n, __ATOMIC_RELAXED) != n) {
        __atomic_add_fetch(&g_nvn_release_lost, 1, __ATOMIC_RELAXED);
    }
    return false;
}

/* nvnSyncWait on a window texture's sync (state 3, gpu_present_wait = game
   or display): it is signalled once present present_at has run; with
   display, once the display has let go of that present's swapchain image too
   (g_nvn_rel, published before the present counts as run; none for a
   present that left it out). The game thread waits here, as the console's
   driver waits for the display, without a service call (the mailbox stays
   free for other threads). The wait counts as one for the display. -1: the
   sync was fenced meanwhile; the usual wait applies. */
static int present_sync_wait(NvnSyncHost *h, uint64_t timeout)
{
    NvnPost *p = &g_nvn_post;
    uint32_t at = __atomic_load_n(&h->present_at, __ATOMIC_RELAXED);
    uint64_t t0 = armGetSystemTick(), slept = 0;
    uint64_t ran = 0; /* when the present was seen to have run, its image not free yet */
    int32_t boosted = -1;
    int r;
    for (;;) {
        uint32_t run = __atomic_load_n(&p->presents_run, __ATOMIC_ACQUIRE);
        bool done = (int32_t)(run - at) >= 0;
        if (done && release_waits(at)) {
            if (!ran) {
                ran = armGetSystemTick();
            }
            done = false;
        }
        if (done) {
            /* Signalled from now on, unless a fence of the sync came meanwhile. */
            uint32_t three = 3;
            __atomic_compare_exchange_n(&h->state, &three, 2u, false, __ATOMIC_ACQ_REL,
                                        __ATOMIC_RELAXED);
            r = slept ? NVN_SYNC_CONDITION_SATISFIED : NVN_SYNC_ALREADY_SIGNALED;
            break;
        }
        if (__atomic_load_n(&h->state, __ATOMIC_ACQUIRE) != 3) {
            r = -1;
            break;
        }
        if (o2n_gfx_stuck()) {
            r = NVN_SYNC_FAILED;
            break;
        }
        if (timeout && sync_held()) {
            slept++;
            sync_held_sleep(&t0);
            continue;
        }
        uint64_t waited = armTicksToNs(armGetSystemTick() - t0);
        if (waited >= timeout) {
            r = NVN_SYNC_TIMEOUT_EXPIRED;
            break;
        }
        uint64_t left = timeout - waited;
        slept++;
        if (ran) {
            if (boosted < 0) {
                boosted = o2n_gfx_boost();
            }
            svcSleepThread((s64)(left < SYNC_LOOK_NS ? left : SYNC_LOOK_NS));
            continue;
        }
        o2n_gfx_kick();
        svcWaitForAddress(&p->presents_run, ArbitrationType_WaitIfEqual, (s32)run,
                          (s64)(left < 100000000ull ? left : 100000000ull));
    }
    o2n_gfx_unboost(boosted);
    if (ran) {
        __atomic_add_fetch(&g_nvn_release_waits, 1, __ATOMIC_RELAXED);
        __atomic_add_fetch(&g_nvn_release_ticks, armGetSystemTick() - ran, __ATOMIC_RELAXED);
    }
    if (slept) {
        uint64_t dt = armGetSystemTick() - t0;
        __atomic_fetch_add(&g_nvn_wait_ticks[0], dt, __ATOMIC_RELAXED);
        __atomic_fetch_add(&g_nvn_acquire_wait_ticks, dt, __ATOMIC_RELAXED);
        __atomic_fetch_add(&g_nvn_acquire_waits, 1, __ATOMIC_RELAXED);
    }
    return r;
}

/* The GPU semaphore of the fence the service thread signalled last for
   sync h (NvnSyncHost.wsem), read whole; false: none. */
static bool sync_sem(NvnSyncHost *h, volatile uint32_t **sem, uint32_t *val)
{
    for (int i = 0; i < 8; i++) {
        uint32_t s1 = __atomic_load_n(&h->wseq, __ATOMIC_ACQUIRE);
        if (s1 & 1u) {
            continue;
        }
        volatile uint32_t *p = __atomic_load_n(&h->wsem, __ATOMIC_RELAXED);
        uint32_t v = __atomic_load_n(&h->wval, __ATOMIC_RELAXED);
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (__atomic_load_n(&h->wseq, __ATOMIC_RELAXED) == s1) {
            *sem = p;
            *val = v;
            return p != NULL;
        }
    }
    return false;
}

/* The pair of sync h's fence before its last one (NvnSyncHost psem);
   false: none, from another queue (pq), or its last fence is not the last
   one published on its queue (wpub). */
static bool sync_prev_sem(NvnSyncHost *h, volatile uint32_t **sem, uint32_t *val, bool *later)
{
    *later = false;
    for (int i = 0; i < 8; i++) {
        uint32_t s1 = __atomic_load_n(&h->wseq, __ATOMIC_ACQUIRE);
        if (s1 & 1u) {
            continue;
        }
        volatile uint32_t *p = __atomic_load_n(&h->psem, __ATOMIC_RELAXED);
        uint32_t v = __atomic_load_n(&h->pval, __ATOMIC_RELAXED);
        uint32_t pub = __atomic_load_n(&h->wpub, __ATOMIC_RELAXED);
        uint32_t wq = __atomic_load_n(&h->wq, __ATOMIC_RELAXED);
        uint32_t pq = __atomic_load_n(&h->pq, __ATOMIC_RELAXED);
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (__atomic_load_n(&h->wseq, __ATOMIC_RELAXED) == s1) {
            *sem = p;
            *val = v;
            bool last = wq < NVN_MAX_QUEUES && pq == wq &&
                        pub == __atomic_load_n(&g_nvn_sync_pub[wq], __ATOMIC_ACQUIRE);
            *later = p != NULL && !last;
            return p != NULL && last;
        }
    }
    return false;
}

/* nvnSyncWait on a sync fenced on a queue: the game thread waits itself, as
   the console's driver waits in the calling thread, without a service
   call. A fence of the sync still queued (posted, not run) is waited for
   first (the service thread wakes the thread when it has run it); then the
   fence's GPU semaphore (NvnSyncHost.wsem) is looked at, after a short spin
   every SYNC_LOOK_NS, one priority step up (o2n_gfx_boost). A wait on the
   service thread would hold the mailbox, and the replay of later work and
   every other thread's service call would wait with it. Once the sync has
   passed, the service thread converts the GPU timestamps before the game
   reads them, as for NC_SYNC_POLL (o2n_nvn_ts_serve). *waited: the thread
   waited. -1: a sync this does not cover (a fence in a command buffer,
   none yet, a window texture's): the service call applies. */
static int sync_wait_here(NvnSyncHost *h, uint64_t timeout, bool *waited)
{
    uint64_t t0 = armGetSystemTick();
    int32_t boosted = -1;
    int r;
    /* gpu_frame_ahead: the frame sync's wait, on the thread that waits for
       window textures, is answered once the service thread has run its
       fence (the frame's work is with the GPU) and the GPU has passed the
       fence before it (the frame before): the game builds its next frame
       while the GPU draws this one, never more than one frame ahead. */
    const uint32_t me_slot = (uint32_t)(h - g_nvn.syncs) + 1u;
    const bool fa = __atomic_load_n(&g_nvn_fa_on, __ATOMIC_RELAXED) &&
                    me_slot == __atomic_load_n(&g_nvn_fa_slot, __ATOMIC_RELAXED) &&
                    tls_self() == __atomic_load_n(&g_nvn_feed.win_tls, __ATOMIC_RELAXED);
    bool early = false, prev_waited = false;
    volatile uint32_t *early_sem = NULL;
    uint32_t early_val = 0;
    for (;;) {
        if (sync_held()) {
            if (!timeout) {
                r = NVN_SYNC_TIMEOUT_EXPIRED;
                break;
            }
            *waited = true;
            sync_held_sleep(&t0);
            continue;
        }
        if (__atomic_load_n(&h->cmd_fenced, __ATOMIC_ACQUIRE)) {
            r = -1;
            break;
        }
        uint32_t done = __atomic_load_n(&h->done, __ATOMIC_ACQUIRE);
        bool queued = (int32_t)(__atomic_load_n(&h->posted, __ATOMIC_ACQUIRE) - done) > 0;
        if (!queued) {
            volatile uint32_t *sem = NULL;
            uint32_t val = 0;
            if (__atomic_load_n(&h->state, __ATOMIC_ACQUIRE) != 1 || !sync_sem(h, &sem, &val)) {
                r = -1;
                break;
            }
            if ((int32_t)(*sem - val) >= 0) {
                /* Passed: the hold once more, as the service thread sets it
                   and then looks whether the fence has passed (fb_run). */
                __atomic_thread_fence(__ATOMIC_ACQUIRE);
                if (sync_held()) {
                    continue;
                }
                r = *waited ? NVN_SYNC_CONDITION_SATISFIED : NVN_SYNC_ALREADY_SIGNALED;
                break;
            }
            if (fa) {
                volatile uint32_t *ps = NULL;
                uint32_t pv = 0;
                bool later = false;
                if (sync_prev_sem(h, &ps, &pv, &later) && (int32_t)(*ps - pv) >= 0) {
                    early = true;
                    early_sem = sem;
                    early_val = val;
                    r = *waited ? NVN_SYNC_CONDITION_SATISFIED : NVN_SYNC_ALREADY_SIGNALED;
                    break;
                } else if (ps && !prev_waited) {
                    prev_waited = true;
                    __atomic_add_fetch(later ? &g_nvn_fa_later : &g_nvn_fa_prev_waits, 1,
                                       __ATOMIC_RELAXED);
                }
            }
        }
        if (o2n_gfx_stuck()) {
            r = NVN_SYNC_FAILED;
            break;
        }
        uint64_t spent = armTicksToNs(armGetSystemTick() - t0);
        if (spent >= timeout) {
            r = NVN_SYNC_TIMEOUT_EXPIRED;
            break;
        }
        uint64_t left = timeout - spent;
        *waited = true;
        if (!queued && spent < SYNC_SPIN_NS) {
            __asm__ volatile("yield");
            continue;
        }
        if (boosted < 0) {
            boosted = o2n_gfx_boost();
        }
        if (queued) {
            o2n_gfx_kick();
            svcWaitForAddress(&h->done, ArbitrationType_WaitIfEqual, (s32)done,
                              (s64)(left < 100000000ull ? left : 100000000ull));
        } else {
            svcSleepThread((s64)(left < SYNC_LOOK_NS ? left : SYNC_LOOK_NS));
        }
    }
    o2n_gfx_unboost(boosted);
    if (*waited) {
        __atomic_fetch_add(&g_nvn_wait_ticks[0], armGetSystemTick() - t0, __ATOMIC_RELAXED);
    }
    if (early) {
        /* Service calls that could touch that work wait for it first
           (nvn_dk.c frame_ahead_settle); the game's reports of the frame
           (timestamps) come one frame later. */
        uint32_t q = __atomic_load_n(&g_nvn_fa_seq, __ATOMIC_RELAXED);
        __atomic_store_n(&g_nvn_fa_seq, q + 1u, __ATOMIC_RELAXED);
        __atomic_thread_fence(__ATOMIC_RELEASE);
        __atomic_store_n(&g_nvn_fa_sem, early_sem, __ATOMIC_RELAXED);
        __atomic_store_n(&g_nvn_fa_val, early_val, __ATOMIC_RELAXED);
        __atomic_store_n(&g_nvn_fa_seq, q + 2u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_nvn_fa_pending, me_slot, __ATOMIC_RELEASE);
        __atomic_add_fetch(&g_nvn_fa_answers, 1, __ATOMIC_RELAXED);
        o2n_gfx_kick();
        return r;
    }
    if ((r == NVN_SYNC_ALREADY_SIGNALED || r == NVN_SYNC_CONDITION_SATISFIED) &&
        o2n_nvn_ts_mode() == O2N_TS_NS) {
        uint32_t want = __atomic_add_fetch(&g_nvn_ts_want, 1u, __ATOMIC_ACQ_REL);
        o2n_gfx_kick();
        for (;;) {
            uint32_t d = __atomic_load_n(&g_nvn_ts_done, __ATOMIC_ACQUIRE);
            if ((int32_t)(d - want) >= 0 || o2n_gfx_stuck()) {
                break;
            }
            svcWaitForAddress(&g_nvn_ts_done, ArbitrationType_WaitIfEqual, (s32)d, 100000000ll);
        }
    }
    return r;
}

static int sync_wait(const NvnSync *s, uint64_t timeout)
{
    uint32_t slot = sync_slot(s);
    if (!slot) {
        return NVN_SYNC_FAILED;
    }
    /* Only the service touches DkFence. It publishes actual completion
       after converting reports, never for a speculative sync-ahead answer. */
    const NvnSyncHost *h = &g_nvn.syncs[slot - 1];
    bool current = nvn_sync_current(h);
    uint32_t state = __atomic_load_n(&h->state, __ATOMIC_ACQUIRE);
    if (state != 3 && o2n_nvn_sync_ready(state, __atomic_load_n(&h->completed, __ATOMIC_ACQUIRE), current)) {
        return NVN_SYNC_ALREADY_SIGNALED;
    }
    if (__atomic_load_n(&g_nvn.syncs[slot - 1].state, __ATOMIC_ACQUIRE) == 3) {
        int pr = present_sync_wait(&g_nvn.syncs[slot - 1], timeout);
        if (pr >= 0) {
            return pr;
        }
    }
    uint64_t t0 = armGetSystemTick();
    bool waited = false;
    /* gpu_sync_ahead: the present gate's thread in a frame that is not shown
       (nvn_dk.c sync_poll), waiting for a fence a shown frame queued; the
       service call decides whether the GPU must have passed it. */
    uint64_t ahead = pgate_frame() == 2;
    int hr = -1;
    if (!ahead || !__atomic_load_n(&g_nvn.syncs[slot - 1].ahead, __ATOMIC_ACQUIRE)) {
        hr = sync_wait_here(&g_nvn.syncs[slot - 1], timeout, &waited);
    }
    if (hr >= 0) {
        return hr;
    }
    if (waited) {
        /* The sync changed while this thread waited for it: the rest of the
           time goes to the service call. */
        uint64_t w = armTicksToNs(armGetSystemTick() - t0);
        timeout = w < timeout ? timeout - w : 0;
        t0 = armGetSystemTick();
    }
    /* Slices of a few ms: the mailbox is free for other threads between
       them, and the thread that would signal this sync may need it. The
       time waited is measured: with queued work the service thread can
       answer a slice early (o2n_nvn_serve_early). */
    bool first = true;
    for (;;) {
        while (timeout && sync_held()) {
            sync_held_sleep(&t0);
        }
        uint64_t spent = first ? 0 : armTicksToNs(armGetSystemTick() - t0);
        if (!first && spent >= timeout) {
            return NVN_SYNC_TIMEOUT_EXPIRED;
        }
        uint64_t slice = timeout - spent < NVN_WAIT_SLICE_NS ? timeout - spent : NVN_WAIT_SLICE_NS;
        NvnCall c = {.op = NC_SYNC_POLL, .a = {slot, first ? 0 : slice, ahead}};
        uint32_t r = rpc(&c);
        if (r == NVN_SYNC_ALREADY_SIGNALED) {
            return first && !waited ? NVN_SYNC_ALREADY_SIGNALED : NVN_SYNC_CONDITION_SATISFIED;
        }
        if (r != NVN_SYNC_TIMEOUT_EXPIRED) {
            return NVN_SYNC_FAILED;
        }
        if (first && !timeout) {
            return NVN_SYNC_TIMEOUT_EXPIRED;
        }
        first = false;
    }
}

static int nvnSyncWait(const NvnSync *s, uint64_t timeout)
{
    uint32_t slot = sync_slot(s);
    if (slot) {
        const NvnSyncHost *h = &g_nvn.syncs[slot - 1];
        uint32_t queued = __atomic_load_n(&h->posted, __ATOMIC_ACQUIRE) -
                          __atomic_load_n(&h->done, __ATOMIC_ACQUIRE);
        uint64_t ms = timeout / 1000000u;
        ft_ev(FT_WAIT, slot,
              (pgate_frame() == 2 ? 1u : 0u) |
                  (__atomic_load_n(&h->ahead, __ATOMIC_ACQUIRE) ? 2u : 0u) |
                  (queued > 0xffu ? 0xffu : queued) << 8 |
                  (uint32_t)(ms > 0xffffu ? 0xffffu : ms) << 16);
    }
    /* The state before the wait: a window texture's sync (2 or 3) turns
       from 3 to 2 once its present has run. */
    uint32_t st0 = slot ? __atomic_load_n(&g_nvn.syncs[slot - 1].state, __ATOMIC_ACQUIRE) : 0;
    uint64_t t0 = armGetSystemTick();
    int r = sync_wait(s, timeout);
    uint64_t t1 = armGetSystemTick();
    uint64_t us = armTicksToNs(t1 - t0) / 1000u;
    /* Not a poll or a wait that ran out: the frame figures (g_fr). */
    const bool over = r == NVN_SYNC_ALREADY_SIGNALED || r == NVN_SYNC_CONDITION_SATISFIED;
    if (st0 >= 2) {
        /* The frame hand-off (NvnFeedStat): a wait for a window texture. */
        uint64_t me = tls_self();
        if (__atomic_exchange_n(&g_nvn_feed.win_tls, me, __ATOMIC_RELAXED) != me) {
            uint64_t tid = 0;
            svcGetThreadId(&tid, CUR_THREAD_HANDLE);
            __atomic_store_n(&g_nvn_feed.win_tid, tid, __ATOMIC_RELAXED);
        }
        uint64_t ms = armTicksToNs(t1 - t0) / 1000000u;
        uint32_t bin = ms < 1 ? 0 : ms < 3 ? 1 : ms < 6 ? 2 : ms < 10 ? 3 : ms < 20 ? 4 : 5;
        __atomic_add_fetch(&g_nvn_feed.win_bins[bin], 1, __ATOMIC_RELAXED);
        __atomic_add_fetch(&g_nvn_feed.win_ticks, t1 - t0, __ATOMIC_RELAXED);
        if (over && !g_fr.window) {
            frame_time_window(t0);
        }
    } else if (st0 == 1) {
        if (over && g_fr.window &&
            tls_self() == __atomic_load_n(&g_nvn_feed.win_tls, __ATOMIC_RELAXED)) {
            frame_time_fence(t1);
        }
        /* The frame hand-off (NvnFeedStat): a wait for a fence. */
        __atomic_add_fetch(&g_sw_ticks[slot - 1], t1 - t0, __ATOMIC_RELAXED);
        if (slot == __atomic_load_n(&g_feed_slot, __ATOMIC_RELAXED)) {
            uint64_t me = tls_self();
            if (__atomic_exchange_n(&g_nvn_feed.wait_tls, me, __ATOMIC_RELAXED) != me) {
                uint64_t tid = 0;
                svcGetThreadId(&tid, CUR_THREAD_HANDLE);
                __atomic_store_n(&g_nvn_feed.wait_tid, tid, __ATOMIC_RELAXED);
            }
            __atomic_store_n(&g_feed_ret, t1, __ATOMIC_RELEASE);
            __atomic_add_fetch(&g_nvn_feed.waits, 1, __ATOMIC_RELAXED);
            __atomic_add_fetch(&g_nvn_feed.wait_ticks, t1 - t0, __ATOMIC_RELAXED);
        }
    }
    ft_ev(FT_WAITED, (uint32_t)r, us > 0xffffffffu ? 0xffffffffu : (uint32_t)us);
    return r;
}

/* --- memory pools and buffers ----------------------------------------------------- */

static void nvnMemoryPoolBuilderSetDefaults(NvnPoolBuilder *b)
{
    FIRST("nvnMemoryPoolBuilderSetDefaults");
    void *dev = b->dev; /* games set the device before the defaults */
    o2n_memset(b, 0, sizeof(*b));
    b->dev = dev;
    /* The driver's default (Switch 1 and Switch 2 drivers alike) */
    b->flags = NVN_POOL_CPU_NO_ACCESS | NVN_POOL_GPU_CACHED;
}

static void nvnMemoryPoolBuilderSetDevice(NvnPoolBuilder *b, void *d)
{
    b->dev = d;
}

static void nvnMemoryPoolBuilderSetFlags(NvnPoolBuilder *b, int f)
{
    b->flags = (uint32_t)f;
}

static void nvnMemoryPoolBuilderSetStorage(NvnPoolBuilder *b, void *m, size_t n)
{
    b->mem = m;
    b->size = n;
}

/* The game just made pool h, or finalizes it: a watched pool under the same
   memory is mixed (nvn_priv.h NvnWatched). The fence pairs with the one in
   nvn_dk.c pool_watch: either this sees the entry, or the replay's walk
   after it sees h. */
static void pool_over(const NvnPoolHost *h)
{
    const uint64_t lo = (uint64_t)(uintptr_t)h->cpu, hi = lo + h->size;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    for (uint32_t i = 0; i < NVN_WATCHED && lo; i++) {
        const NvnWatched *w = &g_nvn.watched[i];
        const uint32_t slot = __atomic_load_n(&w->slot, __ATOMIC_ACQUIRE);
        NvnPoolHost *p = slot ? &g_nvn.pools[slot - 1] : NULL;
        if (p && p != h && p->serial == w->serial && w->lo < hi && w->hi > lo) {
            nvn_pool_mixed(p);
        }
    }
}

O2nPremapPins g_nvn_pins;

static uint32_t invalidate_premaps(uint64_t addr, uint64_t size)
{
    if (size && size <= UINT64_MAX - addr && o2n_nvn_pinned(&g_nvn_pins, addr, size)) {
        NvnCall c = {.op = NC_POOL_BLOCK, .a = {0, NVN_POOL_BLOCK_INVALIDATE, addr, size}};
        return rpc(&c);
    }
    return 0;
}

uint32_t o2n_nvn_unmap_begin(uint64_t addr, uint64_t size)
{
    __atomic_add_fetch(&g_nvn_pins.unmapping, 1, __ATOMIC_SEQ_CST);
    return invalidate_premaps(addr, size);
}

void o2n_nvn_unmap_end(void)
{
    __atomic_sub_fetch(&g_nvn_pins.unmapping, 1, __ATOMIC_SEQ_CST);
}

static void pool_restore_wait(uint32_t rc, uint64_t shortfall)
{
    /* Only a reserve failure has a shortfall. Card, pause and thread waits
       already posted their own reason before releasing the owner. */
    if (rc == O2N_COMMIT_RC_LIMIT && shortfall) {
        o2n_pool_reclaim_request(shortfall);
    }
    svcSleepThread(O2N_COMMIT_OOM_WAIT_NS);
}

static bool pool_initialize(NvnPool *p, const NvnPoolBuilder *b)
{
    if (!p || !b) {
        return false;
    }
    const O2nPhysLife *life = g_o2n_gb.life;
    uint32_t epoch = life ? __atomic_load_n(&life->serial, __ATOMIC_ACQUIRE) : 0;
    if (!(b->flags & NVN_POOL_VIRTUAL)) {
        uint32_t retries;
        o2n_gpu_forecast(b->size);
        uint64_t addr = (uintptr_t)b->mem;
        O2nPoolStats stats = {0};
        uint32_t limit = o2n_commit_tries(&g_o2n_commit, tls_self());
        uint32_t rc = o2n_zram_prepare_pool(addr, b->size, limit, pool_restore_wait, &retries, &stats);
        if (rc || retries) {
            /* Owner or card waits may have failed before sampling memory. */
            if (rc && stats.cause != O2N_POOL_RESERVE) {
                u64 used, total;
                if (!svcGetInfo(&used, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0) &&
                    !svcGetInfo(&total, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0)) {
                    stats.free_bytes = total > used ? total - used : 0;
                }
            }
            if (rc && g_o2n_gfx.diagnostics) {
                uint64_t tid = 0;
                o2n_gate_own_priority(&tid);
                O2N_INFO("diag pool tid=%lu frame=%u addr=%lx bytes=%lu rc=%x", (unsigned long)tid,
                         __atomic_load_n(&g_o2n_gfx.game_frames, __ATOMIC_RELAXED),
                         (unsigned long)addr, (unsigned long)b->size, rc);
            }
            O2N_INFO("NVN: pool restore at 0x%lx size 0x%lx flags 0x%x: %u retries, rc 0x%x "
                     "need_kib=%lu free_kib=%lu owner=%u info=%u reserve=%u card=%u "
                     "pause=%u threads=%u restore=%u",
                     (unsigned long)addr, (unsigned long)b->size, b->flags, retries, rc,
                     (unsigned long)(stats.need_bytes >> 10), (unsigned long)(stats.free_bytes >> 10),
                     stats.failures[O2N_POOL_OWNER], stats.failures[O2N_POOL_INFO],
                     stats.failures[O2N_POOL_RESERVE], stats.failures[O2N_POOL_CARD],
                     stats.failures[O2N_POOL_PAUSE], stats.failures[O2N_POOL_THREADS],
                     stats.failures[O2N_POOL_RESTORE]);
        }
        if (rc) {
            return false;
        }
        rc = invalidate_premaps(addr, b->size);
        if (rc) {
            O2N_ERR("NVN: pool premap invalidation at 0x%lx size 0x%lx failed: 0x%x",
                    (unsigned long)addr, (unsigned long)b->size, rc);
            return false;
        }
    }
    o2n_memset(p, 0, sizeof(*p));
    uint32_t slot = take_slot(&g_nvn.pools[0].used, sizeof(NvnPoolHost), NVN_MAX_POOLS);
    if (!slot) {
        O2N_ERR("NVN: more than %u memory pools", NVN_MAX_POOLS);
        return false;
    }
    for (uint32_t top = __atomic_load_n(&g_nvn.pools_top, __ATOMIC_RELAXED);
         slot > top && !__atomic_compare_exchange_n(&g_nvn.pools_top, &top, slot, true,
                                                    __ATOMIC_RELEASE, __ATOMIC_RELAXED);) {
    }
    NvnPoolHost *h = &g_nvn.pools[slot - 1];
    h->flags = b->flags;
    h->cpu = b->mem;
    h->size = b->size;
    h->phys_epoch = epoch;
    h->cold = NULL;
    h->cold_gpu = 0;
    h->cold_hot = h->cold_readers = h->cold_pending = 0;
    bool giveback = o2n_nvn_shader_drop_allowed(g_shader_code_giveback, b->flags, b->size);
    __atomic_store_n(&h->shader_giveback, giveback, __ATOMIC_RELEASE);
    if (!giveback && g_shader_code_giveback && (b->flags & NVN_POOL_SHADER_CODE)) {
        shader_pool_skip(h);
    }
    h->mb = 0;
    h->gpu = 0;
    h->warned = false;
    h->cmdmem = false;
    h->mixed = false;
    h->vp = NULL;
    h->alias = 0;
    h->alias_off = 0;
    h->gb_bytes = 0;
    h->cut_lo = h->cut_hi = 0;
    h->vpend = 0;
    h->vraw = 0;
    /* A real GPU span can be reused by a different pool slot. */
    static uint32_t pool_generation;
    do {
        h->serial = __atomic_add_fetch(&pool_generation, 1, __ATOMIC_RELAXED);
    } while (!h->serial);
    h->lr = (uint64_t)(uintptr_t)__builtin_return_address(0);
    h->vwin[0] = h->vwin[1] = h->vbig = 0;
    __atomic_store_n(&h->retry_block_at, 0, __ATOMIC_RELAXED);
    h->block_failure = NULL;
    __atomic_store_n(&h->state, 0, __ATOMIC_RELEASE);
    p->magic = NVN_POOL_MAGIC;
    p->flags = b->flags;
    p->mem = b->mem;
    p->size = b->size;
    p->slot = slot;
    o2n_spin_lock(&g_descriptor_lock);
    o2n_spin_lock(&g_raw_lock);
    g_raw_serial[slot] = h->serial;
    o2n_spin_unlock(&g_raw_lock);
    o2n_spin_unlock(&g_descriptor_lock);
    cpu_span_note(slot, (b->flags & NVN_POOL_VIRTUAL) ? NULL : b->mem, b->size);
    O2N_INFO("NVN: memory pool %u: 0x%lx bytes at 0x%lx, flags 0x%x%s", slot,
             (unsigned long)b->size, (unsigned long)(uintptr_t)b->mem, b->flags,
             (b->flags & NVN_POOL_VIRTUAL) ? " (virtual: its GPU range comes at first use)" : "");
    if (!(b->flags & NVN_POOL_VIRTUAL)) {
        o2n_nvn_drop_check(slot, b->flags, b->mem, b->size);
    }
    /* Track large cold-pool and mixed-pool lifetimes and let eligible
       render-target or physical pools return unwritten chunks. */
    if (o2n_nvn_cold_observe(b->flags, b->size) ||
        ((b->flags & NVN_POOL_CPU_NO_ACCESS) &&
         (b->flags & (NVN_POOL_COMPRESSIBLE | NVN_POOL_PHYSICAL)) &&
         !(b->flags & (NVN_POOL_VIRTUAL | NVN_POOL_SHADER_CODE)) && b->mem &&
         b->size >= (4u << 20))) {
        uint32_t frame = __atomic_load_n(&g_o2n_gfx.frames, __ATOMIC_RELAXED);
        NvnCall g = {.op = NC_POOL_BLOCK, .a = {slot, NVN_POOL_BLOCK_INIT, frame}};
        rpc(&g);
    } else if (o2n_nvn_premap_offer(b->flags, (uintptr_t)b->mem, b->size)) {
        NvnCall g = {.op = NC_POOL_BLOCK, .a = {slot, NVN_POOL_BLOCK_PREMAP}};
        rpc(&g);
    }
    pool_over(h);
    return true;
}

static bool nvnMemoryPoolInitialize(NvnPool *p, const NvnPoolBuilder *b)
{
    FIRST("nvnMemoryPoolInitialize");
    bool physical = b && !(b->flags & NVN_POOL_VIRTUAL) && (uintptr_t)b->mem < g_o2n_zram.arena;
    if (physical) {
        __atomic_add_fetch(&g_o2n_zram.publishing_pools, 1, __ATOMIC_ACQ_REL);
    }
    bool ok = pool_initialize(p, b);
    if (physical) {
        __atomic_sub_fetch(&g_o2n_zram.publishing_pools, 1, __ATOMIC_RELEASE);
    }
    return ok;
}

/* The service owns the retry queue. Publish just enough to avoid RPCs
   for unsupported layouts and to force teardown even without a block. */
static uint32_t g_failed_tex[NVN_TEX_BLOCKS * NVN_TEX_BLOCK / 32];
static uint32_t g_failed_pool[NVN_MAX_POOLS];

void o2n_nvn_degraded(uint32_t slot, uint32_t pool, bool active)
{
    o2n_rt_publish(g_failed_tex, g_failed_pool, slot, pool, active);
}

static O2nSpin g_pending_lock = O2N_SPIN_INIT;
static O2nNvnPending *g_pending;

/* Collisions conservatively cancel repair; no allocation on game threads.
   Access is serialized by g_descriptor_lock, including the actual descriptor write. */
static uint64_t g_desc_claim[4096];
static uint64_t *desc_claim(const void *address)
{
    return &g_desc_claim[((uintptr_t)address >> 5) % O2N_ARRAY_SIZE(g_desc_claim)];
}

static uint64_t desc_claim_next(const void *address)
{
    return o2n_nvn_claim_next(desc_claim(address));
}

void o2n_nvn_pending_add(O2nNvnPending *d)
{
    o2n_spin_lock(&g_pending_lock);
    d->next = g_pending;
    __atomic_store_n(&g_pending, d, __ATOMIC_RELEASE);
    o2n_spin_unlock(&g_pending_lock);
}

static void pending_forget(const NvnDescPool *owner, uint8_t *address, uint32_t pool, uint32_t serial)
{
    if (!__atomic_load_n(&g_pending, __ATOMIC_ACQUIRE)) {
        return;
    }
    o2n_spin_lock(&g_pending_lock);
    for (O2nNvnPending *d = g_pending; d; d = d->next) {
        o2n_rt_forget(&d->key, (uintptr_t)owner, (uintptr_t)address, pool, serial);
    }
    o2n_spin_unlock(&g_pending_lock);
}

static void descriptor_changed(void);
static void descriptor_pool_gone(const NvnPool *p);

/* Repacking and undoing the GOB exchange both need the original data.
   Exclude new packs before crossing the physical owner. No NVN spin lock
   may be held across a card restore, pause, or wait. */
static bool cold_cpu_begin(NvnPoolHost *h, uint64_t addr, uint64_t size)
{
    __atomic_add_fetch(&h->cold_readers, 1, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&h->cold_gpu, __ATOMIC_SEQ_CST)) {
        uint32_t retries;
        uint32_t rc = o2n_zram_prepare_pool(addr, size, o2n_commit_tries(&g_o2n_commit, tls_self()),
                                            pool_restore_wait, &retries, NULL);
        if (rc) {
            __atomic_sub_fetch(&h->cold_readers, 1, __ATOMIC_SEQ_CST);
            o2n_gate_stop_what(o2n_commit_rc_waits(rc) ? O2N_STOP_MEMORY : O2N_STOP_CRASH,
                               rc, addr, size, "cold texture CPU restore");
            return false;
        }
    }
    return true;
}

/* The descriptor is the last observable point before a bindless read.
   Also called before recording a texture operand or exposing its address.
   Never retain a pointer to a guest object in a host slot. */
static void tiled_use(const NvnTex *t)
{
    if (!g_nvn_tiled_use || !t || t->magic != NVN_TEX_MAGIC) {
        return;
    }
    NvnTexHost *h = nvn_tex_host(t->slot);
    if (!h || !__atomic_load_n(&h->pending_raw_swap, __ATOMIC_ACQUIRE) ||
        h->gen != t->generation || !t->pool) {
        return;
    }
    NvnPool pool = *t->pool;
    NvnPoolHost *ph = pool_host(&pool);
    uint64_t size = t->storage_size;
    if (!ph || !pool.slot || pool.slot > NVN_MAX_POOLS || !pool.mem || t->off < 0 ||
        (uint64_t)t->off > ph->size || size > ph->size - (uint64_t)t->off ||
        ph->cpu != pool.mem || ph->serial != h->pool_serial || pool.slot != h->pool) {
        return;
    }
    /* Restoration can wait on the supervisor. Do it outside the producer
       claim and never restore a discarded mip prefix. */
    uint64_t lead = __atomic_load_n(&h->pending_raw_swap, __ATOMIC_ACQUIRE);
    if (!lead) {
        return;
    }
    lead--;
    if (lead >= size ||
        !cold_cpu_begin(ph, (uintptr_t)ph->cpu + t->off + lead, size - lead)) {
        return;
    }
    raw_claim(pool.slot);
    uint32_t pending = __atomic_load_n(&h->pending_raw_swap, __ATOMIC_ACQUIRE);
    if (pending && h->gen == t->generation && h->used && !h->fini &&
        ph->serial == h->pool_serial && ph->used && ph->cpu == pool.mem) {
        uint64_t skip = pending - 1;
        NvnTex local = *t;
        local.pool = &pool;
        if (pool.flags & NVN_POOL_CPU_NO_ACCESS) {
            /* The original conversion rejects any overlap. Feed it only
               holes in the pool's disjoint, serial-tagged range list. */
            uint64_t base = t->off, end = base + (size & ~127ull);
            for (uint64_t at = base + skip; at < end;) {
                uint64_t covered = at, limit = end;
                o2n_spin_lock(&g_nocpu_lock);
                for (uint32_t i = 0; i < g_nocpu_n; i++) {
                    const NoCpuRange *r = &g_nocpu[i];
                    if (r->pool_slot == pool.slot && r->serial == ph->serial) {
                        o2n_nvn_swap_gap(at, r->off, r->end, &covered, &limit);
                    }
                }
                o2n_spin_unlock(&g_nocpu_lock);
                if (covered > at) {
                    at = covered;
                } else {
                    bool failed = false;
                    uint32_t id = nocpu_convert(&local, at - base, limit - base, &failed);
                    if (failed) {
                        /* Keep pending so descriptor publication fails closed.
                           Previously completed holes stay in g_nocpu. */
                        raw_finish(pool.slot);
                        __atomic_sub_fetch(&ph->cold_readers, 1, __ATOMIC_SEQ_CST);
                        return;
                    }
                    nocpu_pend_bind(id, t->slot);
                    at = limit;
                }
            }
        } else if (raw_add(&local, true, skip)) {
            raw_init(&local, skip);
        }
        __atomic_add_fetch(&g_tiled_converted, 1, __ATOMIC_RELAXED);
        __atomic_add_fetch(&g_nvn_tiled_ver, 1, __ATOMIC_RELEASE);
        __atomic_store_n(&h->pending_raw_swap, 0, __ATOMIC_RELEASE);
    }
    raw_finish(pool.slot);
    __atomic_sub_fetch(&ph->cold_readers, 1, __ATOMIC_SEQ_CST);
}

static void nvnMemoryPoolFinalize(NvnPool *p)
{
    FIRST("nvnMemoryPoolFinalize");
    NvnPoolHost *h = pool_host(p);
    if (!h) {
        return;
    }
    if (!cold_cpu_begin(h, (uintptr_t)h->cpu, h->size)) {
        return;
    }
    raw_pool_gone(p->slot);
    descriptor_pool_gone(p);
    pending_forget(NULL, NULL, p->slot, h->serial);
    pool_over(h);
    /* Also with mapped virtual pool pages anywhere: this pool's may be among
       them, and they must be unmapped before the game frees its memory. The
       service thread also puts converted textures back in the Switch 2's
       order (o2n_nvn_nocpu_pool_gone, which ends their pending pages) and
       notes the data the pool leaves (o2n_nvn_fin_drop_wanted). */
    if (__atomic_load_n(&g_failed_pool[p->slot - 1], __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&h->cold_gpu, __ATOMIC_ACQUIRE) ||
        o2n_nvn_cold_observe(p->flags, p->size) ||
        __atomic_load_n(&h->premap, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&h->state, __ATOMIC_ACQUIRE) == 1 ||
        __atomic_load_n(&h->win, __ATOMIC_ACQUIRE) || h->alias ||
        __atomic_load_n(&g_nvn_vp_runs, __ATOMIC_RELAXED) ||
        __atomic_load_n(&h->gb_bytes, __ATOMIC_ACQUIRE) ||
        o2n_nvn_fin_drop_wanted(h->flags, h->cpu, h->size) || nocpu_pool_has(p->slot, h->serial)) {
        NvnCall f = {.op = NC_POOL_BLOCK, .a = {p->slot, NVN_POOL_BLOCK_DESTROY}};
        if (rpc(&f) && __atomic_load_n(&h->cold_gpu, __ATOMIC_ACQUIRE)) {
            return;
        }
    }
    /* Pending pages the service thread did not end (no call): no sweep reads
       the pool's pages once the game may free its memory. */
    nocpu_pend_pool_gone(p->slot);
    o2n_free_keep_note(&g_o2n_free_keep, (uint64_t)(uintptr_t)h->cpu, h->size);
    o2n_nvn_export_finish(&h->exports);
    __atomic_sub_fetch(&g_nvn_pools_live, 1, __ATOMIC_RELAXED);
    __atomic_store_n(&h->used, 0, __ATOMIC_RELEASE);
    p->magic = 0;
    descriptor_changed();
}

static void *nvnMemoryPoolMap(const NvnPool *p)
{
    if ((g_nvn_compression || g_nvn_zcull_keep) && p && (p->flags & NVN_POOL_CPU_NO_ACCESS)) {
        nvn_pool_mixed(pool_host(p));
    }
    return p ? p->mem : 0;
}

static void nvnMemoryPoolFlushMappedRange(const NvnPool *p, int64_t off, size_t n)
{
    o2n_nvn_cpu_range(p, off, n);
    pkg_flush(p, off, n);
    raw_flush(p, off, n);
    cache_flush(p, off, n);
    if (g_nvn_zcull_keep && n) {
        __atomic_add_fetch(&g_nvn_depth_writes, 1, __ATOMIC_RELEASE);
    }
    if (g_nvn_tiled_use && n) {
        __atomic_add_fetch(&g_nvn_tiled_ver, 1, __ATOMIC_RELEASE);
    }
    const NvnPoolHost *h = pool_host(p);
    if (h && n && off >= 0 && (uint64_t)off < h->size &&
        n <= h->size - (uint64_t)off && __atomic_load_n(&h->descriptors, __ATOMIC_ACQUIRE)) {
        descriptor_changed();
    }
}

static void nvnMemoryPoolInvalidateMappedRange(const NvnPool *p, int64_t off, size_t n)
{
    o2n_nvn_cpu_range(p, off, n);
    cache_flush(p, off, n);
    readback_note(p, off, n, (uint64_t)(uintptr_t)__builtin_return_address(0));
}

/* A buffer address may be stored in a uniform block and dereferenced by
   LDG without ever crossing a command argument we can translate. */
static bool mixed_shader_pool(const NvnPool *p)
{
    const uint32_t mixed = NVN_POOL_SHADER_CODE | NVN_POOL_COMPRESSIBLE;
    return p && (p->flags & mixed) == mixed;
}

/* Keep recent failures across interleaved callers and reasons. Diagnostics
   can drop a message on contention, so a game thread never waits to log. */
O2N_POOL_REGS
bool o2n_nvn_pool_address_log_once(uint32_t pool, uint32_t serial, uint32_t epoch,
                                 const char *reason, uint32_t rc)
{
    static O2nPoolFailureBucket buckets[256];
    unsigned index = (pool * 33u ^ serial * 17u ^ epoch) % O2N_ARRAY_SIZE(buckets);
    if (__atomic_exchange_n(&buckets[index].busy, 1, __ATOMIC_ACQUIRE)) {
        return false;
    }
    bool first = o2n_nvn_pool_failure_first(&buckets[index], pool, serial, epoch, reason, rc);
    __atomic_store_n(&buckets[index].busy, 0, __ATOMIC_RELEASE);
    return first;
}

/* Only a published whole block is eligible for the ordinary fast path. */
O2N_POOL_REGS
static uint64_t pool_gpu(const NvnPool *p, NvnPoolHost *h, uintptr_t caller, uint32_t *result,
                         bool *stale)
{
    nvn_pool_mixed(h);
    if (!mixed_shader_pool(p)) {
        if (h->flags & NVN_POOL_VIRTUAL) {
            __atomic_store_n(&h->vraw, 1, __ATOMIC_RELAXED);
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        }
        uint64_t gpu = nvn_pool_address_ready(&h->state, &h->vpend) ? h->gpu : 0;
        if (gpu) {
            return gpu;
        }
    }
    /* Repeated game queries can arrive in the same frame while the
       whole pool is waiting for physical backing. The service still
       owns retries and publishes state 1 only after mapping succeeds. */
    uint64_t retry = __atomic_load_n(&h->retry_block_at, __ATOMIC_ACQUIRE);
    if (retry && __atomic_load_n(&h->state, __ATOMIC_ACQUIRE) == 2 &&
        !o2n_nvn_pool_retry_due(retry, armGetSystemTick())) {
        return 0;
    }
    NvnCall c;
    o2n_memset(&c, 0, sizeof(c));
    c.op = NC_POOL_BLOCK;
    c.a[0] = p->slot;
    c.a[1] = NVN_POOL_BLOCK_ADDRESS;
    c.a[2] = (uint64_t)h->phys_epoch << 32 | h->serial;
    c.a[3] = caller;
    c.a[4] = p->size;
    uint32_t rc = rpc(&c);
    *result = rc;
    *stale = c.a[5] == NVN_POOL_ADDRESS_STALE;
    const char *reason = "service returned no address result";
    if (!c.a[5] && o2n_nvn_pool_address_log_once(p->slot, (uint32_t)c.a[2],
                                                (uint32_t)(c.a[2] >> 32), reason, rc)) {
        O2N_ERR("NVN: pool address %u serial %u epoch %u caller 0x%lx required %lu "
                "available unknown: %s (0x%x)",
                p->slot, (uint32_t)c.a[2], (uint32_t)(c.a[2] >> 32), (unsigned long)caller,
                (unsigned long)p->size, reason, rc);
    }
    return !rc && c.a[5] ? c.a[4] : 0;
}

O2N_POOL_REGS
static uint64_t nvnMemoryPoolGetBufferAddress(const NvnPool *p)
{
    uintptr_t caller = (uintptr_t)__builtin_return_address(0);
    NvnPoolHost *h = pool_host(p);
    if (!h) {
        if (p && p->magic != NVN_POOL_MAGIC) {
            /* Some engines deliberately probe a pool before initializing it. */
            static uint32_t probes;
            if (__atomic_fetch_add(&probes, 1, __ATOMIC_RELAXED) < 2) {
                O2N_INFO("NVN: nvnMemoryPoolGetBufferAddress of an uninitialized pool: 0 "
                         "(called from 0x%lx)", (unsigned long)caller);
            }
        } else {
            uint32_t slot = p ? p->slot : 0;
            const char *reason = p ? "invalid pool slot" : "null pool";
            if (o2n_nvn_pool_address_log_once(slot, 0, 0, reason, 0)) {
                O2N_ERR("NVN: pool address %u serial 0 epoch 0 caller 0x%lx required %lu "
                        "available unknown: %s",
                        slot, (unsigned long)caller, (unsigned long)(p ? p->size : 0), reason);
            }
        }
        return 0;
    }
    bool stale = false;
    uint32_t rc = 0;
    uint32_t serial = h->serial;
    uint64_t a = o2n_nvn_cold_token(h) ? (uintptr_t)h->cpu : pool_gpu(p, h, caller, &rc, &stale);
    if (p->size && h->serial == serial && __atomic_load_n(&h->used, __ATOMIC_ACQUIRE)) {
        if (o2n_nvn_pool_export_result(&h->exports, rc, stale, a != 0)) {
            failed_pool(p, caller);
        }
    }
    return o2n_nvn_pool_address(p, a);
}

static int nvnMemoryPoolGetFlags(const NvnPool *p)
{
    return p ? (int)p->flags : 0;
}

static void nvnBufferBuilderSetDefaults(NvnBufBuilder *b)
{
    void *dev = b->dev; /* games set the device before the defaults */
    o2n_memset(b, 0, sizeof(*b));
    b->dev = dev;
}

static void nvnBufferBuilderSetDevice(NvnBufBuilder *b, void *d)
{
    b->dev = d;
}

static void nvnBufferBuilderSetStorage(NvnBufBuilder *b, const NvnPool *p, int64_t off, size_t n)
{
    note_shader_pool_data(p);
    b->pool = p;
    b->off = off;
    b->size = n;
}

static bool nvnBufferInitialize(NvnBuf *buf, const NvnBufBuilder *b)
{
    FIRST("nvnBufferInitialize");
    note_shader_pool_data(b->pool);
    o2n_memset(buf, 0, sizeof(*buf));
    buf->magic = NVN_BUF_MAGIC;
    buf->dev = b->dev;
    buf->pool = b->pool;
    buf->off = b->off;
    buf->size = b->size;
    range_note_buffer(b->pool, b->off, b->size);
    nvn_pool_mixed(pool_host(b->pool));
    NvnCensus *k = nvn_census(b->pool);
    buf->reserved0 = (uint32_t)(k - g_nvn_census);
    __atomic_fetch_add(&k->buf, 1, __ATOMIC_RELAXED);
    __atomic_fetch_add(&k->buf_bytes, (uint64_t)b->size, __ATOMIC_RELAXED);
    uint64_t end = (uint64_t)b->off + (uint64_t)b->size;
    uint64_t high = __atomic_load_n(&k->buf_high, __ATOMIC_RELAXED);
    while (b->off >= 0 && end > high &&
           !__atomic_compare_exchange_n(&k->buf_high, &high, end, true, __ATOMIC_RELAXED,
                                        __ATOMIC_RELAXED)) {
    }
    return true;
}

static void nvnBufferFinalize(NvnBuf *buf)
{
    if (buf->magic == NVN_BUF_MAGIC) {
        /* The game may have freed or unmapped the pool object already. */
        NvnCensus *k = &g_nvn_census[buf->reserved0 < NVN_CENSUS_POOLS ? buf->reserved0 : 0];
        __atomic_fetch_add(&k->buf_freed, 1, __ATOMIC_RELAXED);
        __atomic_fetch_add(&k->buf_freed_bytes, (uint64_t)buf->size, __ATOMIC_RELAXED);
    }
    buf->magic = 0;
}

static bool g_mapped_buffers;

void o2n_nvn_set_mapped_buffers(bool on)
{
    g_mapped_buffers = on;
}

/* A buffer whose pool is not an initialized pool: none set, finalized, or
   an object that is no pool. The Switch 2 driver adds the offset to that
   pool's GPU address; an address of 0 would make the GPU read at 0 and fail
   its channel, and the game's GPU error handler then stops the game. The
   buffer reads the shared stand-in block instead (nvn_dk.c standin_gpu). */
static uint64_t buf_without_pool(const NvnBuf *buf, uint64_t ra)
{
    /* Its offset goes along: an engine whose heap got no memory still
       places its buffers at their offsets in it (standin_gpu). */
    uint64_t off = buf->off > 0 ? (uint64_t)buf->off : 0;
    NvnCall c = {.op = NC_RANGE, .a = {0, off, buf->size, 0, NVN_RANGE_STANDIN}};
    rpc(&c);
    static uint32_t told;
    uint32_t n = __atomic_add_fetch(&told, 1, __ATOMIC_RELAXED);
    if (n <= 4 || !(n & (n - 1))) {
        O2N_ERR("NVN: nvnBufferGetAddress %u of a buffer with no initialized pool (pool %p, offset "
                "0x%lx, 0x%lx bytes), called from 0x%lx",
                n, (const void *)buf->pool, (unsigned long)buf->off, (unsigned long)buf->size,
                (unsigned long)ra);
    }
    return c.a[3];
}

static uint64_t nvnBufferGetAddress(const NvnBuf *buf)
{
    NvnPoolHost *h = pool_host(buf->pool);
    if (!h) {
        return buf_without_pool(buf, (uint64_t)(uintptr_t)__builtin_return_address(0));
    }
    /* Off and size as they are now: engines retarget buffers in place. */
    uint64_t a = mixed_shader_pool(buf->pool)
                     ? data_addr(buf->pool, buf->off, buf->size, false)
                     : range_addr(buf->pool, buf->off, buf->size, true);
    if (!a || __atomic_load_n(&h->exports.pending, __ATOMIC_ACQUIRE)) {
        uint64_t key = o2n_nvn_buffer_export(buf->off, buf->size);
        o2n_nvn_export_result(&h->exports, key, a != 0);
    }
    if (!a) {
        /* Both the pool range and its stand-in failed. A caller can
           embed the returned value in GPU-visible data before replay. */
        failed_pool(buf->pool, (uintptr_t)__builtin_return_address(0));
        ONCE("NVN: nvnBufferGetAddress: no GPU memory for a buffer (pool %u, offset 0x%lx, size "
             "0x%lx)",
             buf->pool ? buf->pool->slot : 0, (unsigned long)buf->off,
             (unsigned long)buf->size);
    }
    uint64_t addr = o2n_nvn_buffer_address(buf, a, g_mapped_buffers);
    if (addr != a) {
        NOTE_ONCE("NVN: mapped buffer in pool %u: CPU 0x%lx, GPU 0x%lx",
                  buf->pool->slot, (unsigned long)addr, (unsigned long)a);
    }
    return addr;
}

static const NvnPool *nvnBufferGetMemoryPool(const NvnBuf *buf)
{
    return buf->pool;
}

static size_t nvnBufferGetSize(const NvnBuf *buf)
{
    return (size_t)buf->size;
}

static void *nvnBufferMap(const NvnBuf *buf)
{
    return buf->pool ? buf->pool->mem + buf->off : 0;
}

static void nvnBufferFlushMappedRange(const NvnBuf *buf, int64_t off, size_t n)
{
    o2n_nvn_cpu_range(buf->pool, buf->off + off, n);
    ft_count(FT_FLUSH);
    cache_flush(buf->pool, buf->off + off, n);
}

static void nvnBufferInvalidateMappedRange(const NvnBuf *buf, int64_t off, size_t n)
{
    o2n_nvn_cpu_range(buf->pool, buf->off + off, n);
    cache_flush(buf->pool, buf->off + off, n);
}

/* --- textures ------------------------------------------------------------------------ */

static void nvnTextureBuilderSetDefaults(NvnTexBuilder *b)
{
    FIRST("nvnTextureBuilderSetDefaults");
    void *dev = b->dev; /* games set the device before the defaults */
    o2n_memset(b, 0, sizeof(*b));
    b->dev = dev;
    b->target = NVN_TARGET_2D;
    b->width = b->height = b->depth = 1;
    b->levels = 1;
}

static void nvnTextureBuilderSetDevice(NvnTexBuilder *b, void *d)
{
    b->dev = d;
}

static void nvnTextureBuilderSetFlags(NvnTexBuilder *b, int f)
{
    b->flags = (uint32_t)f;
}

static void nvnTextureBuilderSetTarget(NvnTexBuilder *b, int t)
{
    b->target = (uint32_t)t;
}

static void nvnTextureBuilderSetFormat(NvnTexBuilder *b, int f)
{
    b->format = (uint32_t)f;
}

static void nvnTextureBuilderSetWidth(NvnTexBuilder *b, int v)
{
    b->width = v;
}

static void nvnTextureBuilderSetHeight(NvnTexBuilder *b, int v)
{
    b->height = v;
}

static void nvnTextureBuilderSetDepth(NvnTexBuilder *b, int v)
{
    b->depth = v;
}

static void nvnTextureBuilderSetSize1D(NvnTexBuilder *b, int w)
{
    b->width = w;
    b->height = 1;
    b->depth = 1;
}

static void nvnTextureBuilderSetSize2D(NvnTexBuilder *b, int w, int h)
{
    b->width = w;
    b->height = h;
    b->depth = 1;
}

static void nvnTextureBuilderSetSize3D(NvnTexBuilder *b, int w, int h, int d)
{
    b->width = w;
    b->height = h;
    b->depth = d;
}

static void nvnTextureBuilderSetLevels(NvnTexBuilder *b, int v)
{
    b->levels = v;
}

static void nvnTextureBuilderSetSamples(NvnTexBuilder *b, int s)
{
    b->samples = s;
}

static void nvnTextureBuilderSetStride(NvnTexBuilder *b, int64_t s)
{
    b->stride = s;
}

static void nvnTextureBuilderSetStorage(NvnTexBuilder *b, const NvnPool *p, int64_t off)
{
    note_shader_pool_data(p);
    b->pool = p;
    b->off = off;
}

static void nvnTextureBuilderSetPackagedTextureLayout(NvnTexBuilder *b, const uint8_t *l)
{
    FIRST("nvnTextureBuilderSetPackagedTextureLayout");
    if (l) {
        o2n_memcpy(b->layout, l, 8);
        b->has_layout = 1;
    } else {
        b->has_layout = 0;
    }
}

static int nvnTextureBuilderGetWidth(const NvnTexBuilder *b)
{
    return b->width;
}

static int nvnTextureBuilderGetHeight(const NvnTexBuilder *b)
{
    return b->height;
}

static void tex_from_builder(NvnTex *t, const NvnTexBuilder *b)
{
    o2n_memset(t, 0, sizeof(*t));
    t->flags = b->flags;
    t->target = b->target;
    t->format = b->format;
    t->width = b->width;
    t->height = b->height;
    t->depth = b->depth;
    t->levels = b->levels;
    t->samples = b->samples;
    t->pool = b->pool;
    t->off = b->off;
    t->stride = b->stride;
    t->has_layout = b->has_layout;
    t->layout[0] = b->layout[0];
    t->layout[1] = b->layout[1];
    o2n_memcpy(t->swizzle, b->swizzle, 4);
    t->has_swizzle = b->has_swizzle;
    t->dsmode = b->dsmode;
}

static bool builder_layout(const NvnTexBuilder *b, DkImageLayout *l)
{
    ensure_device();
    NvnTex t;
    tex_from_builder(&t, b);
    return o2n_nvn_layout(&t, l);
}

static size_t nvnTextureBuilderGetStorageSize(const NvnTexBuilder *b)
{
    DkImageLayout l;
    if (!builder_layout(b, &l)) {
        return 4096; /* never 0: games allocate this from their own heaps */
    }
    return (size_t)dkImageLayoutGetSize(&l);
}

static size_t nvnTextureBuilderGetStorageAlignment(const NvnTexBuilder *b)
{
    DkImageLayout l;
    if (!builder_layout(b, &l)) {
        return 4096;
    }
    uint32_t a = dkImageLayoutGetAlignment(&l);
    return a < 512 ? 512 : a;
}

/* --- texture size (texture_size) --------------------------------------------
 *
 * The player's Texture size setting: a texture whose longest side is larger
 * is drawn from its first mip level that fits (or its last), and the memory
 * of the levels above it is given back with their data. The image the GPU
 * gets is the chain from that level on (o2n_nvn_layout_cut), at its place
 * in the storage; views and copies count levels from there
 * (o2n_nvn_view), a copy or target use of a level left out is skipped
 * (nvn_dk.c target_view), and nothing reads those bytes, so the conversion
 * from the Switch 2's tiling leaves them (nocpu_convert). The game still
 * sees the whole chain: its storage size, address and level count.
 *
 * Only oversized, ordinary asset chains qualify. A mixed shader pool
 * additionally requires a block format, the exact tested pool flags and
 * its own GPU check. No sparse layout: layout_make cannot reproduce sparse
 * width padding. The ordinary and CPU tests live in nvn_selftest.c.
 *
 * The CPU path checks the source before the RPC. The service binds the
 * retained range and can drop the head. Only then do raw_add and raw_init
 * register and convert [skip, storage_size), in independent 128-byte units.
 * The 512-byte split never straddles an exchange. Game threads. */
O2nCutStat g_o2n_cut_rejected[O2N_CUT_REASONS];
static uint32_t g_tex_size;
uint8_t g_nvn_cut_test, g_nvn_cut_cpu_test;

void o2n_nvn_set_texture_size(uint32_t size)
{
    g_tex_size = size;
}

uint32_t o2n_nvn_texture_size(void)
{
    return g_tex_size;
}

bool o2n_cut_fixture_convert(uint8_t *whole, uint8_t *partial, uint64_t size, uint64_t skip)
{
    bool changed = raw_swap(whole, size) && raw_swap(partial + skip, size - skip);
    dcache_flush(whole, size);
    dcache_flush(partial + skip, size - skip);
    return changed;
}

/* A live alias can still read the head or prevent raw_add from registering
 * this tail. Decline the cut if the conversion table is busy. Never wait
 * here or hold its lock across the service call. */
static bool mixed_cut_unshared(const NvnTex *t, uint64_t size, uint64_t skip)
{
    NvnPool storage;
    o2n_memcpy(&storage, t->pool, sizeof(storage));
    uint64_t off = (uint64_t)t->off, cpu = (uintptr_t)(storage.mem + off);
    if (!storage.slot || storage.slot > NVN_MAX_POOLS || !raw_try_claim(storage.slot)) {
        return false;
    }
    if (!o2n_spin_trylock(&g_raw_lock)) {
        raw_finish(storage.slot);
        return false;
    }
    bool clear = true;
    uint32_t i;
    raw_scan_begin(storage.slot);
    while (clear && raw_scan_next(storage.slot, &i)) {
        const RawTex *r = raw_at(i);
        clear = !raw_matches(r, &storage) || r->base >= off + size || r->end <= off;
    }
    raw_scan_end(storage.slot);
    for (uint32_t k = 0, h = raw_init_hash(cpu); clear && k < RAW_INIT_WAYS; k++) {
        const RawInit *r = &g_raw_init[(h + k) & (RAW_INIT_MAX - 1)];
        clear = r->cpu != cpu || !o2n_cut_prior(skip, r->skip, r->size);
    }
    o2n_spin_unlock(&g_raw_lock);
    raw_finish(storage.slot);
    return clear;
}

static O2nCutReason tex_cut(NvnTex *t, const DkImageLayout *full, uint64_t *skip)
{
    const O2nNvnFormat *f = o2n_nvn_format(t->format);
    if (!f || !f->image) {
        return O2N_CUT_LAYOUT;
    }
    bool depth = f->image >= DkImageFormat_S8 && f->image <= DkImageFormat_ZF32_X24S8;
    uint32_t k;
    O2nCutReason reason = o2n_cut_candidate(t, g_tex_size, depth, &k);
    if (reason) {
        return reason;
    }
    const NvnPool *p = t->pool;
    uint8_t test = __atomic_load_n(&g_nvn_cut_test, __ATOMIC_ACQUIRE);
    reason = o2n_cut_tests(p->flags, test, __atomic_load_n(&g_nvn_cut_cpu_test, __ATOMIC_ACQUIRE),
                           __atomic_load_n(&g_o2n_cut_mixed_test, __ATOMIC_ACQUIRE));
    if (reason) {
        return reason;
    }
    NvnTex head = *t, cut = *t;
    head.levels = (int32_t)k;
    cut.cut = (uint8_t)k;
    DkImageLayout lh, lc;
    if (!o2n_nvn_layout(&head, &lh) || !o2n_nvn_layout_cut(&cut, &lc)) {
        return O2N_CUT_LAYOUT;
    }
    uint64_t lead = dkImageLayoutGetSize(&lh), all = dkImageLayoutGetSize(full);
    reason = o2n_cut_layout(t, all, lead, dkImageLayoutGetSize(&lc),
                            dkImageLayoutGetAlignment(full), dkImageLayoutGetAlignment(&lh),
                            dkImageLayoutGetAlignment(&lc));
    if (reason) {
        return reason;
    }
    const uint8_t *base = p->mem + t->off;
    if (test != 3 && o2n_cut_reclaim((uintptr_t)base, lead, o2n_nvn_may_drop)) {
        return O2N_CUT_RECLAIM;
    }
    if (!(p->flags & NVN_POOL_CPU_NO_ACCESS)) {
        reason = o2n_cut_tail(base + lead, all - lead, o2n_gate_writable, page_mapped, pkg_sig);
        if (reason) {
            return reason;
        }
        /* A populated first level can precede a streamed or empty tail.
           Require a nonzero sample in every retained mixed-pool mip and
           compare its offset in both layouts. Never read the head. */
        if (p->flags & NVN_POOL_COMPRESSIBLE) {
            if (!mixed_cut_unshared(t, all, lead)) {
                return O2N_CUT_ALIAS;
            }
            uint64_t start = lead;
            for (int32_t level = (int32_t)k; level < t->levels; level++) {
                uint64_t end = all;
                if (level + 1 < t->levels) {
                    head.levels = cut.levels = level + 1;
                    if (!o2n_nvn_layout(&head, &lh) || !o2n_nvn_layout_cut(&cut, &lc)) {
                        return O2N_CUT_LAYOUT;
                    }
                    end = dkImageLayoutGetSize(&lh);
                    if (!o2n_cut_mip_boundary(lead, start, end, all, dkImageLayoutGetSize(&lc))) {
                        return O2N_CUT_LAYOUT;
                    }
                }
                if (!pkg_sig(base + start, end - start)) {
                    return O2N_CUT_ZERO;
                }
                start = end;
            }
        }
    }
    *skip = lead;
    t->cut = (uint8_t)k;
    return O2N_CUT_OK;
}

/* The game's return addresses above this entry's own (its frame records:
   the x29 chain), up to n; 0 where the chain leaves the stack. fp: the
   entry's __builtin_frame_address(0). The census names a texture's maker
   with them (the first ones are often wrappers shared by all). Records are
   read only inside the mapping that holds fp (the stack). */
static void game_callers(const void *fp, uint64_t *out, uint32_t n)
{
    MemoryInfo mi;
    u32 pi;
    if (!fp || R_FAILED(svcQueryMemory(&mi, &pi, (u64)(uintptr_t)fp))) {
        return;
    }
    const uint64_t end = mi.addr + mi.size;
    const uint64_t *prev = fp, *f = (const uint64_t *)(uintptr_t)prev[0];
    for (uint32_t i = 0; i < n; i++) {
        uintptr_t a = (uintptr_t)f, b = (uintptr_t)prev;
        if (!f || (a & 15) || a <= b || a - b > 0x40000 || a + 16 > end) {
            return;
        }
        out[i] = f[1];
        prev = f;
        f = (const uint64_t *)(uintptr_t)f[0];
    }
}

static bool nvnTextureInitialize(NvnTex *t, const NvnTexBuilder *b)
{
    FIRST("nvnTextureInitialize");
    if (!t || !b) {
        return false;
    }
    note_shader_pool_data(b->pool);
    ensure_device();
    NvnTex rec;
    tex_from_builder(&rec, b);
    /* The game made a texture in this object before (finalized or not, the
       old fields are still there) with the same memory and format, and this
       one is smaller: a scene target lowered in place. Its first size goes
       along, for the scene upscaler (nvn_dk.c scene_stretch). */
    rec.full_w = rec.full_h = 0;
    if ((t->magic == NVN_TEX_MAGIC || t->magic == 0) && t->slot && rec.pool &&
        t->pool == rec.pool && t->off == rec.off && t->format == rec.format &&
        t->target == rec.target && rec.width > 0 && rec.height > 0) {
        uint32_t ow = t->full_w ? t->full_w : (uint32_t)t->width;
        uint32_t oh = t->full_h ? t->full_h : (uint32_t)t->height;
        uint32_t nw = (uint32_t)rec.width, nh = (uint32_t)rec.height;
        if (nw <= ow && nh <= oh && (nw < ow || nh < oh) && ow <= 0xFFFFu && oh <= 0xFFFFu) {
            rec.full_w = (uint16_t)ow;
            rec.full_h = (uint16_t)oh;
        }
    }
    uint32_t pend = 0;
    uint64_t skip = 0; /* bytes of the levels left out (tex_cut) */
    bool live = rec.pool && rec.pool->magic == NVN_POOL_MAGIC;
    bool nocpu = live && (rec.pool->flags & NVN_POOL_CPU_NO_ACCESS);
    /* Single-level CPU textures need no extra layout call. The RPC
       supplies the full storage byte count for every rejection. */
    bool large = g_tex_size && (rec.width > (int32_t)g_tex_size ||
                                rec.height > (int32_t)g_tex_size);
    O2nCutReason reason = O2N_CUT_OK;
    if (large) {
        reason = rec.levels < 2 ? O2N_CUT_SINGLE_MIP : !live ? O2N_CUT_STORAGE : O2N_CUT_LAYOUT;
    }
    bool defer = g_nvn_tiled_use && live && pkg_watched(&rec) && rec.pool->mem &&
                 rec.target != NVN_TARGET_BUFFER && rec.off >= 0 && !(rec.off & 127) &&
                 !(rec.pool->flags & (NVN_POOL_VIRTUAL | NVN_POOL_PHYSICAL)) &&
                 !(rec.flags & (NVN_TEX_LINEAR | NVN_TEX_LINEAR_RENDER_TARGET |
                                NVN_TEX_COMPRESSIBLE | NVN_TEX_DISPLAY | NVN_TEX_VIDEO_DECODE));
    if (nocpu || (large && live && rec.levels > 1)) {
        DkImageLayout l;
        if (o2n_nvn_layout(&rec, &l)) {
            if (large && rec.levels > 1) {
                reason = tex_cut(&rec, &l, &skip);
            }
            if (nocpu && !defer) {
                NvnPoolHost *ph = pool_host(rec.pool);
                uint64_t bytes = dkImageLayoutGetSize(&l);
                if (ph && rec.off >= 0 && (uint64_t)rec.off <= ph->size &&
                    bytes <= ph->size - (uint64_t)rec.off) {
                    if (!cold_cpu_begin(ph, (uintptr_t)ph->cpu + rec.off, bytes)) {
                        return false;
                    }
                    pend = nocpu_convert(&rec, skip, bytes, NULL);
                    __atomic_sub_fetch(&ph->cold_readers, 1, __ATOMIC_SEQ_CST);
                }
            }
        }
    }
    uint64_t up[NVN_TEX_CALLERS] = {0};
    game_callers(__builtin_frame_address(0), up, NVN_TEX_CALLERS);
    NvnCall c = {.op = NC_TEX_INIT,
                 .a = {0, 0, 0, (uint64_t)(uintptr_t)__builtin_return_address(0)},
                 .p = {&rec, up}};
    if (rpc(&c) != 0) {
        nocpu_pend_bind(pend, 0);
        o2n_memset(t, 0, sizeof(*t));
        return false;
    }
    rec.magic = NVN_TEX_MAGIC;
    rec.slot = (uint32_t)c.a[0];
    rec.generation = (uint32_t)c.a[4];
    nocpu_pend_bind(pend, rec.slot);
    rec.storage_size = c.a[1];
    o2n_cut_record(g_o2n_cut_rejected, reason, rec.storage_size);
    if (g_o2n_gfx.diagnostics) {
        mip_traffic(&rec);
    }
    rec.gpu = c.a[2];
    o2n_memcpy(t, &rec, sizeof(rec));
    /* Converted first, so the watch keeps the converted bytes as its
       reference. */
    bool watched = pkg_watched(&rec);
    NvnTexHost *lazy = defer ? nvn_tex_host(rec.slot) : NULL;
    if (lazy && skip < UINT32_MAX && !(skip & 127) && rec.storage_size >= skip + 128) {
        __atomic_store_n(&lazy->pending_raw_swap, (uint32_t)skip + 1, __ATOMIC_RELEASE);
        __atomic_add_fetch(&g_tiled_deferred, 1, __ATOMIC_RELAXED);
    } else if (rec.pool) {
        NvnPool storage;
        o2n_memcpy(&storage, rec.pool, sizeof(storage));
        uint32_t pool = storage.slot;
        if (pool && pool <= NVN_MAX_POOLS) {
            NvnTex candidate = rec;
            candidate.pool = &storage;
            raw_claim(pool);
            if (raw_add(&candidate, watched, skip) && watched) {
                raw_init(&candidate, skip);
            }
            raw_finish(pool);
        }
    }
    if (watched && rec.storage_size) {
        pkg_init(&rec, skip);
    }
    return true;
}

uint32_t g_nvn_top_freed[NVN_TOP_KINDS], g_nvn_top_gen[NVN_TOP_KINDS];
uint64_t g_nvn_top_freed_bytes[NVN_TOP_KINDS];

bool o2n_nvn_native_image_initialize(NvnNativeImage *image, const NvnNativeImageBuilder *b)
{
    if (!image || !b) {
        return false;
    }
    image->magic = 0;
    uint32_t format = b->format ? b->format : 0x25;
    switch (format) {
    case 0x25: /* RGBA8 */
    case 0x37: /* RGBX8_SRGB */
    case 0x38: /* RGBA8_SRGB */
    case 0x99: /* BGRX8 */
    case 0x9A: /* BGRA8 */
    case 0x9B: /* BGRX8_SRGB */
    case 0x9C: /* BGRA8_SRGB */
        break;
    default:
        ONCE("NVN: native image format 0x%x is unsupported", format);
        return false;
    }
    uint32_t pool, slot;
    uint16_t w, h;
    if (!o2n_vdec_native_info(b->handle, &pool, &slot, &w, &h) || !w || !h) {
        ONCE("NVN: native image handle 0x%x does not name a live decoder image", b->handle);
        return false;
    }
    *image = (NvnNativeImage){NVN_NIMG_MAGIC, b->handle, format};
    return true;
}

void o2n_nvn_native_image_finalize(NvnNativeImage *image)
{
    if (image) {
        image->magic = 0;
    }
}

bool o2n_nvn_texture_initialize_from_native_image(NvnTex *t, NvnNativeImage *image)
{
    if (!t) {
        return false;
    }
    uint32_t pool, slot;
    uint16_t w, h;
    if (!image || image->magic != NVN_NIMG_MAGIC ||
        !o2n_vdec_native_info(image->handle, &pool, &slot, &w, &h) || !w || !h) {
        o2n_memset(t, 0, sizeof(*t));
        return false;
    }
    NvnTex rec = {.magic = NVN_TEX_MAGIC,
                  .target = NVN_TARGET_2D,
                  .format = image->format,
                  .width = w,
                  .height = h,
                  .depth = 1,
                  .levels = 1};
    bool bgr = rec.format >= 0x99 && rec.format <= 0x9C;
    NvnCall c = {.op = NC_TEX_INIT_NATIVE, .a = {0, 0, 0, pool, slot, bgr}, .p = {&rec}};
    if (rpc(&c) != 0) {
        o2n_memset(t, 0, sizeof(*t));
        return false;
    }
    rec.slot = (uint32_t)c.a[0];
    rec.storage_size = c.a[1];
    rec.gpu = c.a[2];
    rec.generation = (uint32_t)c.a[3];
    o2n_memcpy(t, &rec, sizeof(rec));
    return true;
}

static void nvnTextureFinalize(NvnTex *t)
{
    if (!t) {
        return;
    }
    NvnTexHost *h = t->magic == NVN_TEX_MAGIC ? nvn_tex_host(t->slot) : NULL;
    if (h && __atomic_load_n(&h->used, __ATOMIC_ACQUIRE) && h->gen == t->generation) {
        if (g_nvn_tiled_use && h->pool && h->pool <= NVN_MAX_POOLS &&
            __atomic_load_n(&h->pending_raw_swap, __ATOMIC_ACQUIRE)) {
            uint32_t pool = h->pool;
            raw_claim(pool);
            if (h->gen == t->generation &&
                __atomic_exchange_n(&h->pending_raw_swap, 0, __ATOMIC_ACQ_REL)) {
                __atomic_add_fetch(&g_tiled_unused, 1, __ATOMIC_RELAXED);
            }
            raw_finish(pool);
        }
        raw_drop(t, false);
        nocpu_pend_tex_gone(t, false);
        if (t->pool) {
            /* Use the generation-checked host record; the game pool may be gone. */
            uint32_t ps = h->pool;
            NvnPoolHost *p = &g_nvn.pools[ps - 1];
            if (p->serial == h->pool_serial &&
                __atomic_load_n(&p->exports.pending, __ATOMIC_ACQUIRE)) {
                o2n_nvn_export_result(&p->exports,
                                      o2n_nvn_texture_export(t->slot, t->generation), true);
            }
            NvnCensus *k = &g_nvn_census[ps < NVN_CENSUS_POOLS ? ps : 0];
            __atomic_fetch_add(&k->tex_freed, 1, __ATOMIC_RELAXED);
            __atomic_fetch_add(&k->tex_freed_bytes, t->storage_size, __ATOMIC_RELAXED);
        }
        if (h && h->top_kind && h->top_kind <= NVN_TOP_KINDS &&
            __atomic_load_n(&g_nvn_top_gen[h->top_kind - 1], __ATOMIC_RELAXED) == h->top_gen) {
            __atomic_fetch_add(&g_nvn_top_freed[h->top_kind - 1], 1, __ATOMIC_RELAXED);
            __atomic_fetch_add(&g_nvn_top_freed_bytes[h->top_kind - 1], h->bytes,
                               __ATOMIC_RELAXED);
        }
        /* Finalize in queue order. The service keeps pool-backed images for
           commands recorded earlier and frees native image storage after GPU use. */
        NvnCall c = {.op = NC_TEX_FINI, .a = {t->slot, t->generation}};
        /* Slot allocation and release belong to the service thread. On a
           failed RPC the slot must stay reserved until service teardown. */
        if (!post(&c, NULL, 0, 4)) {
            rpc(&c);
        }
    }
    t->magic = 0;
}

static int nvnTextureGetWidth(const NvnTex *t)
{
    return t->width;
}

static int nvnTextureGetHeight(const NvnTex *t)
{
    return t->height;
}

static int nvnTextureGetFormat(const NvnTex *t)
{
    return (int)t->format;
}

static int nvnTextureGetFlags(const NvnTex *t)
{
    return (int)t->flags;
}

static int nvnTextureGetTarget(const NvnTex *t)
{
    return (int)t->target;
}

static int nvnTextureGetStorageSize(const NvnTex *t)
{
    return (int)t->storage_size;
}

static uint64_t nvnTextureGetTextureAddress(const NvnTex *t)
{
    tiled_use(t);
    if (t->magic != NVN_TEX_MAGIC) {
        return 0;
    }
    NvnPoolHost *p = pool_host(t->pool);
    nvn_pool_mixed(p);
    const NvnTexHost *h = nvn_tex_host(t->slot);
    if (!h || !h->used || h->gen != t->generation ||
        __atomic_load_n(&h->pending_raw_swap, __ATOMIC_ACQUIRE) ||
        (h->pool && (!p || h->pool_serial != p->serial))) {
        return 0;
    }
    uint64_t key = o2n_nvn_texture_export(t->slot, t->generation);
    if (h->cold) {
        NvnCall c = {.op = NC_TEX_PROMOTE, .a = {t->slot, 0, t->generation}};
        if (rpc(&c)) {
            /* An escaped sparse address could point into an unmapped run. */
            if (p) {
                failed_pool(t->pool, (uintptr_t)__builtin_return_address(0));
                o2n_nvn_export_result(&p->exports, key, false);
            }
            return 0;
        }
    }
    /* Placeholder healing can replace the zero address stored at
       initialization. Always read the live generation after promotion. */
    uint64_t gpu = __atomic_load_n(&h->ok, __ATOMIC_ACQUIRE) && h->gen == t->generation
                       ? o2n_nvn_image_address(h->hw_compressed ? dkImageGetGpuAddr(&h->img)
                                                               : h->gpu, 0, 1) : 0;
    if (!gpu && p && o2n_rt_degraded(g_failed_tex, t->slot)) {
        failed_pool(t->pool, (uintptr_t)__builtin_return_address(0));
        o2n_nvn_export_result(&p->exports, key, false);
    } else if (gpu && p && __atomic_load_n(&p->exports.pending, __ATOMIC_ACQUIRE)) {
        o2n_nvn_export_result(&p->exports, key, true);
    }
    return gpu;
}

/* CPU texel access works on linear textures only (rows at the stride). */
static uint8_t *texel_base(const NvnTex *t, const NvnCopyRegion *r, size_t *row, size_t *bytes)
{
    if (!(t->flags & (NVN_TEX_LINEAR | NVN_TEX_LINEAR_RENDER_TARGET)) || !t->pool || !r ||
        t->stride <= 0) {
        return 0;
    }
    size_t bpp = (size_t)t->stride / (size_t)(t->width > 0 ? t->width : 1);
    if (!bpp) {
        return 0;
    }
    *row = (size_t)t->stride;
    *bytes = (size_t)r->width * bpp;
    return t->pool->mem + t->off + (size_t)r->y * (size_t)t->stride + (size_t)r->x * bpp;
}

/* Texel calls by call site and texture (nvn_priv.h NvnTexelSite): which game
   code reads or writes which texture through WriteTexels / ReadTexels, how
   often and for how long. The frame pacing summary lists them. */
NvnTexelSite g_nvn_texel_sites[NVN_TEXEL_SITES];

/* how: 0 a linear texture copied on the CPU, 1 a block-linear one by a GPU
   copy waited for, 2 a block-linear one read on the CPU (bl_cpu_read). */
static void texel_count(const NvnTex *t, const NvnCopyRegion *r, uint64_t lr, bool read,
                        uint32_t how, uint64_t t0)
{
    uint64_t ns = armTicksToNs(armGetSystemTick() - t0);
    uint32_t slot = t && t->magic == NVN_TEX_MAGIC ? t->slot : 0;
    uint32_t key = (uint32_t)read | how << 1;
    NvnTexelSite *e = NULL;
    /* The site's entry; else a free one is claimed. Two threads that miss
       at once can claim two entries for one site (the log then shows it
       twice). */
    for (uint32_t i = 0; i < NVN_TEXEL_SITES && !e; i++) {
        NvnTexelSite *c = &g_nvn_texel_sites[i];
        if (__atomic_load_n(&c->state, __ATOMIC_ACQUIRE) == 2 && c->lr == lr &&
            c->slot == slot && c->kind == key) {
            e = c;
        }
    }
    for (uint32_t i = 0; i < NVN_TEXEL_SITES && !e; i++) {
        NvnTexelSite *c = &g_nvn_texel_sites[i];
        uint32_t want = 0;
        if (__atomic_compare_exchange_n(&c->state, &want, 1, false, __ATOMIC_ACQ_REL,
                                        __ATOMIC_RELAXED)) {
            c->lr = lr;
            c->slot = slot;
            c->kind = key;
            c->width = t ? (uint32_t)t->width : 0;
            c->height = t ? (uint32_t)t->height : 0;
            c->format = t ? t->format : 0;
            c->calls = c->texels = c->ns = c->calls_all = 0;
            __atomic_store_n(&c->state, 2, __ATOMIC_RELEASE);
            e = c;
        }
    }
    if (!e) {
        __atomic_fetch_add(&g_nvn_texel_sites_full, 1, __ATOMIC_RELAXED);
        return;
    }
    e->rw = r ? (uint32_t)r->width : 0;
    e->rh = r ? (uint32_t)r->height : 0;
    uint64_t b = r && r->width > 0 && r->height > 0 ? (uint64_t)r->width * (uint64_t)r->height : 0;
    __atomic_fetch_add(&e->calls, 1, __ATOMIC_RELAXED);
    __atomic_fetch_add(&e->texels, b, __ATOMIC_RELAXED);
    __atomic_fetch_add(&e->ns, ns, __ATOMIC_RELAXED);
    __atomic_fetch_add(&e->calls_all, 1, __ATOMIC_RELAXED);
}

uint64_t g_nvn_texel_sites_full;

/* nvnTextureReadTexels on a block-linear texture, read on the CPU. The GPU
   copy (NC_TEXELS) stops the game thread and the service thread for a GPU
   round trip (on its own queue; without that queue it also waits for every
   submit queued before it, on a GPU-bound frame tens of ms). NVN
   reads such a texture on the CPU too, and its storage is the game's pool
   memory (the deko3d blocks lie over it), so the CPU can read it the same
   way, as on the console after the game's own sync wait. Taken for level 0
   of a 2D texture of an uncompressed format, and only once a GPU copy of the
   whole texture gave the same bytes as the CPU read with one block height
   and no other (bl_check): a layout this does not know keeps the GPU copy.
   The check proves the addressing. That the game waits for the GPU before
   it reads, as it must on the console, is not checked: a CPU read sees the
   memory as it is at the call, where the GPU copy saw it after all work
   queued before. */
#define BL_CHECK_MAX (64u << 10) /* the largest texture checked, bytes */
#define BL_TRIES 8               /* checks that could not decide, before giving up */
static uint8_t g_bl_buf[BL_CHECK_MAX];
/* The texture's storage as the service thread copied it right after the GPU
   copy (NC_TEXELS a[3], a[4], out[1]): a texture the game draws every frame
   has changed again by the time the game thread compares. g_bl_busy: one
   check at a time; another read meanwhile is not checked. */
static uint8_t g_bl_raw[BL_CHECK_MAX];
static uint32_t g_bl_busy;
static uint32_t g_bl_cpu, g_bl_gpu; /* textures read on the CPU, kept on the GPU copy */

typedef struct {
    NvnTexHost *h;
    const uint8_t *base;
    uint32_t bpb, wb, rows; /* bytes per texel, level 0's width in bytes, rows */
} BlTex;

/* Whether a read can be a CPU read; else *why says why not. */
static bool bl_tex(const NvnTex *t, const NvnView *v, const NvnCopyRegion *r, BlTex *o,
                   const char **why)
{
    *why = "no texture, pool or region";
    if (!t || t->magic != NVN_TEX_MAGIC || !r || !t->pool || t->pool->magic != NVN_POOL_MAGIC ||
        !t->pool->mem || t->off < 0) {
        return false;
    }
    *why = "its pool has no CPU access";
    if (t->pool->flags & NVN_POOL_CPU_NO_ACCESS) {
        return false;
    }
    *why = "its larger levels are left out (texture_size)";
    if (t->cut) {
        return false;
    }
    *why = "not a 2D texture of one sample";
    if ((t->target != NVN_TARGET_2D && t->target != NVN_TARGET_RECTANGLE) || t->samples > 1 ||
        (t->flags & (NVN_TEX_LINEAR | NVN_TEX_LINEAR_RENDER_TARGET))) {
        return false;
    }
    *why = "a level other than 0";
    if (v && (v->set & NVN_VIEW_LEVELS) && v->base_level != 0) {
        return false;
    }
    const O2nNvnFormat *f = o2n_nvn_format(t->format);
    const O2nNvnFormat *vf = v && (v->set & NVN_VIEW_FORMAT) ? o2n_nvn_format(v->format) : f;
    uint32_t bw = 1, bh = 1, vbw = 1, vbh = 1;
    uint32_t b = f && f->image ? o2n_dk_format_block(f->image, &bw, &bh) : 0;
    uint32_t vb = vf && vf->image ? o2n_dk_format_block(vf->image, &vbw, &vbh) : 0;
    *why = "a block-compressed format, or one whose view has other texel sizes";
    if (!b || b != vb || (b & (b - 1)) || b > 16 || bw != 1 || bh != 1 || vbw != 1 || vbh != 1) {
        return false;
    }
    uint32_t w = (uint32_t)(t->width > 0 ? t->width : 1), h = (uint32_t)(t->height > 0 ? t->height : 1);
    *why = "a region outside layer 0 or the texture";
    if (r->x < 0 || r->y < 0 || r->z != 0 || r->width <= 0 || r->height <= 0 || r->depth != 1 ||
        (uint32_t)r->x + (uint32_t)r->width > w || (uint32_t)r->y + (uint32_t)r->height > h) {
        return false;
    }
    NvnTexHost *th = nvn_tex_host(t->slot);
    *why = "no deko3d image";
    if (!th || !th->ok || th->buffer) {
        return false;
    }
    *o = (BlTex){th, t->pool->mem + t->off, b, w * b, h};
    return true;
}

/* Before a CPU read of a CPU-cached pool: lines cached before the GPU wrote. */
static void bl_cache(const NvnTex *t, const BlTex *b, uint32_t tile_h)
{
    if (t->pool->flags & NVN_POOL_CPU_CACHED) {
        uint64_t n = o2n_bl_size(b->wb, b->rows, tile_h);
        dcache_flush((void *)b->base, n < t->storage_size ? n : t->storage_size);
    }
}

/* True when the read was done on the CPU. */
static bool bl_cpu_read(const NvnTex *t, const NvnView *v, const NvnCopyRegion *r, void *out)
{
    BlTex b;
    const char *why;
    if (!bl_tex(t, v, r, &b, &why)) {
        /* Once per texture, for the first 8: which rule kept the GPU copy. */
        static uint32_t logged;
        NvnTexHost *h = t && t->magic == NVN_TEX_MAGIC ? nvn_tex_host(t->slot) : NULL;
        if (h && !h->bl_why && __atomic_fetch_add(&logged, 1, __ATOMIC_RELAXED) < 8) {
            h->bl_why = 1;
            O2N_INFO("NVN: texture %u (%dx%d, format 0x%x, target %u, %d sample(s)): texel reads "
                     "stay GPU copies: %s (region %d,%d,%d %dx%dx%d)",
                     t->slot, t->width, t->height, t->format, t->target, t->samples, why,
                     r ? r->x : 0, r ? r->y : 0, r ? r->z : 0, r ? r->width : 0,
                     r ? r->height : 0, r ? r->depth : 0);
        }
        return false;
    }
    if (__atomic_load_n(&b.h->bl_state, __ATOMIC_ACQUIRE) != 1) {
        return false;
    }
    bl_cache(t, &b, b.h->bl_tile_h);
    o2n_bl_read(b.base, b.wb, b.h->bl_tile_h, (uint32_t)r->x * b.bpb, (uint32_t)r->y,
                (uint32_t)r->width * b.bpb, (uint32_t)r->height, out);
    return true;
}

/* Bytes of the texture's storage the check needs (0: no check): a read of
   the whole of level 0 of a texture not decided yet. */
static uint64_t bl_check_span(const NvnTex *t, const NvnView *v, const NvnCopyRegion *r, BlTex *b)
{
    const char *why;
    if (!bl_tex(t, v, r, b, &why) || __atomic_load_n(&b->h->bl_state, __ATOMIC_ACQUIRE) != 0 ||
        r->x != 0 || r->y != 0 || (uint32_t)r->width * b->bpb != b->wb ||
        (uint32_t)r->height != b->rows || (uint64_t)b->wb * b->rows > BL_CHECK_MAX) {
        return 0;
    }
    return t->storage_size < BL_CHECK_MAX ? t->storage_size : BL_CHECK_MAX;
}

/* After a GPU copy of the whole of level 0 into `got`, with `raw` the
   storage's first `span` bytes as the GPU left them: the block heights (1 to
   32 GOBs) whose CPU read gives the same bytes. Exactly one (or, one GOB
   wide, any: then they all address alike) makes the texture's later reads
   CPU reads. Bytes all alike, several heights or none matching decide
   nothing; after BL_TRIES such checks the texture keeps the GPU copy. */
static void bl_check(const NvnTex *t, const BlTex *bp, const void *got, const uint8_t *raw,
                     uint64_t span)
{
    BlTex b = *bp;
    uint64_t n = (uint64_t)b.wb * b.rows;
    const uint8_t *g = got;
    bool varied = false;
    for (uint64_t i = 1; i < n && !varied; i++) {
        varied = g[i] != g[0];
    }
    uint32_t match = 0, nmatch = 0, best_th = 0;
    uint64_t best = 0; /* the closest height's equal bytes */
    if (varied) {
        for (uint32_t th = 0; th <= 5; th++) {
            if (o2n_bl_size(b.wb, b.rows, th) > span) {
                continue;
            }
            o2n_bl_read(raw, b.wb, th, 0, 0, b.wb, b.rows, g_bl_buf);
            uint64_t eq = 0;
            for (uint64_t i = 0; i < n; i++) {
                eq += g_bl_buf[i] == g[i];
            }
            if (eq > best) {
                best = eq;
                best_th = th;
            }
            if (eq == n) {
                match |= 1u << th;
                nmatch++;
            }
        }
    }
    uint32_t th = match ? (uint32_t)__builtin_ctz(match) : 0;
    bool one_gob = b.wb <= 64;
    uint8_t state = 0;
    if (varied && nmatch && (nmatch == 1 || one_gob)) {
        state = 1;
    } else if (++b.h->bl_tries >= BL_TRIES) {
        state = 2;
    }
    if (!state) {
        return;
    }
    b.h->bl_tile_h = (uint8_t)th;
    __atomic_store_n(&b.h->bl_state, state, __ATOMIC_RELEASE);
    if (state == 1) {
        uint32_t k = __atomic_add_fetch(&g_bl_cpu, 1, __ATOMIC_RELAXED);
        if (k <= 8) {
            /* Which block height the GPU uses for a level 0 smaller than the
               image's blocks is not known (blocklinear.h); this records it. */
            uint32_t asked = nvn_tile_h(t);
            O2N_INFO("NVN: texture %u (%dx%d, format 0x%x): texel reads on the CPU from now on "
                     "(a GPU copy matched blocks of %u GOB(s)%s; asked for the image: %u, or 1 "
                     "with a minimal layout; halved for its height: %u)",
                     t->slot, t->width, t->height, t->format, 1u << th,
                     one_gob ? ", any height: one GOB wide" : "", 1u << asked,
                     1u << o2n_bl_level_tile_h(asked, b.rows));
        }
    } else {
        uint32_t k = __atomic_add_fetch(&g_bl_gpu, 1, __ATOMIC_RELAXED);
        if (k <= 8) {
            O2N_ERR("NVN: texture %u (%dx%d, format 0x%x): texel reads stay GPU copies: %s "
                    "(the closest, blocks of %u GOB(s), gave %lu of %lu bytes; storage %lu bytes)",
                    t->slot, t->width, t->height, t->format,
                    !varied  ? "its bytes were all alike in the last check"
                    : nmatch ? "several block heights matched in the last check"
                             : "no block height gave the GPU copy's bytes in the last check",
                    1u << best_th, (unsigned long)best, (unsigned long)n,
                    (unsigned long)t->storage_size);
        }
    }
}

static void nvnTextureWriteTexels(const NvnTex *t, const NvnView *v, const NvnCopyRegion *r,
                                  const void *src)
{
    o2n_nvn_cpu_texels(t);
    tiled_use(t);
    const uint64_t t0 = armGetSystemTick(), lr = (uint64_t)(uintptr_t)__builtin_return_address(0);
    pkg_tex_write(t, "nvnTextureWriteTexels", NVN_WRITE_TEXELS);
    size_t row, bytes;
    uint8_t *dst = texel_base(t, r, &row, &bytes);
    if (!dst) {
        /* Block-linear: tiled by a GPU copy on the service thread. */
        FIRST("nvnTextureWriteTexels on a block-linear texture (GPU copy)");
        NvnCall c = {.op = NC_TEXELS, .a = {0, t->magic == NVN_TEX_MAGIC ? t->slot : 0, 0},
                     .p = {v, r, src}};
        rpc(&c);
        texel_count(t, r, lr, false, 1, t0);
        return;
    }
    nvn_pool_mixed(pool_host(t->pool));
    const uint8_t *s = src;
    for (int y = 0; y < r->height; y++) {
        o2n_memcpy(dst + (size_t)y * row, s + (size_t)y * bytes, bytes);
    }
    texel_count(t, r, lr, false, 0, t0);
}

static void nvnTextureReadTexels(const NvnTex *t, const NvnView *v, const NvnCopyRegion *r,
                                 void *out)
{
    o2n_nvn_cpu_texels(t);
    tiled_use(t);
    const uint64_t t0 = armGetSystemTick(), lr = (uint64_t)(uintptr_t)__builtin_return_address(0);
    size_t row, bytes;
    uint8_t *src = texel_base(t, r, &row, &bytes);
    if (!src) {
        const NvnTexHost *h = nvn_tex_host(t->slot);
        bool compressed = h && h->gen == t->generation && h->hw_compressed;
        if (!compressed && bl_cpu_read(t, v, r, out)) {
            texel_count(t, r, lr, true, 2, t0);
            return;
        }
        FIRST("nvnTextureReadTexels on a block-linear texture (GPU copy)");
        BlTex b;
        uint64_t span = compressed ? 0 : bl_check_span(t, v, r, &b);
        if (span && __atomic_exchange_n(&g_bl_busy, 1, __ATOMIC_ACQUIRE)) {
            span = 0;
        }
        NvnCall c = {.op = NC_TEXELS,
                     .a = {0, t->magic == NVN_TEX_MAGIC ? t->slot : 0, 1,
                           span ? (uint64_t)(uintptr_t)b.base : 0, span},
                     .p = {v, r, NULL},
                     .out = {out, span ? g_bl_raw : NULL}};
        rpc(&c);
        if (span) {
            if (c.result == 0) {
                bl_check(t, &b, out, g_bl_raw, span);
            }
            __atomic_store_n(&g_bl_busy, 0, __ATOMIC_RELEASE);
        }
        texel_count(t, r, lr, true, 1, t0);
        return;
    }
    uint8_t *d = out;
    for (int y = 0; y < r->height; y++) {
        o2n_memcpy(d + (size_t)y * bytes, src + (size_t)y * row, bytes);
    }
    texel_count(t, r, lr, true, 0, t0);
}

static void nvnTextureFlushTexels(const NvnTex *t, const NvnView *v, const NvnCopyRegion *r)
{
    tiled_use(t);
    (void)v;
    (void)r;
    cache_flush(t->pool, t->off, (size_t)t->storage_size);
}

static void nvnTextureInvalidateTexels(const NvnTex *t, const NvnView *v, const NvnCopyRegion *r)
{
    tiled_use(t);
    (void)v;
    (void)r;
    cache_flush(t->pool, t->off, (size_t)t->storage_size);
}

static void nvnTextureViewSetDefaults(NvnView *v)
{
    o2n_memset(v, 0, sizeof(*v));
}

static void nvnTextureViewSetLevels(NvnView *v, int base, int n)
{
    v->set |= NVN_VIEW_LEVELS;
    v->base_level = (uint8_t)base;
    v->nlevels = (uint8_t)n;
}

static void nvnTextureViewSetLayers(NvnView *v, int min, int n)
{
    v->set |= NVN_VIEW_LAYERS;
    v->min_layer = (uint16_t)min;
    v->nlayers = (uint16_t)n;
}

static void nvnTextureViewSetFormat(NvnView *v, int f)
{
    v->set |= NVN_VIEW_FORMAT;
    v->format = (uint16_t)f;
}

static void nvnTextureViewSetTarget(NvnView *v, int t)
{
    v->set |= NVN_VIEW_TARGET;
    v->target = (uint8_t)t;
}

static void nvnTextureViewSetSwizzle(NvnView *v, int r, int g, int b, int a)
{
    v->set |= NVN_VIEW_SWIZZLE;
    v->swizzle[0] = (uint8_t)r;
    v->swizzle[1] = (uint8_t)g;
    v->swizzle[2] = (uint8_t)b;
    v->swizzle[3] = (uint8_t)a;
}

static void nvnTextureViewSetDepthStencilMode(NvnView *v, int m)
{
    v->set |= NVN_VIEW_DSMODE;
    v->dsmode = (uint8_t)m;
}

/* --- texture and sampler pools ------------------------------------------------------- */

static uint8_t *desc_slot(const NvnDescPool *dp, int id);
static bool desc_write_live(const NvnDescPool *dp, int id, const uint8_t *dst);
static O2nSpin g_tex_pools_lock = O2N_SPIN_INIT;
uint64_t g_nvn_descriptor_epoch = 1;
uint32_t g_nvn_graphics_counter_used;

static void descriptor_changed(void)
{
    __atomic_add_fetch(&g_nvn_descriptor_epoch, 1, __ATOMIC_RELEASE);
}

static NvnPoolHost *desc_storage(const NvnDescPool *dp)
{
    NvnPoolHost *h = dp && dp->pool_serial ? pool_host(dp->pool) : NULL;
    return h && __atomic_load_n(&h->used, __ATOMIC_ACQUIRE) &&
                   h->serial == dp->pool_serial ? h : NULL;
}

static bool desc_range(const NvnPool *p, int64_t off, int n)
{
    return p && off >= 0 && n >= 0 && (uint64_t)off <= p->size &&
           (uint64_t)n * 32 <= p->size - (uint64_t)off;
}

/* The driver-reserved descriptors get the placeholders. */
static void fill_reserved(NvnDescPool *dp, const void *desc)
{
    if (!dp || !desc || !g_nvn_dummy_ok || dp->n <= 0) {
        return;
    }
    int n = dp->n < NVN_RESERVED_DESCRIPTORS ? dp->n : NVN_RESERVED_DESCRIPTORS;
    for (int i = 0; i < n; i++) {
        uint8_t *d = desc_slot(dp, i);
        if (d) {
            pending_forget(NULL, d, 0, 0);
            o2n_spin_lock(&g_descriptor_lock);
            if (desc_write_live(dp, i, d)) {
                desc_claim_next(d);
                o2n_memcpy(d, desc, 32);
                cache_flush(dp->pool, (uint64_t)dp->off + (uint64_t)i * 32, 32);
            }
            o2n_spin_unlock(&g_descriptor_lock);
        }
    }
}

/* The texture pools in use (a game has one or two), for tex_skip. */
static NvnDescPool *g_tex_pools[8];

static void descriptor_pool_gone(const NvnPool *p)
{
    o2n_spin_lock(&g_tex_pools_lock);
    for (uint32_t i = 0; i < O2N_ARRAY_SIZE(g_tex_pools); i++) {
        NvnDescPool *dp = g_tex_pools[i];
        if (dp && dp->pool == p) {
            dp->pool_serial = 0;
            g_tex_pools[i] = NULL;
        }
    }
    o2n_spin_unlock(&g_tex_pools_lock);
}

static bool nvnTexturePoolInitialize(NvnDescPool *tp, const NvnPool *p, int64_t off, int n)
{
    FIRST("nvnTexturePoolInitialize");
    NvnPoolHost *h = pool_host(p);
    if (!tp || !h || !desc_range(p, off, n)) {
        return false;
    }
    note_shader_pool_data(p);
    pending_forget(tp, NULL, 0, 0);
    ensure_device();
    o2n_spin_lock(&g_tex_pools_lock);
    o2n_spin_lock(&g_descriptor_lock);
    desc_claim_next(tp);
    tp->pool = p;
    tp->off = off;
    tp->n = n;
    tp->pool_serial = h->serial;
    o2n_spin_unlock(&g_descriptor_lock);
    __atomic_store_n(&h->descriptors, true, __ATOMIC_RELEASE);
    fill_reserved(tp, &g_nvn_dummy_tex);
    descriptor_changed();
    for (uint32_t i = 0; i < 8; i++) {
        NvnDescPool *none = NULL;
        if (__atomic_load_n(&g_tex_pools[i], __ATOMIC_ACQUIRE) == tp ||
            __atomic_compare_exchange_n(&g_tex_pools[i], &none, tp, false, __ATOMIC_ACQ_REL,
                                        __ATOMIC_ACQUIRE)) {
            break;
        }
    }
    o2n_spin_unlock(&g_tex_pools_lock);
    return true;
}

static O2nGpuColdCounts g_cold_counts[NVN_MAX_POOLS];
static O2nGpuColdSlot g_cold_slots[O2N_GPU_COLD_SLOTS];
O2nGpuColdTable g_o2n_gpu_cold_table = {
    .counts = g_cold_counts, .count = NVN_MAX_POOLS, .slots = g_cold_slots,
};

static void descriptor_target(uintptr_t owner, uint8_t *dst, const NvnTexHost *h)
{
    uint64_t target = 0;
    if (h && h->pool && h->pool <= NVN_MAX_POOLS) {
        const NvnPoolHost *p = &g_nvn.pools[h->pool - 1];
        /* Diagnostic-only mixed pools must not exhaust the liveness table
           or invalidate the tracked 0x21 pools' eligibility. */
        if (p->lifecycle && p->flags == O2N_NVN_LARGE_POOL_FLAGS &&
            p->serial == h->pool_serial) {
            target = o2n_gpu_cold_target(p->serial, h->pool);
        }
    }
    o2n_gpu_cold_register(&g_o2n_gpu_cold_table, owner, (uintptr_t)dst, target);
}

static void nvnSamplerPoolFinalize(NvnDescPool *sp)
{
    if (sp) {
        sp->pool_serial = 0;
        descriptor_changed();
    }
}

static void stale_texpool_gone(const NvnDescPool *tp);

static void nvnTexturePoolFinalize(NvnDescPool *tp)
{
    if (!tp) {
        return;
    }
    pending_forget(tp, NULL, 0, 0);
    o2n_gpu_cold_finalize(&g_o2n_gpu_cold_table, (uintptr_t)tp);
    o2n_spin_lock(&g_tex_pools_lock);
    for (uint32_t i = 0; i < 8; i++) {
        NvnDescPool *own = tp;
        __atomic_compare_exchange_n(&g_tex_pools[i], &own, NULL, false, __ATOMIC_ACQ_REL,
                                    __ATOMIC_ACQUIRE);
    }
    o2n_spin_lock(&g_descriptor_lock);
    stale_texpool_gone(tp);
    desc_claim_next(tp);
    tp->pool_serial = 0;
    o2n_spin_unlock(&g_descriptor_lock);
    o2n_spin_unlock(&g_tex_pools_lock);
    descriptor_changed();
}

static const NvnPool *nvnTexturePoolGetMemoryPool(const NvnDescPool *tp)
{
    return tp->pool;
}

static int64_t nvnTexturePoolGetMemoryOffset(const NvnDescPool *tp)
{
    return tp->off;
}

static int nvnTexturePoolGetSize(const NvnDescPool *tp)
{
    return tp->n;
}

static uint8_t *desc_slot(const NvnDescPool *dp, int id)
{
    const NvnPoolHost *h = desc_storage(dp);
    if (!h || dp->off < 0 ||
        id < 0 || id >= dp->n) {
        return NULL;
    }
    const NvnPool *pool = dp->pool;
    uint64_t off = (uint64_t)dp->off + (uint64_t)id * 32u;
    if (pool->magic != NVN_POOL_MAGIC || !pool->mem || pool->mem != h->cpu ||
        off > (uint64_t)INT64_MAX - 31 || off > h->size || h->size - off < 32 ||
        off > pool->size || pool->size - off < 32) {
        return NULL;
    }
    return pool->mem + off;
}

/* The raw lock also serializes CPU writes with memory-pool retirement. */
static bool desc_write_live(const NvnDescPool *dp, int id, const uint8_t *dst)
{
    return dst && desc_slot(dp, id) == dst &&
           g_raw_serial[dp->pool->slot] == dp->pool_serial;
}

NvnRegEntry g_nvn_reg_tex[NVN_REG_TEX_PAGES * NVN_REG_PAGE];
NvnRegEntry g_nvn_reg_img[NVN_REG_IMG_PAGES * NVN_REG_PAGE];
uint16_t g_nvn_reg_tex_dir[NVN_REG_IDS >> NVN_REG_PAGE_BITS];
uint16_t g_nvn_reg_img_dir[NVN_REG_IDS >> NVN_REG_PAGE_BITS];
static uint32_t g_reg_tex_pages, g_reg_img_pages;
/* High descriptor IDs may exhaust the diagnostic registry. Preserve a
   bounded hint for the scene upscaler. A hit still requires an exact
   descriptor match against the active pool on the service thread. */
static uint64_t g_reg_hint[2][1024];
static uintptr_t g_reg_hint_address[2][1024];
static uint32_t g_reg_hint_id[2][1024];

uint32_t o2n_nvn_reg_hint(bool image, uint32_t id)
{
    uint32_t i = id & 1023u;
    uint64_t key = __atomic_load_n(&g_reg_hint[image][i], __ATOMIC_ACQUIRE);
    if (__atomic_load_n(&g_reg_hint_id[image][i], __ATOMIC_RELAXED) != id) {
        return 0;
    }
    uint32_t slot = (uint32_t)key;
    const NvnTexHost *h = nvn_tex_host(slot);
    return h && __atomic_load_n(&h->used, __ATOMIC_ACQUIRE) && h->gen == key >> 32 ? slot : 0;
}

/* The table entry of a texture or image id (nvn_priv.h), its range's page
   taken on the first registration in it; NULL when the pages ran out. */
static NvnRegEntry *reg_entry(bool image, uint32_t id)
{
    if (id >= NVN_REG_IDS) {
        return NULL;
    }
    uint16_t *d = &(image ? g_nvn_reg_img_dir : g_nvn_reg_tex_dir)[id >> NVN_REG_PAGE_BITS];
    uint32_t pg = __atomic_load_n(d, __ATOMIC_RELAXED); /* a page needs nothing made before it */
    if (!pg) {
        uint32_t *used = image ? &g_reg_img_pages : &g_reg_tex_pages;
        uint32_t pages = image ? NVN_REG_IMG_PAGES : NVN_REG_TEX_PAGES;
        uint32_t n = __atomic_load_n(used, __ATOMIC_RELAXED) < pages
                         ? __atomic_fetch_add(used, 1, __ATOMIC_RELAXED)
                         : pages;
        if (n >= pages) {
            ONCE("NVN: the %s registration table is full (%u ranges of %u ids); "
                 "registrations at id %u and other new ranges are not named in diagnostics",
                 image ? "image" : "texture", pages, NVN_REG_PAGE, id);
            return NULL;
        }
        uint16_t z = 0;
        pg = n + 1;
        if (!__atomic_compare_exchange_n(d, &z, (uint16_t)pg, false, __ATOMIC_ACQ_REL,
                                         __ATOMIC_ACQUIRE)) {
            pg = z; /* another thread took a page for the range first: that one */
        }
    }
    return &(image ? g_nvn_reg_img : g_nvn_reg_tex)[(pg - 1) * NVN_REG_PAGE +
                                                    (id & (NVN_REG_PAGE - 1))];
}

/* A null or placeholder descriptor must not retain the previous texture. */
static void reg_clear(bool image, uint32_t id, const uint8_t *dst)
{
    if (id >= NVN_REG_IDS) {
        return;
    }
    uint16_t *dir = image ? g_nvn_reg_img_dir : g_nvn_reg_tex_dir;
    uint32_t pg = __atomic_load_n(&dir[id >> NVN_REG_PAGE_BITS], __ATOMIC_ACQUIRE);
    if (pg && pg <= (image ? NVN_REG_IMG_PAGES : NVN_REG_TEX_PAGES)) {
        NvnRegEntry *e = &(image ? g_nvn_reg_img : g_nvn_reg_tex)[(pg - 1) * NVN_REG_PAGE +
                                                                (id & (NVN_REG_PAGE - 1))];
        if (e->address == (uintptr_t)dst) {
            __atomic_store_n(&e->slot, 0, __ATOMIC_RELEASE);
        }
    }
    uint32_t hint = id & 1023u;
    if (g_reg_hint_address[image][hint] == (uintptr_t)dst &&
        __atomic_load_n(&g_reg_hint_id[image][hint], __ATOMIC_RELAXED) == id) {
        __atomic_store_n(&g_reg_hint[image][hint], 0, __ATOMIC_RELEASE);
    }
}

/* A registered view that deko3d would make reach past its texture's
   image (its release build checks nothing of a view; nvn_dk.c view_fits
   does so for targets and copies). For an array image the descriptor
   starts layer-offset layers in and spans the layers asked for, or the
   image's less the offset: an offset at or past the last layer starts past
   the image and wraps the count to thousands, a count past the last layer
   lets the shader's layer index read past it. A level past the image's
   asks for levels it does not have. The GPU then reads past the image
   (a texture unit page fault). The view is kept inside: the last layer or
   level at most, the count cut. Logged (the first 16). */
static void view_keep_inside(uint32_t slot, const NvnView *v, DkImageView *view)
{
    const NvnTexHost *h = nvn_tex_host(slot);
    if (!v || !h || !h->ok) {
        return;
    }
    uint32_t off = view->layerOffset, cnt = view->layerCount, lvl = view->mipLevelOffset;
    bool cut = false;
    bool array = h->target == NVN_TARGET_1D_ARRAY || h->target == NVN_TARGET_2D_ARRAY ||
                 h->target == NVN_TARGET_2D_MULTISAMPLE_ARRAY ||
                 h->target == NVN_TARGET_CUBEMAP_ARRAY;
    if (array && (v->set & NVN_VIEW_LAYERS) && h->layers) {
        if (off >= h->layers) {
            view->layerOffset = (uint16_t)(h->layers - 1);
            view->layerCount = 1;
            cut = true;
        } else if (cnt && off + cnt > h->layers) {
            view->layerCount = (uint16_t)(h->layers - off);
            cut = true;
        }
    }
    if ((v->set & NVN_VIEW_LEVELS) && h->levels && lvl >= h->levels) {
        view->mipLevelOffset = (uint8_t)(h->levels - 1);
        view->mipLevelCount = 1;
        cut = true;
    }
    static uint32_t told;
    if (cut && __atomic_fetch_add(&told, 1, __ATOMIC_RELAXED) < 16) {
        O2N_ERR("NVN: texture %u (%ux%u format 0x%x, target %u, pool %u, %u layers, %u levels) "
                "registered with a view of layers %u+%u, levels from %u: deko3d would read past "
                "its image; kept inside it",
                slot, h->width, h->height, h->format, h->target, h->pool, h->layers, h->levels, off,
                cnt, lvl);
    }
}

static bool descriptor_address_ok(const DkImageDescriptor *d)
{
    uint32_t words[3];
    o2n_memcpy(words, d, sizeof(words));
    uint64_t addr = o2n_nvn_tic_address(words);
    uint64_t failed = __atomic_load_n(&g_nvn_failed_size, __ATOMIC_ACQUIRE);
    if (!o2n_nvn_image_address(addr, 0, 1) ||
        !o2n_nvn_tic_valid(addr, o2n_nvn_tic_limit(failed), o2n_nvn_gpu_given)) {
        ONCE("NVN: rejected texture or image descriptor at 0x%lx", (unsigned long)addr);
        return false;
    }
    return true;
}

/* The descriptor of a texture's view (o2n_nvn_view's). It starts below
   the first s levels, which got no data (tex_skip). */
static void desc_make(const NvnTex *t, const NvnView *v, DkImageView *view, bool image,
                      uint32_t s, DkImageDescriptor *d)
{
    const NvnTexHost *h = nvn_tex_host(t->slot);
    view_keep_inside(t->slot, v, view);
    if (s && h && s < h->levels && view->mipLevelOffset < s) {
        uint32_t end = view->mipLevelOffset + view->mipLevelCount;
        view->mipLevelCount = (uint8_t)(!view->mipLevelCount ? 0 : end > s ? end - s : 1);
        view->mipLevelOffset = (uint8_t)s;
    }
    dkImageDescriptorInitialize(d, view, image, false);
    if (view->format) {
        /* A view in a format of another block size (BC7 written as
           RGBA32_Uint blocks): deko3d keeps the image's texel size
           (o2n_nvn_tic_view_dims). */
        const O2nNvnFormat *f = o2n_nvn_format(t->format);
        uint32_t w[8];
        o2n_memcpy(w, d, sizeof(w));
        if (f && o2n_nvn_tic_view_dims(w, f->image, (uint32_t)view->format)) {
            o2n_memcpy(d, w, sizeof(w));
            ONCE("NVN: texture %u (format 0x%x) registered as %s in format 0x%x of another block "
                 "size; its size is given in the view's texels",
                 t->slot, t->format, image ? "an image" : "a texture",
                 v && (v->set & NVN_VIEW_FORMAT) ? v->format : 0);
        }
    }
}

/* Recreate the same layout, layer range and mip adjustments as registration.
   A copied descriptor does not necessarily have a registry entry at its ID. */
bool o2n_nvn_descriptor_matches(uint32_t slot, const NvnView *v, bool image, const uint32_t *tic)
{
    const NvnTexHost *h = nvn_tex_host(slot);
    DkImageView view;
    if (!tic || !h || !h->used || !o2n_nvn_view(slot, v, &view)) {
        return false;
    }
    NvnTex tex = {.slot = slot, .format = h->format};
    DkImageDescriptor d;
    desc_make(&tex, v, &view, image, image ? 0 : __atomic_load_n(&h->skip, __ATOMIC_ACQUIRE), &d);
    return !o2n_memcmp(tic, &d, sizeof(d));
}

/* The game's texture registrations (register_tex) and tex_skip's check of
   what a descriptor slot holds with its rewrite: without it, a texture
   registered at the id between the two would get the old texture's
   descriptor. */
static O2nSpin g_desc_lock = O2N_SPIN_INIT;

/* The memory pool of the texture at each entry of the registration table
   (o2n/staledesc.h), textures first. Under g_desc_lock. */
static O2nStaleDesc g_stale;
#define SD_IMAGES (NVN_REG_TEX_PAGES * NVN_REG_PAGE)
_Static_assert(SD_IMAGES + NVN_REG_IMG_PAGES * NVN_REG_PAGE == O2N_SD_ENTRIES &&
                   O2N_SD_MEMPOOLS == O2N_NVN_MAX_POOLS && !(NVN_REG_PAGE & 3u),
               "o2n/staledesc.h");

static void stale_texpool_gone(const NvnDescPool *tp)
{
    if (desc_storage(tp)) {
        o2n_spin_lock(&g_desc_lock);
        o2n_sd_texpool_gone(&g_stale, tp->pool->slot, tp->pool->mem + tp->off);
        o2n_spin_unlock(&g_desc_lock);
    }
}

/* The descriptors of id range r (dir's) whose textures lie in memory pool
   slot become the placeholder. How many. */
static uint32_t stale_range(uint32_t slot, bool image, uint32_t r, uint32_t pg)
{
    const uint32_t k0 = (image ? SD_IMAGES : 0u) + (pg - 1u) * NVN_REG_PAGE;
    const uint32_t end = k0 + NVN_REG_PAGE;
    uint32_t n = 0;
    for (uint32_t k = o2n_sd_next(&g_stale, slot, k0, end); k < end;
         k = o2n_sd_next(&g_stale, slot, k + 1u, end)) {
        const uint32_t id = (r << NVN_REG_PAGE_BITS) + (k - k0);
        uint32_t ts = 0;
        o2n_spin_lock(&g_descriptor_lock);
        o2n_spin_lock(&g_desc_lock);
        uint8_t *d = o2n_sd_take(&g_stale, slot, k, id, &ts);
        if (d) {
            NvnRegEntry *e = &(image ? g_nvn_reg_img : g_nvn_reg_tex)[(pg - 1u) * NVN_REG_PAGE +
                                                                      (k - k0)];
            o2n_memcpy(d, &g_nvn_dummy_tex, 32);
            if (ts && ts <= NVN_MAX_POOLS && (g_nvn.pools[ts - 1].flags & NVN_POOL_CPU_CACHED)) {
                dcache_flush(d, 32);
            }
            desc_claim_next(d);
            __atomic_store_n(&e->slot, 0, __ATOMIC_RELEASE); /* no longer the id's old texture */
            n++;
        }
        o2n_spin_unlock(&g_desc_lock);
        o2n_spin_unlock(&g_descriptor_lock);
    }
    return n;
}

/* Memory pool slot goes, and its GPU mapping with it: a descriptor a texture
   pool still holds of a texture in it becomes the placeholder, since a draw
   that samples it would fault the GPU. Service thread, in queue order: draws
   submitted before have their textures. True: the GPU may have such a
   descriptor cached. */
bool o2n_nvn_stale_descs(uint32_t slot)
{
    if (!g_nvn_dummy_ok) {
        return false;
    }
    o2n_spin_lock(&g_desc_lock);
    const bool any = o2n_sd_gone(&g_stale, slot);
    o2n_spin_unlock(&g_desc_lock);
    uint32_t n = 0;
    for (uint32_t r = 0; any && r < NVN_REG_IDS >> NVN_REG_PAGE_BITS; r++) {
        const uint32_t t = __atomic_load_n(&g_nvn_reg_tex_dir[r], __ATOMIC_ACQUIRE);
        const uint32_t i = __atomic_load_n(&g_nvn_reg_img_dir[r], __ATOMIC_ACQUIRE);
        n += t ? stale_range(slot, false, r, t) : 0;
        n += i ? stale_range(slot, true, r, i) : 0;
    }
    if (n) {
        descriptor_changed();
        static uint32_t pools;
        if (++pools <= 4 || !(pools & (pools - 1))) {
            O2N_INFO("NVN: memory pool %u was finalized with %u of its textures still registered: "
                     "the placeholder takes their places (%u such pools so far)",
                     slot, n, pools);
        }
    }
    return n != 0;
}

/* A texture whose first n levels get no data (t2t_put): it is drawn from
   level n on, as one loaded with fewer levels. Descriptors made from now
   on start there (desc_make); the ones the game registered before are
   written again, each where a pool still holds this texture's at the id
   the table names (the table is by id, whatever the pool). */
static void tex_skip(const NvnTex *t, uint32_t n)
{
    if (!t || t->magic != NVN_TEX_MAGIC) {
        return;
    }
    NvnTexHost *h = nvn_tex_host(t->slot);
    n = n > t->cut ? n - t->cut : 0; /* levels texture_size left out hold none anyway */
    o2n_spin_lock(&g_tex_pools_lock);
    uint32_t was = h ? __atomic_load_n(&h->skip, __ATOMIC_ACQUIRE) : 0;
    if (!h || !__atomic_load_n(&h->used, __ATOMIC_ACQUIRE) || h->gen != t->generation ||
        n <= was || n >= h->levels) {
        o2n_spin_unlock(&g_tex_pools_lock);
        return;
    }
    o2n_spin_lock(&g_desc_lock);
    __atomic_store_n(&h->skip, (uint8_t)n, __ATOMIC_RELEASE);
    o2n_spin_unlock(&g_desc_lock);
    static uint32_t told;
    if (__atomic_fetch_add(&told, 1, __ATOMIC_RELAXED) < 4) {
        O2N_INFO("NVN: texture %u (%dx%d format 0x%x, %d levels) is filled from smaller "
                 "block-compressed textures, level for level; each level is put where it "
                 "fits and the texture is drawn from level %u on",
                 t->slot, t->width, t->height, t->format, t->levels, n);
    }
    for (uint32_t i = 0; i < 8; i++) {
        const NvnDescPool *tp = __atomic_load_n(&g_tex_pools[i], __ATOMIC_ACQUIRE);
        for (int id = 0; tp && tp->pool_serial && id < tp->n && (uint32_t)id < NVN_REG_IDS; id++) {
            uint32_t pg = (uint32_t)id < NVN_REG_IDS
                              ? __atomic_load_n(&g_nvn_reg_tex_dir[id >> NVN_REG_PAGE_BITS],
                                                __ATOMIC_ACQUIRE)
                              : 0;
            if (!pg || pg > NVN_REG_TEX_PAGES) {
                id |= (int)(NVN_REG_PAGE - 1); /* a range with no registration */
                continue;
            }
            const NvnRegEntry *e =
                &g_nvn_reg_tex[(pg - 1) * NVN_REG_PAGE + ((uint32_t)id & (NVN_REG_PAGE - 1))];
            uint8_t *dst = desc_slot(tp, id);
            DkImageView view;
            DkImageDescriptor d;
            if (!dst || __atomic_load_n(&e->slot, __ATOMIC_ACQUIRE) != t->slot ||
                __atomic_load_n(&e->generation, __ATOMIC_RELAXED) != t->generation) {
                continue;
            }
            o2n_spin_lock(&g_descriptor_lock);
            o2n_spin_lock(&g_desc_lock);
            bool put = desc_write_live(tp, id, dst) && h->gen == t->generation &&
                       __atomic_load_n(&e->slot, __ATOMIC_ACQUIRE) == t->slot &&
                       __atomic_load_n(&e->generation, __ATOMIC_RELAXED) == t->generation &&
                       o2n_nvn_view(t->slot, &e->view, &view);
            if (put) {
                desc_make(t, &e->view, &view, false, was, &d);
                put = o2n_memcmp(dst, &d, sizeof(d)) == 0 &&
                      o2n_nvn_view(t->slot, &e->view, &view);
            }
            if (put) {
                desc_make(t, &e->view, &view, false, n, &d);
                put = descriptor_address_ok(&d);
                if (put) {
                    o2n_memcpy(dst, &d, sizeof(d));
                    o2n_sd_note(&g_stale, (uint32_t)(e - g_nvn_reg_tex), h->pool,
                                tp->pool->slot, dst - (uint64_t)id * 32u, &d);
                }
            }
            o2n_spin_unlock(&g_desc_lock);
            if (put) {
                cache_flush(tp->pool, (uint64_t)tp->off + (uint64_t)id * 32, 32);
                descriptor_changed();
            }
            o2n_spin_unlock(&g_descriptor_lock);
        }
    }
    o2n_spin_unlock(&g_tex_pools_lock);
}

static void reg_publish(bool image, uint32_t id, uint8_t *dst, uint32_t slot,
                        uint32_t generation, const NvnView *v, uint32_t storage_slot)
{
    NvnRegEntry *e = reg_entry(image, id);
    if (e) {
        if (v) {
            o2n_memcpy(&e->view, v, sizeof(e->view));
        } else {
            o2n_memset(&e->view, 0, sizeof(e->view));
        }
        const NvnTexHost *h = nvn_tex_host(slot);
        o2n_sd_note(&g_stale,
                    image ? SD_IMAGES + (uint32_t)(e - g_nvn_reg_img)
                          : (uint32_t)(e - g_nvn_reg_tex),
                    h ? h->pool : 0, storage_slot, dst - (uint64_t)id * 32u, dst);
        e->address = (uintptr_t)dst;
        __atomic_store_n(&e->generation, generation, __ATOMIC_RELAXED);
        __atomic_store_n(&e->slot, slot, __ATOMIC_RELEASE);
    } else {
        uint32_t i = id & 1023u;
        g_reg_hint_address[image][i] = (uintptr_t)dst;
        __atomic_store_n(&g_reg_hint_id[image][i], id, __ATOMIC_RELAXED);
        __atomic_store_n(&g_reg_hint[image][i], (uint64_t)generation << 32 | slot,
                         __ATOMIC_RELEASE);
    }
}

static bool write_descriptor(uintptr_t owner, NvnPoolHost *storage, uint8_t *dst, uint32_t slot,
                             const NvnTexHost *h, const NvnView *v, bool image, uint32_t id,
                             DkImageView view)
{
    if (!dst || !h || !h->gpu || h->gpu == DK_GPU_ADDR_INVALID || !view.pImage) {
        return false;
    }
    DkImageDescriptor d;
    NvnTex tex = {.slot = slot, .format = h->format};
    desc_make(&tex, v, &view, image,
              image ? 0 : __atomic_load_n(&h->skip, __ATOMIC_ACQUIRE), &d);
    if (!descriptor_address_ok(&d)) {
        return false; /* Keep the pending placeholder. */
    }
    desc_claim_next(dst);
    o2n_memcpy(dst, &d, sizeof(d));
    reg_publish(image, id, dst, slot, h->gen, v, (uint32_t)(storage - g_nvn.pools) + 1);
    if (h->pool && h->pool <= NVN_MAX_POOLS &&
        (!reg_entry(image, id) ||
         (__atomic_load_n(&g_nvn_image_ids[(id & 0xffffu) / 32], __ATOMIC_RELAXED) >>
          (id % 32) & 1))) {
        nvn_pool_mixed(&g_nvn.pools[h->pool - 1]);
    }
    if (storage && (storage->flags & NVN_POOL_CPU_CACHED)) {
        dcache_flush(dst, 32);
    }
    if (h && h->pool && h->pool <= NVN_MAX_POOLS) {
        NvnPoolHost *pool = &g_nvn.pools[h->pool - 1];
        __atomic_add_fetch(&pool->descriptor_writes[image], 1, __ATOMIC_RELAXED);
    }
    descriptor_target(owner, dst, h);
    descriptor_changed();
    return true;
}

/* Detach one record at a time. No allocation, RPC or waits under the lock.
   Recheck physical storage as well as ownership for direct guest writes. */
O2nNvnPending *o2n_nvn_pending_take(const O2nRtHeal *h, bool refresh, unsigned *count,
                                     bool *deferred)
{
    o2n_spin_lock(&g_pending_lock);
    O2nNvnPending *d = o2n_nvn_pending_pop(&g_pending, h);
    if (refresh && h && count && d && d->key.address &&
        d->key.pool && d->key.pool <= NVN_MAX_POOLS) {
        NvnPoolHost *p = &g_nvn.pools[d->key.pool - 1];
        uint8_t *dst = (uint8_t *)d->key.address;
        DkImageView view;
        o2n_spin_lock(&g_descriptor_lock);
        NvnTexHost *tex = nvn_tex_host(h->slot);
        bool owned = p->used && g_raw_serial[d->key.pool] == d->key.serial &&
                     o2n_rt_storage(&d->key, p->serial, (uintptr_t)p->cpu, p->size) &&
                     o2n_nvn_claim_matches(d->owner_claim, *desc_claim((void *)d->key.owner)) &&
                     o2n_nvn_claim_matches(d->claim, *desc_claim(dst)) &&
                     !o2n_memcmp(dst, &g_nvn_dummy_tex, 32) && tex && tex->used &&
                     !tex->fini && tex->gen == h->gen;
        if (owned) {
            o2n_spin_lock(&g_desc_lock);
            bool put = o2n_nvn_view(h->slot, &d->view, &view) &&
                       write_descriptor(d->key.owner, p, dst, h->slot, tex, &d->view,
                                        d->image, d->id, view);
            o2n_spin_unlock(&g_desc_lock);
            if (put) {
                ++*count;
            } else {
                d->next = g_pending;
                __atomic_store_n(&g_pending, d, __ATOMIC_RELEASE);
                if (deferred) {
                    *deferred = true;
                }
                d = NULL;
            }
        }
        o2n_spin_unlock(&g_descriptor_lock);
    }
    o2n_spin_unlock(&g_pending_lock);
    return d;
}

/* Caller holds g_descriptor_lock and has revalidated the destination. Both
   registration paths share one TIC, including pending-image repair. */
static void placeholder_locked(const NvnDescPool *tp, int id, uint8_t *dst, bool image)
{
    desc_claim_next(dst);
    if (g_nvn_dummy_ok) {
        o2n_memcpy(dst, &g_nvn_dummy_tex, 32);
    } else {
        o2n_memset(dst, 0, 32);
    }
    cache_flush(tp->pool, (uint64_t)tp->off + (uint64_t)id * 32, 32);
    o2n_spin_lock(&g_desc_lock);
    reg_clear(image, (uint32_t)id, dst);
    o2n_spin_unlock(&g_desc_lock);
    descriptor_target((uintptr_t)tp, dst, NULL);
    descriptor_changed();
}

/* Replay saw a cleared descriptor. Recheck ownership and contents under
   the same locks as registration. Leave pending rt_heal records intact. */
bool o2n_nvn_restore_tic(uint32_t slot, uint32_t serial, uint32_t id, const uint32_t *tic)
{
    if (!g_nvn_dummy_ok || !slot || slot > NVN_MAX_POOLS || !serial || !tic) {
        return false;
    }
    bool restored = false;
    o2n_spin_lock(&g_descriptor_lock);
    NvnPoolHost *p = &g_nvn.pools[slot - 1];
    uintptr_t base = (uintptr_t)p->cpu, address = (uintptr_t)tic;
    if (p->used && p->serial == serial && g_raw_serial[slot] == serial && base &&
        p->size >= 32 && address >= base && address - base <= p->size - 32 &&
        o2n_nvn_tic_empty(tic)) {
        desc_claim_next(tic);
        o2n_memcpy((void *)tic, &g_nvn_dummy_tex, 32);
        if (p->flags & NVN_POOL_CPU_CACHED) {
            dcache_flush((void *)tic, 32);
        }
        descriptor_changed();
        restored = true;
    }
    o2n_spin_unlock(&g_descriptor_lock);
    if (restored) {
        ONCE("NVN: restored cleared texture descriptor %u in pool %u", id, slot);
    }
    return restored;
}

static void register_tex(const NvnDescPool *tp, int id, const NvnTex *t, const NvnView *v,
                         bool image)
{
    uint8_t *dst = desc_slot(tp, id);
    if (!dst) {
        ONCE("NVN: texture registration %d outside its pool", id);
        return;
    }
    const NvnTexHost *h = t && t->magic == NVN_TEX_MAGIC ? nvn_tex_host(t->slot) : NULL;
    if (!h || !__atomic_load_n(&h->used, __ATOMIC_ACQUIRE) || h->gen != t->generation || h->fini) {
        pending_forget(NULL, dst, 0, 0);
        o2n_spin_lock(&g_descriptor_lock);
        if (desc_write_live(tp, id, dst)) {
            placeholder_locked(tp, id, dst, image);
        }
        o2n_spin_unlock(&g_descriptor_lock);
        return;
    }
    tiled_use(t);
    bool ready = !__atomic_load_n(&h->pending_raw_swap, __ATOMIC_ACQUIRE) &&
                 !(image && h->hw_compressed);
    if (image && h->hw_compressed) {
        ONCE("NVN: storage descriptor for compressed target; disable gpu_compression");
    }
    uint64_t claim = 0, owner_claim = 0;
    if (ready && __atomic_load_n(&h->disp_slim, __ATOMIC_ACQUIRE)) {
        NvnCall c = {.op = NC_TEX_PROMOTE, .a = {t->slot, 0, t->generation}};
        ready = rpc(&c) == 0;
    }
    pending_forget(NULL, dst, 0, 0);
    DkImageView view;
    if (!ready || !o2n_nvn_view(t->slot, v, &view) || !h->gpu || h->gpu == DK_GPU_ADDR_INVALID) {
        if (!g_nvn_dummy_ok) {
            o2n_spin_lock(&g_descriptor_lock);
            if (desc_write_live(tp, id, dst)) {
                placeholder_locked(tp, id, dst, image);
            }
            o2n_spin_unlock(&g_descriptor_lock);
            return;
        }
        ONCE("NVN: texture %u has no image (format 0x%x); registering a white placeholder",
             t->slot, t->format);
        o2n_spin_lock(&g_descriptor_lock);
        if (!desc_write_live(tp, id, dst)) {
            o2n_spin_unlock(&g_descriptor_lock);
            return;
        }
        placeholder_locked(tp, id, dst, image);
        claim = *desc_claim(dst);
        owner_claim = *desc_claim(tp);
        NvnPoolHost *p = pool_host(tp->pool);
        if (!p || !ready || h->gen != t->generation) {
            o2n_spin_unlock(&g_descriptor_lock);
            return;
        }
        if (!o2n_rt_degraded(g_failed_tex, t->slot) &&
            !__atomic_load_n(&h->ok, __ATOMIC_ACQUIRE)) {
            o2n_spin_unlock(&g_descriptor_lock);
            return;
        }
        /* Serialize failed registrations with image publication. The service
           can already have healed it while this request was queued. */
        O2nNvnPending d = {
            .key = {(uintptr_t)tp, (uintptr_t)dst, t->slot, h->gen, tp->pool->slot, p->serial},
            .id = (uint32_t)id,
            .claim = claim,
            .owner_claim = owner_claim,
            .image = image,
        };
        if (v) {
            o2n_memcpy(&d.view, v, sizeof(d.view));
        }
        o2n_spin_unlock(&g_descriptor_lock);
        NvnCall c = {.op = NC_TEX_PROMOTE, .a = {t->slot}, .p = {&d}};
        if (rpc(&c) != 0) {
            return;
        }
        if (!c.a[1] || !o2n_nvn_view(t->slot, v, &view)) {
            return;
        }
    }
    DkImageDescriptor d;
    NvnRegEntry *e = reg_entry(image, (uint32_t)id);
    o2n_spin_lock(&g_descriptor_lock);
    if (!desc_write_live(tp, id, dst) ||
        (claim && (*desc_claim(dst) != claim || *desc_claim(tp) != owner_claim))) {
        o2n_spin_unlock(&g_descriptor_lock);
        return;
    }
    if (h->gen != t->generation || !h->used || h->fini || !o2n_nvn_view(t->slot, v, &view) ||
        !h->gpu || h->gpu == DK_GPU_ADDR_INVALID) {
        placeholder_locked(tp, id, dst, image);
        o2n_spin_unlock(&g_descriptor_lock);
        return;
    }
    o2n_spin_lock(&g_desc_lock);
    desc_make(t, v, &view, image, h && !image ? __atomic_load_n(&h->skip, __ATOMIC_ACQUIRE) : 0,
              &d);
    if (!descriptor_address_ok(&d)) {
        o2n_spin_unlock(&g_desc_lock);
        placeholder_locked(tp, id, dst, image);
        o2n_spin_unlock(&g_descriptor_lock);
        return;
    }
    desc_claim_next(dst);
    o2n_memcpy(dst, &d, sizeof(d));
    reg_publish(image, (uint32_t)id, dst, t->slot, t->generation, v, tp->pool->slot);
    if (!e || (__atomic_load_n(&g_nvn_image_ids[(id & 0xFFFF) / 32], __ATOMIC_RELAXED) >>
                   ((uint32_t)id % 32) & 1)) {
        nvn_pool_mixed(pool_host(t->pool)); /* an image handle may name it */
    }
    o2n_spin_unlock(&g_desc_lock);
    cache_flush(tp->pool, (uint64_t)tp->off + (uint64_t)id * 32, 32);
    descriptor_changed();
    if (h && h->pool && h->pool <= NVN_MAX_POOLS) {
        __atomic_add_fetch(&g_nvn.pools[h->pool - 1].descriptor_writes[image], 1, __ATOMIC_RELAXED);
    }
    descriptor_target((uintptr_t)tp, dst, h);
    o2n_spin_unlock(&g_descriptor_lock);
    if (t->has_layout) {
        pkg_register(t->slot);
    }
}

static void nvnTexturePoolRegisterTexture(const NvnDescPool *tp, int id, const NvnTex *t,
                                          const NvnView *v)
{
    FIRST("nvnTexturePoolRegisterTexture");
    register_tex(tp, id, t, v, false);
}

volatile uint32_t g_nvn_first_image;
uint32_t g_nvn_image_ids[(1u << 16) / 32];

static void nvnTexturePoolRegisterImage(const NvnDescPool *tp, int id, const NvnTex *t,
                                        const NvnView *v)
{
    FIRST("nvnTexturePoolRegisterImage");
    if (!g_nvn_first_image) {
        __atomic_store_n(&g_nvn_first_image, 1, __ATOMIC_RELEASE);
        o2n_nvn_rx_first_image();
    }
    const NvnTexHost *h = t && t->magic == NVN_TEX_MAGIC ? nvn_tex_host(t->slot) : NULL;
    if (h && h->pool) {
        nvn_pool_mixed(&g_nvn.pools[h->pool - 1]);
    }
    register_tex(tp, id, t, v, true);
}

static bool nvnSamplerPoolInitialize(NvnDescPool *sp, const NvnPool *p, int64_t off, int n)
{
    FIRST("nvnSamplerPoolInitialize");
    NvnPoolHost *h = pool_host(p);
    if (!sp || !h || !desc_range(p, off, n)) {
        return false;
    }
    note_shader_pool_data(p);
    ensure_device();
    sp->pool = p;
    sp->off = off;
    sp->n = n;
    sp->pool_serial = h->serial;
    __atomic_store_n(&h->descriptors, true, __ATOMIC_RELEASE);
    fill_reserved(sp, &g_nvn_dummy_samp);
    descriptor_changed();
    return true;
}

#define SAMPLER_CACHE_SIZE 256u
_Static_assert(sizeof(DkSamplerDescriptor) == 32, "TSC descriptor size");
static struct {
    NvnSamplerParams params;
    DkSamplerDescriptor descriptor;
    uint32_t cap;
    bool used;
} g_sampler_cache[SAMPLER_CACHE_SIZE];
static O2nSpin g_sampler_cache_lock = O2N_SPIN_INIT;

static bool sampler_cached(const NvnSamplerParams *input, DkSamplerDescriptor *out)
{
    if (!input || !out) {
        return false;
    }
    NvnSamplerParams params, p;
    o2n_memcpy(&params, input, sizeof(params));
    o2n_memcpy(&p, &params, sizeof(p));
    p.min_filter = p.min_filter < 5 ? p.min_filter : 5;
    p.mag_filter = p.mag_filter != 0;
    p.wrap_s &= 7;
    p.wrap_t &= 7;
    p.wrap_r &= 7;
    p.compare_mode = p.compare_mode != 0;
    p.compare_func = p.compare_func >= 1 && p.compare_func <= 8 ? p.compare_func : DkCompareOp_Less;
    p.reduction = p.reduction <= 2 ? p.reduction : 0;
    p.aniso = p.aniso < 1.0f ? 1.0f : p.aniso;
    uint32_t cap = __atomic_load_n(&g_nvn_sampler_aniso_cap, __ATOMIC_ACQUIRE);
    if (cap && p.aniso > (float)cap) {
        p.aniso = (float)cap;
    }
    uint32_t hash = cap;
    const uint8_t *bytes = (const uint8_t *)&p;
    for (size_t i = 0; i < sizeof(p); i++) {
        hash = (hash ^ bytes[i]) * 16777619u;
    }
    unsigned i = (hash ^ (hash >> 16)) % SAMPLER_CACHE_SIZE;
    o2n_spin_lock(&g_sampler_cache_lock);
    bool hit = g_sampler_cache[i].used && g_sampler_cache[i].cap == cap &&
               !o2n_memcmp(&g_sampler_cache[i].params, &p, sizeof(p));
    if (hit) {
        o2n_memcpy(out, &g_sampler_cache[i].descriptor, sizeof(*out));
    }
    o2n_spin_unlock(&g_sampler_cache_lock);
    if (hit) {
        return true;
    }
    NvnCall c = {.op = NC_SAMPLER_DESC, .a = {cap}, .p = {&params}, .out = {out}};
    if (rpc(&c) != 0) {
        return false;
    }
    if (cap == __atomic_load_n(&g_nvn_sampler_aniso_cap, __ATOMIC_ACQUIRE)) {
        o2n_spin_lock(&g_sampler_cache_lock);
        o2n_memcpy(&g_sampler_cache[i].params, &p, sizeof(p));
        o2n_memcpy(&g_sampler_cache[i].descriptor, out, sizeof(*out));
        g_sampler_cache[i].cap = cap;
        g_sampler_cache[i].used = true;
        o2n_spin_unlock(&g_sampler_cache_lock);
    }
    return true;
}

static void register_params(const NvnDescPool *sp, int id, const NvnSamplerParams *pp)
{
    uint8_t *dst = desc_slot(sp, id);
    if (!dst || !pp) {
        ONCE("NVN: sampler registration %d outside its pool or missing parameters", id);
        return;
    }
    const NvnPool *pool = sp->pool;
    const NvnPoolHost *h = pool_host(pool);
    if (!h) {
        return;
    }
    uint32_t serial = h->serial;
    uint32_t slot = pool->slot;
    DkSamplerDescriptor d;
    if (!sampler_cached(pp, &d)) {
        return;
    }
    pending_forget(NULL, dst, 0, 0);
    o2n_spin_lock(&g_descriptor_lock);
    if (slot && slot <= NVN_MAX_POOLS && g_raw_serial[slot] == serial &&
        sp->pool == pool && desc_slot(sp, id) == dst) {
        desc_claim_next(dst);
        o2n_memcpy(dst, &d, sizeof(d));
        cache_flush(pool, (uint64_t)sp->off + (uint64_t)id * 32, 32);
        descriptor_changed();
    }
    o2n_spin_unlock(&g_descriptor_lock);
}

static void nvnSamplerPoolRegisterSampler(const NvnDescPool *sp, int id, const NvnSampler *s)
{
    FIRST("nvnSamplerPoolRegisterSampler");
    register_params(sp, id, s ? &s->p : NULL);
}

static void nvnSamplerPoolRegisterSamplerBuilder(const NvnDescPool *sp, int id,
                                                 const NvnSamplerBuilder *b)
{
    FIRST("nvnSamplerPoolRegisterSamplerBuilder");
    register_params(sp, id, b ? &b->p : NULL);
}

/* --- samplers ------------------------------------------------------------------------- */

static void nvnSamplerBuilderSetDevice(NvnSamplerBuilder *b, void *d)
{
    b->dev = d;
}

static void nvnSamplerBuilderSetMinMagFilter(NvnSamplerBuilder *b, int mi, int ma)
{
    b->p.min_filter = (uint8_t)mi;
    b->p.mag_filter = (uint8_t)ma;
}

static void nvnSamplerBuilderSetWrapMode(NvnSamplerBuilder *b, int s, int t, int r)
{
    b->p.wrap_s = (uint8_t)s;
    b->p.wrap_t = (uint8_t)t;
    b->p.wrap_r = (uint8_t)r;
}

static void nvnSamplerBuilderSetLodClamp(NvnSamplerBuilder *b, float lo, float hi)
{
    b->p.lod_min = lo;
    b->p.lod_max = hi;
}

static void nvnSamplerBuilderSetLodBias(NvnSamplerBuilder *b, float v)
{
    b->p.lod_bias = v;
}

static void nvnSamplerBuilderSetCompare(NvnSamplerBuilder *b, int m, int f)
{
    b->p.compare_mode = (uint8_t)m;
    b->p.compare_func = (uint8_t)f;
}

static void nvnSamplerBuilderSetBorderColor(NvnSamplerBuilder *b, const float *c)
{
    for (int i = 0; i < 4; i++) {
        b->p.border[i] = c[i];
    }
}

static void nvnSamplerBuilderSetMaxAnisotropy(NvnSamplerBuilder *b, float v)
{
    b->p.aniso = v;
}

static void nvnSamplerBuilderSetReductionFilter(NvnSamplerBuilder *b, int r)
{
    b->p.reduction = (uint8_t)r;
}

static bool nvnSamplerInitialize(NvnSampler *s, const NvnSamplerBuilder *b)
{
    FIRST("nvnSamplerInitialize");
    s->magic = NVN_SAMPLER_MAGIC;
    s->zero = 0;
    o2n_memcpy(&s->p, &b->p, sizeof(s->p));
    return true;
}

static void nvnSamplerFinalize(NvnSampler *s)
{
    s->magic = 0;
}

/* --- programs ---------------------------------------------------------------------------- */

static bool nvnProgramInitialize(NvnProg *p, void *d)
{
    (void)d;
    FIRST("nvnProgramInitialize");
    if (!p) {
        return false;
    }
    o2n_memset(p, 0, sizeof(*p));
    p->magic = NVN_PROG_MAGIC;
    return true;
}

uint64_t o2n_nvn_program_identity(void)
{
    static uint64_t next;
    return __atomic_add_fetch(&next, 1, __ATOMIC_RELAXED);
}

static uint32_t take_prog_slot(void)
{
    o2n_spin_lock(&g_nvn.lock);
    for (uint32_t b = 0; b < NVN_PROG_BLOCKS; b++) {
        NvnProgHost *blk = __atomic_load_n(&g_nvn.prog[b], __ATOMIC_ACQUIRE);
        if (!blk) {
            o2n_spin_unlock(&g_nvn.lock);
            /* A new block of the table: made on the service thread. */
            NvnCall c = {.op = NC_PROG_BLOCK, .a = {b}};
            rpc(&c);
            o2n_spin_lock(&g_nvn.lock);
            blk = __atomic_load_n(&g_nvn.prog[b], __ATOMIC_ACQUIRE);
            if (!blk) {
                break;
            }
        }
        for (uint32_t i = 0; i < NVN_PROG_BLOCK; i++) {
            if (!__atomic_load_n(&blk[i].used, __ATOMIC_ACQUIRE)) {
                __atomic_store_n(&blk[i].used, 2, __ATOMIC_RELAXED);
                __atomic_store_n(&blk[i].max_scratch, 0, __ATOMIC_RELAXED);
                const size_t reset = offsetof(NvnProgHost, n);
                o2n_memset((uint8_t *)&blk[i] + reset, 0, sizeof(blk[i]) - reset);
                o2n_spin_unlock(&g_nvn.lock);
                return b * NVN_PROG_BLOCK + i + 1;
            }
        }
    }
    o2n_spin_unlock(&g_nvn.lock);
    return 0;
}

/* Shader keys by where the code was and its control header. The code of a
   keyed shader may be given back (NC_SHADER_SEEN: the runtime runs its own
   translated shaders), so setting the same shader again must take the key
   from here instead of hashing what is there now. Only shaders that made it
   into this table are reported as seen. */
#define SHADER_CACHE_BITS 16
#define SHADER_CACHE_PROBES 32
static struct {
    O2nShaderCacheEntry id;
    uint64_t same;
    bool pre;
    uint32_t cpu_next;
} g_shader_cache[1u << SHADER_CACHE_BITS];
static uint32_t g_shader_cpu_index[1u << SHADER_CACHE_BITS];
static O2nSpin g_shader_cache_lock = O2N_SPIN_INIT;
static uint32_t g_shader_cache_used, g_shader_cache_full;

void o2n_nvn_shader_cache_stats(uint32_t *used, uint32_t *full)
{
    *used = __atomic_load_n(&g_shader_cache_used, __ATOMIC_RELAXED);
    *full = __atomic_load_n(&g_shader_cache_full, __ATOMIC_RELAXED);
}

/* Stable primary indices preserve the original lowest-slot lookup when
   different keys for an address share the same control header. Lock held. */
static uint32_t shader_cpu_bucket(uint64_t cpu, uint32_t ncode, uint64_t same)
{
    uint64_t h = (cpu ^ (cpu >> 27) ^ same ^ ncode) * 0x9e3779b97f4a7c15ull;
    return (uint32_t)(h >> (64 - SHADER_CACHE_BITS));
}

static void shader_cpu_link(uint32_t i, bool add)
{
    const O2nShaderCacheEntry *e = &g_shader_cache[i].id;
    if (!e->cpu || !e->serial) {
        return;
    }
    uint32_t *link = &g_shader_cpu_index[shader_cpu_bucket(e->cpu, e->ncode,
                                                         g_shader_cache[i].same)];
    uint32_t previous = 0;
    while (*link > previous && *link < i + 1) {
        previous = *link;
        link = &g_shader_cache[*link - 1].cpu_next;
    }
    if (add) {
        g_shader_cache[i].cpu_next = *link;
        *link = i + 1;
    } else if (*link == i + 1) {
        *link = g_shader_cache[i].cpu_next;
        g_shader_cache[i].cpu_next = 0;
    }
}

/* Looks (data, ncode, head) up; inserts key (and cpu) if insert and it is
   missing. True if found (*key set) or inserted. */
static bool shader_cache(uint64_t data, uint32_t ncode, uint64_t head, uint64_t *key, uint32_t serial,
                         unsigned insert, uint64_t cpu, uint64_t same, bool *pre)
{
    uint64_t h = (data ^ head ^ ncode ^ serial) * 0x9e3779b97f4a7c15ull;
    uint32_t mask = (1u << SHADER_CACHE_BITS) - 1, i = (uint32_t)(h >> 40) & mask;
    bool done = false;
    o2n_spin_lock(&g_shader_cache_lock);
    for (uint32_t n = 0; n < SHADER_CACHE_PROBES && !done; n++, i = (i + 1) & mask) {
        O2nShaderCacheEntry *e = &g_shader_cache[i].id;
        if (o2n_shader_matches(e, data, ncode, head, serial)) {
            if (insert) {
                if (e->cpu != cpu || g_shader_cache[i].same != same) {
                    shader_cpu_link(i, false);
                    e->cpu = cpu;
                    g_shader_cache[i].same = same;
                    shader_cpu_link(i, true);
                }
                e->key = *key;
            } else {
                *key = e->key;
                if (pre && g_shader_cache[i].pre) {
                    g_shader_cache[i].pre = false;
                    *pre = true;
                }
            }
            done = true;
        } else if (!e->serial) {
            if (insert) {
                e->data = data;
                e->ncode = ncode;
                e->head = head;
                e->key = *key;
                e->cpu = cpu;
                e->serial = serial;
                g_shader_cache[i].same = same;
                g_shader_cache[i].pre = insert == 2;
                shader_cpu_link(i, true);
                __atomic_add_fetch(&g_shader_cache_used, 1, __ATOMIC_RELAXED);
                done = true;
            }
            break;
        }
    }
    if (insert && !done) {
        __atomic_add_fetch(&g_shader_cache_full, 1, __ATOMIC_RELAXED);
    }
    o2n_spin_unlock(&g_shader_cache_lock);
    return done;
}

/* The key of code given back at cpu (an entry that kept its CPU address): a
   pool made again over the same memory names it by a new GPU address, and an
   archive's variants of one shader share its code, their control sections
   differing only in bytes 0x20..0x2f (an ID). Nothing wrote the code since, so
   it is that entry's code: same compares the control without the ID. */
static bool shader_cache_by_cpu(uint64_t cpu, uint32_t ncode, uint64_t same, uint64_t *key)
{
    if (!cpu || !key) {
        return false;
    }
    bool found = false;
    o2n_spin_lock(&g_shader_cache_lock);
    uint32_t previous = 0;
    for (uint32_t link = g_shader_cpu_index[shader_cpu_bucket(cpu, ncode, same)];
         link > previous && link <= (1u << SHADER_CACHE_BITS) && !found;
         link = g_shader_cache[link - 1].cpu_next) {
        uint32_t i = link - 1;
        previous = link;
        const O2nShaderCacheEntry *e = &g_shader_cache[i].id;
        if (e->serial && e->cpu == cpu && e->ncode == ncode && g_shader_cache[i].same == same) {
            *key = e->key;
            found = true;
        }
    }
    o2n_spin_unlock(&g_shader_cache_lock);
    return found;
}

/* The first 8 bytes of SHA-256 over head (0x48 bytes) and code. */
static uint64_t key_of(const uint8_t *head, const uint8_t *code, uint32_t ncode)
{
    O2nSha256 h;
    o2n_sha256_init(&h);
    o2n_sha256_update(&h, head, 0x48);
    o2n_sha256_update(&h, code, ncode);
    uint8_t md[32];
    o2n_sha256_final(&h, md);
    uint64_t k = 0;
    for (int i = 0; i < 8; i++) {
        k = k << 8 | md[i];
    }
    return k;
}

/* The key of the shader whose code is at code (ncode bytes, its own constants
   from c1a on) and whose control section is head (ctl_hashes; hh its hash):
   from the placeholder in the code's place (o2n/nvn_pack.h), else hashed. */
static uint64_t code_key(const uint8_t *head, uint64_t hh, const uint8_t *code, uint32_t ncode,
                         uint32_t c1a)
{
    uint64_t k = 0;
    int r = o2n_placeholder_key(code, c1a < ncode ? c1a : ncode, hh, &k);
    if (r > 0) {
        NOTE_ONCE("NVN: the game data has placeholders for its shaders (first: %016lx)",
                  (unsigned long)k);
        return k;
    }
    if (r < 0) {
        ONCE("NVN: a shader's placeholder in the game data does not name it (control section "
             "hash 0x%lx)", (unsigned long)hh);
    }
    return key_of(head, code, ncode);
}

/* The key cache's two hashes of a control section: of its first 0x48 bytes
   (0x30..0x33 as zero, *head the bytes hashed) and of them without the
   variant ID (0x20..0x2f). */
static void ctl_hashes(const uint8_t *ctl, uint8_t head[0x48], uint64_t *hh, uint64_t *same)
{
    uint8_t idless[0x48];
    o2n_shader_head(head, ctl);
    o2n_memcpy(idless, head, sizeof(idless));
    o2n_memset(idless + 0x20, 0, 0x10);
    *hh = o2n_nvn_control_hash(head, 0x48);
    *same = o2n_nvn_control_hash(idless, sizeof(idless));
}

static uint64_t rd64(const uint8_t *p)
{
    uint64_t v;
    o2n_memcpy(&v, p, 8);
    return v;
}

static uint32_t rd32(const uint8_t *p)
{
    uint32_t v;
    o2n_memcpy(&v, p, 4);
    return v;
}

/* Shader code is given back where keyed code fills a chunk of its pool
   (NC_SHADER_SEEN), but most shaders in a game's files are never set, so most
   code would stay. A code pool may be one BNSH file's code section (section 4
   of its relocation table, the pool's exact size). So at the first shader
   keyed in a pool, its file is looked for before that shader's control
   section: the nearest BNSH header on a mapped, readable 4 KiB page (files
   load 4 KiB aligned). If one of its stage records names that control section,
   every other shader of the file whose code lies in the pool is keyed now and
   handed to the service thread (its constants kept, its code given back).
   Anything else changes nothing. */
#define PREKEY_BACK (16ull << 20)
static uint32_t g_prekey_pools, g_prekey_missed;

/* A pointer field of a BNSH file as an offset into it: stored as one, an
   address once the game relocated the file (nn::util: every field read here
   is in the file's relocation table). ~0 if it points elsewhere. */
static uint64_t bn_off(uint64_t fa, uint64_t fsz, uint64_t v)
{
    return v < fsz ? v : v - fa < fsz ? v - fa : ~0ull;
}

static bool bn_in(uint64_t off, uint64_t n, uint64_t fsz)
{
    return off <= fsz && n <= fsz - off;
}

/* Whether [a, a + n) can be read: readable now (svcQueryMemory), or lazy
   memory not mapped yet (a read maps it). A chunk counted as mapped may
   still not be readable: another pool's memory the CPU may not touch. */
static bool prekey_readable(const O2nCommit *c, uint64_t a, uint64_t n)
{
    uint64_t ch = 1ull << c->shift;
    for (uint64_t p = a & ~0xfffull; p < a + n;) {
        MemoryInfo mi;
        u32 pi;
        if (!o2n_commit_inside(c, p) || R_FAILED(svcQueryMemory(&mi, &pi, p)) ||
            mi.addr + mi.size <= p) {
            return false;
        }
        uint64_t next = mi.addr + mi.size;
        for (uint64_t q = p; !(mi.perm & Perm_R) && q < next && q < a + n;
             q = (q & ~(ch - 1)) + ch) {
            if (o2n_commit_mapped(c, q)) {
                return false;
            }
        }
        p = next;
    }
    return true;
}

/* The BNSH file holding the control section at ctl: its start and size,
   NULL if none (see above). *hdr: the header found, valid or not. */
static const uint8_t *prekey_file(const O2nCommit *c, uint64_t ctl, uint64_t *fsz,
                                  uint64_t *hdr)
{
    uint64_t rlo = 0, rhi = 0;
    bool rok = false;
    for (uint64_t b = ctl & ~0xfffull; ctl - b <= PREKEY_BACK && o2n_commit_inside(c, b);
         b -= 0x1000) {
        const uint8_t *p = (const uint8_t *)(uintptr_t)b;
        if (!o2n_commit_mapped(c, b)) {
            continue;
        }
        if (b < rlo || b >= rhi) {
            MemoryInfo mi;
            u32 pi;
            if (R_FAILED(svcQueryMemory(&mi, &pi, b))) {
                return NULL;
            }
            rlo = mi.addr;
            rhi = mi.addr + mi.size;
            rok = mi.perm & Perm_R;
        }
        if (rok && !memcmp(p, "BNSH\0\0\0\0", 8) && !memcmp(p + 0x60, "grsc", 4)) {
            *hdr = b;
            *fsz = rd32(p + 0x1c);
            return *fsz > ctl + 0x48 - b && *fsz < (1ull << 31) && prekey_readable(c, b, *fsz)
                       ? p
                       : NULL;
        }
    }
    return NULL;
}

static void code_pool_prekey(uint32_t slot, uint32_t serial, uint64_t cpu, const uint8_t *ctl)
{
    NvnPoolHost *h = &g_nvn.pools[slot - 1];
    if (!nvn_shader_giveback(h) || h->serial != serial ||
        __atomic_load_n(&h->state, __ATOMIC_ACQUIRE) != 1 ||
        __atomic_exchange_n(&h->prekeyed, 1, __ATOMIC_ACQ_REL)) {
        return;
    }
    const O2nCommit *c = &g_o2n_commit;
    uint64_t cta = (uint64_t)(uintptr_t)ctl, hdr = 0;
    uint64_t lo = (uint64_t)(uintptr_t)h->cpu, fsz = 0;
    const uint8_t *f = prekey_file(c, cta, &fsz, &hdr);
    uint64_t fa = (uint64_t)(uintptr_t)f;
    uint32_t nvar = f ? rd32(f + 0x7c) : 0;
    uint64_t pvar = f ? bn_off(fa, fsz, rd64(f + 0x80)) : 0;
    const char *why = !hdr  ? "no BNSH header before its first shader's control section"
                      : !f ? "the BNSH header before its first shader's control section does "
                             "not cover it"
                           : NULL;
    if (f && (nvar > (1u << 20) || !bn_in(pvar, 0x40ull * nvar, fsz))) {
        why = "its BNSH file's variation table is not valid";
        f = NULL;
    }
    /* Two passes: the stage record of this shader (nothing is given back
       without it), then the keys, handed over in batches (no heap on game
       threads). A code pointer in the pool is the code (the file's code
       section placed there, in place or not); one into the file is a copy,
       found in the pool where this shader's code lies (delta) and keyed only
       where the pool holds the same bytes. */
    NvnPrekey v[64];
    uint32_t n = 0, keyed = 0, skipped = 0, recs = 0;
    uint64_t gave = 0, delta = 0;
    bool mine = false;
    for (int pass = 0; f && pass < 2 && (pass == 0 || mine); pass++) {
        for (uint32_t i = 0; i < nvar; i++) {
            if (!nvn_shader_giveback(h) || h->serial != serial) {
                return;
            }
            uint64_t prog = bn_off(fa, fsz, rd64(f + pvar + 0x40ull * i + 0x10));
            for (uint32_t st = 0; prog && bn_in(prog, 0x38, fsz) && st < 6; st++) {
                uint64_t sc = bn_off(fa, fsz, rd64(f + prog + 8 + 8 * st));
                if (!sc || !bn_in(sc, 0x20, fsz)) {
                    continue;
                }
                uint64_t pctl = bn_off(fa, fsz, rd64(f + sc + 8)), raw = rd64(f + sc + 0x10);
                uint64_t co = bn_off(fa, fsz, raw);
                uint64_t ca = raw - lo < h->size ? raw : co != ~0ull ? fa + co : 0;
                uint32_t ncode = rd32(f + sc + 0x18);
                bool in_file = ca && bn_in(ca - fa, ncode, fsz);
                const uint8_t *sctl = f + pctl;
                if (!bn_in(pctl, 0x48, fsz) || !ncode || !ca ||
                    !(in_file || bn_in(ca - lo, ncode, h->size)) ||
                    rd32(sctl) != 0x98761234u || rd32(sctl + 4) != 0xc9 ||
                    rd32(sctl + 0x44) != ncode) {
                    skipped += pass;
                    continue;
                }
                if (pass == 0) {
                    recs++;
                    if (sctl == ctl && !mine) {
                        mine = true;
                        delta = cpu - ca;
                    }
                    continue;
                }
                uint64_t scpu = ca + delta;
                const uint8_t *code = (const uint8_t *)(uintptr_t)scpu;
                if (!bn_in(scpu - lo, ncode, h->size) || (delta && !in_file)) {
                    skipped++;
                    continue;
                }
                /* Compute and geometry need the pack lookup to select a control
                   variant. Do not cache or retire their code speculatively. */
                if (st == 3 || st == 5) {
                    continue;
                }
                uint8_t head[0x48];
                uint64_t hh, same, k, data = h->gpu + (scpu - lo);
                ctl_hashes(sctl, head, &hh, &same);
                uint64_t legacy_hh = hh;
                if (rd32(sctl + 0x30) > 0x5a && bn_in(pctl, 0x5b, fsz)) {
                    uint64_t variant = o2n_shader_variant(sctl, 0x5b, true);
                    hh ^= variant;
                    same ^= variant;
                }
                if (shader_cache(data, ncode, hh, &k, serial, 0, 0, 0, NULL)) {
                    continue; /* keyed already (by the game, or another stage record) */
                }
                if (o2n_nvn_code_gone(scpu, ncode)) {
                    /* A variant of a shader keyed and given back (shader_key). */
                    if (!shader_cache_by_cpu(scpu, ncode, same, &k)) {
                        skipped++;
                        continue;
                    }
                } else if (delta && o2n_memcmp(code, (const void *)(uintptr_t)ca, ncode)) {
                    skipped++; /* not the file's code: left alone */
                    continue;
                } else {
                    k = code_key(head, legacy_hh, code, ncode, rd32(sctl + 0x40));
                }
                if (!shader_cache(data, ncode, hh, &k, serial, 2, scpu, same, NULL)) {
                    skipped++; /* the table is full: its code stays */
                    continue;
                }
                uint32_t c1a = rd32(sctl + 0x40);
                v[n++] = (NvnPrekey){scpu, ncode, c1a < ncode ? c1a : ncode, k};
                keyed++;
                if (n == sizeof(v) / sizeof(v[0])) {
                    NvnCall call = {.op = NC_SHADER_POOL, .a = {n, slot, 0, serial}, .p = {v}};
                    rpc(&call);
                    gave += call.a[2];
                    n = 0;
                }
            }
        }
    }
    if (n) {
        NvnCall call = {.op = NC_SHADER_POOL, .a = {n, slot, 0, serial}, .p = {v}};
        rpc(&call);
        gave += call.a[2];
    }
    uint32_t told = mine ? __atomic_fetch_add(&g_prekey_pools, 1, __ATOMIC_RELAXED)
                         : __atomic_fetch_add(&g_prekey_missed, 1, __ATOMIC_RELAXED);
    if (told < 8 || (told & (told - 1)) == 0) {
        if (mine) {
            O2N_INFO("NVN: shader code pool %u (%lu KiB): %u shaders of its BNSH file (%s) "
                     "keyed ahead (%u not), %lu KiB of code given back (%u pools so far)",
                     slot, (unsigned long)(h->size >> 10), keyed,
                     delta ? "a copy of its code" : "its code section", skipped,
                     (unsigned long)(gave >> 10), told + 1);
        } else {
            /* Where things were, for the next try: the control section,
               the header and the pool. */
            O2N_INFO("NVN: shader code pool %u (%lu KiB at 0x%lx): %s (control section at "
                     "0x%lx, %s lazy memory; header at 0x%lx; %u stage records; %u pools so "
                     "far); its code is given back only as shaders are set",
                     slot, (unsigned long)(h->size >> 10), (unsigned long)lo,
                     why ? why : "no stage record of its BNSH file names its first shader",
                     (unsigned long)cta, o2n_commit_inside(c, cta) ? "in" : "outside",
                     (unsigned long)hdr, recs, told + 1);
        }
    }
}

/* The shader key: SHA-256 of the control section's first 0x48 bytes (bytes
   0x30..0x33 as zero) and the code area (its length at control +0x44).
   *c1, *c1n: the CPU address and size of the shader's own constants (the
   c1 segment, code area offsets at control +0x40..+0x44), 0 if none. */
static bool shader_key(const NvnShaderData *sd, uint64_t *key, uint64_t *c1, uint32_t *c1n)
{
    *c1 = 0;
    *c1n = 0;
    const uint8_t *ctl = sd->control;
    if (!ctl) {
        return false;
    }
    uint32_t magic, ver, ncode;
    o2n_memcpy(&magic, ctl, 4);
    o2n_memcpy(&ver, ctl + 4, 4);
    o2n_memcpy(&ncode, ctl + 0x44, 4);
    if (magic != 0x98761234u || ver != 0xc9) {
        ONCE("NVN: a shader control section is not NVN2's (magic 0x%x, version 0x%x)", magic,
             ver);
        return false;
    }
    uint32_t slot = 0;
    uint64_t limit = __atomic_load_n(&g_nvn_failed_size, __ATOMIC_ACQUIRE);
    if (o2n_nvn_bad_buffer(sd->data, limit, O2N_BAD_SHADER)) {
        return false;
    }
    const uint8_t *code = ncode && ncode < (1u << 24)
                              ? shader_storage(sd->data, ncode, &slot)
                              : NULL;
    if (!code) {
        return false;
    }
    NvnPoolHost *pool = &g_nvn.pools[slot - 1];
    uint32_t serial = pool->serial;
    uint32_t c1a;
    o2n_memcpy(&c1a, ctl + 0x40, 4);
    c1a = c1a < ncode ? c1a : ncode;
    if (c1a < ncode) {
        *c1 = (uint64_t)(uintptr_t)(code + c1a);
        *c1n = ncode - c1a;
    }
    uint8_t head[0x48];
    uint64_t hh, same;
    ctl_hashes(ctl, head, &hh, &same);
    uint8_t control[0xbc];
    uint32_t len = rd32(ctl + 0x30);
    if (len > sizeof(control)) {
        len = sizeof(control);
    }
    if (len < sizeof(head) || !o2n_gate_readable((uintptr_t)ctl, len)) {
        len = sizeof(head);
    }
    o2n_memcpy(control, ctl, len);
    o2n_memcpy(control + 0x30, &len, sizeof(len));
    /* Include the extra fields before any cache hit, even with retired code. */
    uint64_t variant = o2n_shader_variant(control, len, true);
    hh ^= variant;
    same ^= variant;
    bool pre = false;
    if (shader_cache(sd->data, ncode, hh, key, serial, 0, 0, 0, &pre)) {
        if (pre) {
            /* Keyed ahead (code_pool_prekey), set for the first time: the
               prefetch NC_SHADER_SEEN would have asked for (constants kept
               already, code given back already). */
            NvnCall c = {.op = NC_SHADER_SEEN, .a = {0, 0, 0, *key, 0}};
            rpc(&c);
        }
        return true;
    }
    uint64_t cpu = (uint64_t)(uintptr_t)code;
    if (o2n_nvn_code_gone(cpu, ncode)) {
        /* Keyed before and given back since (shader_seen), now under another
           GPU address: its entry kept the CPU address. */
        if (shader_cache_by_cpu(cpu, ncode, same, key)) {
            (void)shader_cache(sd->data, ncode, hh, key, serial, true, cpu, same, NULL);
            return true;
        }
        static uint32_t gone_logged;
        if (__atomic_fetch_add(&gone_logged, 1, __ATOMIC_RELAXED) < 8) {
            O2N_ERR("NVN: shader code at 0x%lx (0x%x bytes) was given back after it was keyed and "
                    "no key is kept for it: this shader is left unkeyed",
                    (unsigned long)cpu, ncode);
        }
        return false;
    }
    /* Capture before yielding to the service. Never wait on another game
       thread for a scratch slot. Oversize or contended snapshots are taken
       by the service instead. */
    static struct {
        uint32_t busy;
        uint8_t bytes[128u << 10];
    } copies[2];
    unsigned i = 0;
    for (; i < O2N_ARRAY_SIZE(copies); i++) {
        if (ncode <= sizeof(copies[i].bytes) &&
            !__atomic_exchange_n(&copies[i].busy, 1, __ATOMIC_ACQUIRE)) {
            o2n_memcpy(copies[i].bytes, code, ncode);
            break;
        }
    }
    NvnCall c = {.op = NC_SHADER_SEEN,
                 .a = {cpu, ncode, c1a, sd->data, slot, serial},
                 .p = {ctl, i < O2N_ARRAY_SIZE(copies) ? copies[i].bytes : NULL, head, control}};
    uint32_t rc = rpc(&c);
    if (i < O2N_ARRAY_SIZE(copies)) {
        __atomic_store_n(&copies[i].busy, 0, __ATOMIC_RELEASE);
    }
    if (rc || !pool->used || pool->serial != serial) {
        return false;
    }
    *key = c.a[3];
    if (nvn_shader_giveback(pool) && o2n_nvn_may_drop(cpu)) {
        code_pool_prekey(slot, serial, cpu, ctl);
    }
    return true;
}

/* Publish only after the service has saved constants. No caller holds
   g_shader_cache_lock across the synchronous service call. */
bool o2n_nvn_publish_shader(const NvnCall *c, uint64_t key, bool may_drop)
{
    if (!c || !c->p[2]) {
        return false;
    }
    uint8_t head[0x48];
    uint64_t hh, same;
    ctl_hashes(c->p[2], head, &hh, &same);
    const uint8_t *control = c->p[3];
    uint64_t variant = o2n_shader_variant(control, rd32(control + 0x30), true);
    hh ^= variant;
    same ^= variant;
    return shader_cache(c->a[3], c->a[1], hh, &key, c->a[5], true,
                        may_drop ? c->a[0] : 0, same, NULL);
}


static void free_prog(NvnProg *p)
{
    if (p && p->magic == NVN_PROG_MAGIC && p->slot) {
        NvnCall c = {.op = NC_PROG_FREE, .a = {p->slot, p->identity}};
        rpc(&c);
        p->slot = 0;
        p->identity = 0;
    }
}

static bool nvnProgramSetShaders(NvnProg *p, int n, const NvnShaderData *sd)
{
    FIRST("nvnProgramSetShaders");
    if (!p || (n > 0 && !sd)) {
        return false;
    }
    if (n < 0 || n > NVN_STAGES) {
        O2N_ERR("NVN: nvnProgramSetShaders with %d stages", n);
        return false;
    }
    free_prog(p);
    uint32_t slot = take_prog_slot();
    if (!slot) {
        ONCE("NVN: program table full");
        return false;
    }
    NvnProgHost *h = nvn_prog_host(slot);
    if (!h) {
        return false;
    }
    uint64_t identity = o2n_nvn_program_identity();
    __atomic_store_n(&h->identity, identity, __ATOMIC_RELAXED);
    h->n = (uint32_t)n;
    for (int i = 0; i < n; i++) {
        h->keyed[i] = shader_key(&sd[i], &h->key[i], &h->c1[i], &h->c1n[i]);
        if (!h->keyed[i]) {
            /* Its draws are skipped: the first 8 and every power of two
               after, with the code address (a made-up shader code pool
               address names its pool). */
            static uint32_t unkeyed;
            uint32_t k = __atomic_add_fetch(&unkeyed, 1, __ATOMIC_RELAXED);
            if (k <= 8 || (k & (k - 1)) == 0) {
                uint64_t a = sd[i].data;
                bool named = a - NVN_SHADER_POOL_LO < NVN_SHADER_POOL_HI - NVN_SHADER_POOL_LO;
                O2N_ERR("NVN: shader %d of program %u could not be keyed (%u so far): code "
                        "address 0x%lx (%s %lu), control %s; its draws are skipped",
                        i, slot, k, (unsigned long)a,
                        named ? "made up, shader code pool" : "not made up; pools in use",
                        named ? (unsigned long)((a - (1ull << 40)) >> 32)
                              : (unsigned long)nvn_pools_top(),
                        sd[i].control ? "given" : "missing");
            }
        }
    }
    __atomic_add_fetch(&g_nvn.programs, 1, __ATOMIC_RELAXED);
    p->magic = NVN_PROG_MAGIC;
    p->slot = slot;
    p->nstage = (uint32_t)n;
    p->identity = identity;
    __atomic_store_n(&h->used, 1, __ATOMIC_RELEASE);
    if (__atomic_load_n(&g_nvn.programs, __ATOMIC_RELAXED) <= 4) {
        O2N_INFO("NVN: program %u: %d stage(s), first key %016lx", slot, n,
                 n && h->keyed[0] ? (unsigned long)h->key[0] : 0ul);
    }
    return true;
}

static void nvnProgramFinalize(NvnProg *p)
{
    if (p) {
        free_prog(p);
        p->magic = 0;
    }
}

/* --- windows ------------------------------------------------------------------------------ */

static void nvnWindowBuilderSetDefaults(NvnWinBuilder *b)
{
    FIRST("nvnWindowBuilderSetDefaults");
    void *dev = b->dev; /* games set the device before the defaults */
    o2n_memset(b, 0, sizeof(*b));
    b->dev = dev;
    b->interval = 1;
}

static void nvnWindowBuilderSetDevice(NvnWinBuilder *b, void *d)
{
    b->dev = d;
}

static void nvnWindowBuilderSetNativeWindow(NvnWinBuilder *b, void *w)
{
    b->native = w;
}

static void nvnWindowBuilderSetPresentInterval(NvnWinBuilder *b, int v)
{
    b->interval = v;
}

static void nvnWindowBuilderSetTextures(NvnWinBuilder *b, int n, const NvnTex *const *t)
{
    if (n > NVN_WINDOW_TEXTURES) {
        O2N_ERR("NVN: a window of %d textures; the first %d are used", n, NVN_WINDOW_TEXTURES);
        n = NVN_WINDOW_TEXTURES;
    }
    b->ntex = n;
    for (int i = 0; i < n; i++) {
        b->tex[i] = t[i];
    }
}

static bool nvnWindowInitialize(NvnWin *w, const NvnWinBuilder *b)
{
    FIRST("nvnWindowInitialize");
    o2n_memset(w, 0, sizeof(*w));
    ensure_device();
    uint32_t slot = take_slot(&g_nvn.wins[0].used, sizeof(NvnWinHost), NVN_MAX_WINDOWS);
    if (!slot) {
        O2N_ERR("NVN: more than %u windows", NVN_MAX_WINDOWS);
        return false;
    }
    NvnWinHost *h = &g_nvn.wins[slot - 1];
    h->ntex = b->ntex;
    h->next = 0;
    for (int i = 0; i < NVN_WINDOW_TEXTURES; i++) {
        __atomic_store_n(&h->present_seq[i], 0u, __ATOMIC_RELEASE);
    }
    o2n_memset(h->crop, 0, sizeof(h->crop)); /* none set: the whole texture */
    h->interval = b->interval;
    for (int i = 0; i < b->ntex; i++) {
        h->tex[i] = b->tex[i] && b->tex[i]->magic == NVN_TEX_MAGIC ? b->tex[i]->slot : 0;
    }
    NvnCall c = {.op = NC_WIN_INIT, .a = {slot}, .p = {b->native}};
    if (rpc(&c) != 0) {
        h->used = 0;
        return false;
    }
    w->magic = NVN_WIN_MAGIC;
    w->slot = slot;
    w->ntex = b->ntex;
    w->interval = b->interval;
    w->native = b->native;
    w->nactive = b->nactive > 0 && b->nactive <= b->ntex ? b->nactive : b->ntex;
    return true;
}

static void nvnWindowFinalize(NvnWin *w)
{
    FIRST("nvnWindowFinalize");
    if (w->magic != NVN_WIN_MAGIC) {
        return;
    }
    NvnCall c = {.op = NC_WIN_FINI, .a = {w->slot}};
    rpc(&c);
    w->magic = 0;
}

/* gpu_present_wait = game: the present whose run frees texture i of window
   h for the game, or 0 when it is free now. The console's window gives a
   texture back once the display shows the frame after it; here that is the
   run of the present after the texture's last present (a present runs once
   the display has a swapchain image free, so a game ahead of the display
   waits for it, and one the GPU holds back does not). At least the present
   the next one would wait for in present_room, so the game waits here and
   not inside its frame. With display, the present queued last: the game
   goes on with its next frame once this one is on its way to the display,
   not one frame earlier; but not after a present that should get frames
   made (o2n_fg_makes), whose pictures take images too. Only presents
   already queued count, so the wait always ends. *need: the present that
   copies the texture last, or the one returned (NvnPostEntry.need). */
static uint32_t acquire_wait_at(const NvnWinHost *h, int i, uint32_t *need)
{
    NvnPost *p = &g_nvn_post;
    *need = 0;
    if (!g_nvn_present_game || i < 0 || i >= NVN_WINDOW_TEXTURES ||
        !__atomic_load_n(&p->on, __ATOMIC_ACQUIRE)) {
        return 0;
    }
    uint32_t posted = __atomic_load_n(&p->presents_posted, __ATOMIC_ACQUIRE);
    const bool disp = __atomic_load_n(&g_nvn_present_display, __ATOMIC_RELAXED) &&
                      !__atomic_load_n(&p->presents_made, __ATOMIC_RELAXED);
    uint32_t at = disp ? posted : posted - (NVN_POST_PRESENTS_AHEAD - 1u);
    uint32_t last = __atomic_load_n(&h->present_seq[i], __ATOMIC_ACQUIRE);
    if (last && (int32_t)(last + 1u - at) > 0) {
        at = last + 1u;
    }
    if ((int32_t)(at - posted) > 0) {
        at = posted;
    }
    uint32_t run = __atomic_load_n(&p->presents_run, __ATOMIC_ACQUIRE);
    *need = disp ? last : at;
    return (int32_t)(run - at) >= 0 && !release_waits(at) ? 0 : at;
}

/* The game's window textures are free at once: the replay copies a presented
   texture to the swapchain in queue order, before later commands can write
   it. The sync is marked signalled; with gpu_present_wait = game or display,
   signalled once the present that frees the texture has run (acquire_wait_at):
   the game waits for the display where it would on the console (a game may pick
   its frame rate by its time between those waits). A present may then wait for a
   swapchain image while later work runs (nvn_dk.c, pending presents); queue
   and command buffer waits on the sync wait for that present (NC_QUEUE_WAIT,
   nvnCommandBufferWaitSync). */
static int nvnWindowAcquireTexture(NvnWin *w, NvnSync *s, int *idx)
{
    FIRST("nvnWindowAcquireTexture");
    if (w->magic != NVN_WIN_MAGIC || !idx) {
        return NVN_WINDOW_ACQUIRE_ERROR;
    }
    NvnWinHost *h = &g_nvn.wins[w->slot - 1];
    /* The first nactive textures rotate (nvnWindowSetNumActiveTextures). */
    int n = w->nactive > 0 && w->nactive < h->ntex ? w->nactive : h->ntex;
    int i = h->next < n ? h->next : 0;
    h->next = n ? (i + 1) % n : 0;
    *idx = i;
    uint32_t ss = sync_slot(s);
    ft_ev(FT_ACQUIRE, ss, 0);
    if (ss) {
        NvnSyncHost *sh = &g_nvn.syncs[ss - 1];
        uint32_t need, at = acquire_wait_at(h, i, &need);
        if (at) {
            __atomic_store_n(&sh->present_at, at, __ATOMIC_RELAXED);
            __atomic_store_n(&sh->state, 3, __ATOMIC_RELEASE);
            __atomic_store_n(&g_acq_need, need, __ATOMIC_RELEASE);
            __atomic_store_n(&g_acq_tls, tls_self(), __ATOMIC_RELEASE);
        } else {
            __atomic_store_n(&sh->state, 2, __ATOMIC_RELEASE);
        }
    }
    static bool acquire_done;
    if (!__atomic_exchange_n(&acquire_done, true, __ATOMIC_RELAXED)) {
        O2N_INFO("NVN: first nvnWindowAcquireTexture completed (idx %d)", i);
    }
    return NVN_WINDOW_ACQUIRE_SUCCESS;
}

static int nvnWindowGetPresentInterval(const NvnWin *w)
{
    return w->interval;
}

static void nvnWindowSetPresentInterval(NvnWin *w, int v)
{
    if (v != w->interval && w->interval > 0) {
        /* The frames before a change (NvnFeedStat's frame figures), newest
           first: the one that just ended, then those counted. */
        static uint32_t told;
        if (__atomic_fetch_add(&told, 1, __ATOMIC_RELAXED) < 48) {
            char line[160];
            size_t len = 0;
            line[0] = 0;
            const uint32_t n = g_fr.n < FR_LAST ? g_fr.n : FR_LAST;
            const bool ended = !g_fr.window && g_fr.was;
            for (uint32_t i = 0; i < n + ended && i < FR_LAST && len < sizeof(line); i++) {
                const uint64_t *l = g_fr.last[(g_fr.n - 1u - i + ended) % FR_LAST];
                const uint64_t a = (ended && !i ? g_fr.cpu : l[0]) / 100000u;
                const uint64_t b = (ended && !i ? g_fr.gpu : l[1]) / 100000u;
                len += (size_t)o2n_snprintf(line + len, sizeof(line) - len, " %lu.%lu/%lu.%lu",
                                            (unsigned long)(a / 10), (unsigned long)(a % 10),
                                            (unsigned long)(b / 10), (unsigned long)(b % 10));
            }
            O2N_INFO("NVN: the game set its present interval to %d (was %d); its last frames, "
                     "newest first, ms of its CPU part / to the GPU's end:%s",
                     v, w->interval, line[0] ? line : " none");
        }
    }
    w->interval = v;
    if (w->magic == NVN_WIN_MAGIC) {
        g_nvn.wins[w->slot - 1].interval = v;
    }
}

static void nvnWindowSetCrop(NvnWin *w, int x, int y, int ww, int hh)
{
    /* The first few, with the caller: where a title's picture size comes
       from (a render size patch starts there). */
    static uint32_t told;
    if (__atomic_fetch_add(&told, 1, __ATOMIC_RELAXED) < 4) {
        O2N_INFO("NVN: nvnWindowSetCrop(%d, %d, %dx%d) called from 0x%lx", x, y, ww, hh,
                 (unsigned long)(uintptr_t)__builtin_return_address(0));
    }
    w->crop[0] = x;
    w->crop[1] = y;
    w->crop[2] = ww;
    w->crop[3] = hh;
    if (w->magic == NVN_WIN_MAGIC) {
        NvnWinHost *h = &g_nvn.wins[w->slot - 1];
        h->crop[0] = x;
        h->crop[1] = y;
        h->crop[2] = ww;
        h->crop[3] = hh;
    }
}

/* --- the present gate (o2n/pgate.h) ----------------------------------------
 *
 * The game's present_gate instruction runs once at each frame's start on the
 * thread that presents. o2n_nvn_present_gate picks whether that frame is
 * shown, from k (frames per shown frame), which the service thread sets from
 * the shown frames' timing (nvn_dk.c). Submits that thread makes during a
 * frame that is not shown carry NVN_SUBMIT_UNSHOWN: their replay leaves out
 * the drawing (nvn_dk.c unshown_drops). */
uint32_t g_pg_k = 1;          /* frames per shown frame (service thread writes) */
uint32_t g_pg_kmax = O2N_PGATE_KMAX; /* the most the game's skip mode takes (boot) */
static bool g_pg_on;          /* game.ini has a present gate (boot) */
static uint32_t g_pg_seen;    /* a gated frame began since the last present */
static uint64_t g_pg_thread;  /* the gate's thread (its TLS pointer); 0: no frame yet */
static uint32_t g_pg_skip;    /* the gate's thread is in a frame that is not shown */
static uint32_t g_pg_group;   /* frames the next present ends */
static uint64_t g_pg_show_t0; /* the gate's thread's CPU ticks when its shown frame began; 0: none */
static O2nPgateFrames g_pg_frames; /* the gate's thread */
uint64_t g_pg_keep[O2N_PGATE_KEEP_MAX]; /* present_gate_keep (boot) */
uint32_t g_pg_nkeep;

static uint64_t tls_self(void)
{
    uint64_t t;
    __asm__ volatile("mrs %0, tpidrro_el0" : "=r"(t));
    return t;
}

void o2n_nvn_pgate_setup(uint32_t fps_limit, uint32_t k_max, const uint64_t *keep, uint32_t n)
{
    g_pg_on = true;
    g_pg_nkeep = n < O2N_PGATE_KEEP_MAX ? n : O2N_PGATE_KEEP_MAX;
    for (uint32_t i = 0; i < g_pg_nkeep; i++) {
        g_pg_keep[i] = keep[i];
    }
    g_pg_kmax = o2n_pgate_k_max(k_max);
    __atomic_store_n(&g_pg_k, o2n_pgate_k_min(fps_limit, g_pg_kmax), __ATOMIC_RELEASE);
}

bool nvn_pgate_on(void)
{
    return g_pg_on;
}

void nvn_pgate_cycle(uint64_t *waited, uint64_t *forced)
{
    *waited = __atomic_load_n(&g_pg_frames.waited, __ATOMIC_RELAXED);
    *forced = __atomic_load_n(&g_pg_frames.forced, __ATOMIC_RELAXED);
}

uint32_t nvn_pgate_group(void)
{
    /* Taken once: a present with no gated frame since the last one (a
       loading screen, a menu that does not run the gate) ends no group. */
    return g_pg_on ? __atomic_exchange_n(&g_pg_group, 0u, __ATOMIC_ACQ_REL) : 0;
}

static bool steps_shows_next(void);

void o2n_nvn_present_gate(uint64_t *reg)
{
    uint64_t me = tls_self();
    uint64_t was = __atomic_load_n(&g_pg_thread, __ATOMIC_ACQUIRE);
    if (was != me) {
        __atomic_store_n(&g_pg_thread, me, __ATOMIC_RELEASE);
        static uint32_t lines;
        if (lines++ < 4) {
            O2N_INFO("NVN: present gate: frame %lu begins on %s thread (k %u)",
                     (unsigned long)g_pg_frames.frames + 1, was ? "another" : "its",
                     __atomic_load_n(&g_pg_k, __ATOMIC_RELAXED));
        }
    }
    /* The register holds the game's own choice (o2n/pgate.h). */
    bool show;
    const bool steps = steps_shows_next();
    if (steps) {
        /* The frame before took several steps (frame steps). Such frames are
           all shown, so this one is, whatever k, and it ends no group: it is
           the next frame of several steps, or (the game left its play) a
           shown frame of one step, which the fps limit's wait paces. */
        o2n_pgate_restart(&g_pg_frames);
        show = true;
    } else {
        __atomic_store_n(&g_pg_seen, 1u, __ATOMIC_RELEASE);
        show = o2n_pgate_frame(&g_pg_frames, __atomic_load_n(&g_pg_k, __ATOMIC_ACQUIRE),
                               (*reg & 0xFFu) != 0);
        if (show) {
            __atomic_store_n(&g_pg_group, g_pg_frames.last_group, __ATOMIC_RELEASE);
        }
    }
    *reg = (*reg & ~0xFFull) | (show ? 1u : 0u);
    if (show) {
        /* The shown frame's own CPU time runs from here to its present
           (gfx.h present_show_cpu). */
        uint64_t t = 0;
        g_pg_show_t0 = R_SUCCEEDED(svcGetInfo(&t, InfoType_ThreadTickCount, CUR_THREAD_HANDLE,
                                              UINT64_MAX))
                           ? t
                           : 0;
    }
    __atomic_store_n(&g_pg_skip, show ? 0u : 1u, __ATOMIC_RELEASE);
    ft_gate(show, steps);
}

/* --- frame steps (o2n/pgate.h) -----------------------------------------------
 *
 * The game's frame_steps instruction runs once at the start of each frame in
 * which the profile's code runs the game's step several times, on the
 * thread that presents. o2n_nvn_frame_steps gives the steps, from the time
 * since the frame before began. The present that ends such a frame is held
 * for the refreshes fps_limit asks for and gets no fps_limit sleep
 * (nvnQueuePresentTexture).
 *
 * Beside a present gate (a game may have the gate in its menus and steps
 * in play), the gate shows the frame that begins after a frame of several
 * steps (o2n_nvn_present_gate), so every such frame is shown. A frame the
 * gate began as not shown stays the gate's: its submits so far were left
 * out, so the game must not show it. The hook gives 0 for it, the profile's
 * code runs one step, and the gate is asked again.
 *
 * The time counts only from one such frame to the next: after a frame the
 * profile's code called one of one step (O2N_STEPS_ASK_ONE), or when the
 * game presented more than once since the hook's last hit, frames of
 * another kind lay between (the gate's, a menu's), each with its own step,
 * and the frame starts again at the least. */
static bool g_fs_on;        /* game.ini has a frame_steps line (boot) */
static O2nSteps g_fs;       /* the hook's thread; the frame pacing report reads its counts */
static uint64_t g_fs_last;  /* the system tick at the last such frame's start; 0: none yet */
static uint32_t g_fs_frame; /* the steps of the frame the next present ends; 0: not such a frame */
static uint32_t g_fs_cur;   /* the steps of the frame in progress; 0: not such a frame */
static uint32_t g_fs_next;  /* the present gate shows the frame that begins next */
static uint32_t g_fs_presents; /* presents since the hook's last hit */

/* Frames of one step by where the profile's code says they come from (the
   low half of O2N_STEPS_ASK_ONE, such as the frame tick's caller, an
   offset in nro0; 0: not said), and frames that could take several steps
   but the gate began as not shown. The hook's thread adds; the frame pacing
   report takes the counts. A place first seen when every slot is taken
   counts as other. */
#define FS_WHERE 16u
static uint32_t g_fs_where[FS_WHERE], g_fs_where_n[FS_WHERE];
static uint32_t g_fs_where_none, g_fs_where_other, g_fs_skipped;

static void steps_where_note(uint32_t where)
{
    if (!where) {
        __atomic_fetch_add(&g_fs_where_none, 1u, __ATOMIC_RELAXED);
        return;
    }
    for (uint32_t i = 0; i < FS_WHERE; i++) {
        uint32_t w = __atomic_load_n(&g_fs_where[i], __ATOMIC_ACQUIRE);
        if (!w) { /* only this thread fills a slot */
            __atomic_store_n(&g_fs_where[i], where, __ATOMIC_RELEASE);
            w = where;
        }
        if (w == where) {
            __atomic_fetch_add(&g_fs_where_n[i], 1u, __ATOMIC_RELAXED);
            return;
        }
    }
    __atomic_fetch_add(&g_fs_where_other, 1u, __ATOMIC_RELAXED);
}

uint32_t nvn_steps_where_take(uint32_t *where, uint32_t *n, uint32_t max, uint32_t *none,
                              uint32_t *other, uint32_t *skipped)
{
    uint32_t got = 0;
    for (uint32_t i = 0; i < FS_WHERE; i++) {
        uint32_t w = __atomic_load_n(&g_fs_where[i], __ATOMIC_ACQUIRE);
        uint32_t c = w ? __atomic_exchange_n(&g_fs_where_n[i], 0u, __ATOMIC_RELAXED) : 0;
        if (c && got < max) {
            where[got] = w;
            n[got++] = c;
        }
    }
    *none = __atomic_exchange_n(&g_fs_where_none, 0u, __ATOMIC_RELAXED);
    *other = __atomic_exchange_n(&g_fs_where_other, 0u, __ATOMIC_RELAXED);
    *skipped = __atomic_exchange_n(&g_fs_skipped, 0u, __ATOMIC_RELAXED);
    return got;
}

/* The present gate's side: true once after each frame of several steps. */
static bool steps_shows_next(void)
{
    return g_fs_on && __atomic_exchange_n(&g_fs_next, 0u, __ATOMIC_ACQ_REL) != 0;
}

void o2n_nvn_frame_steps_setup(uint32_t fps_limit, uint32_t k_max)
{
    o2n_steps_init(&g_fs, fps_limit, k_max);
    g_fs_on = true;
}

void o2n_nvn_frame_steps(uint64_t *reg)
{
    const uint64_t ask = *reg >> 32;
    if (ask == O2N_STEPS_ASK_NOW) { /* any thread */
        *reg = __atomic_load_n(&g_fs_cur, __ATOMIC_ACQUIRE);
        return;
    }
    if (!g_fs_on) {
        *reg = 1;
        return;
    }
    uint32_t presents = __atomic_exchange_n(&g_fs_presents, 0u, __ATOMIC_ACQ_REL);
    if (ask == O2N_STEPS_ASK_ONE || __atomic_load_n(&g_pg_skip, __ATOMIC_ACQUIRE)) {
        if (ask == O2N_STEPS_ASK_ONE) {
            steps_where_note((uint32_t)*reg);
        } else {
            __atomic_fetch_add(&g_fs_skipped, 1u, __ATOMIC_RELAXED);
        }
        *reg = 0;
        __atomic_store_n(&g_fs_cur, 0u, __ATOMIC_RELEASE);
        g_fs_last = 0; /* the next frame of several steps starts at the least */
        return;
    }
    uint64_t now = armGetSystemTick();
    uint64_t took_us = 0;
    if (g_fs_last && presents <= 1) {
        took_us = armTicksToNs(now - g_fs_last) / 1000u;
        took_us = took_us ? took_us : 1; /* 0 means the first frame */
    }
    g_fs_last = now ? now : 1;
    uint32_t k = o2n_steps_next(&g_fs, took_us);
    ft_ev(FT_STEPS, k, took_us < UINT32_MAX ? (uint32_t)took_us : UINT32_MAX);
    *reg = k;
    __atomic_store_n(&g_fs_frame, k, __ATOMIC_RELEASE);
    __atomic_store_n(&g_fs_cur, k, __ATOMIC_RELEASE);
    __atomic_store_n(&g_fs_next, 1u, __ATOMIC_RELEASE);
    /* Held by the present interval: no fps_limit sleep (present_limit). */
    __atomic_store_n(&g_pg_seen, 1u, __ATOMIC_RELEASE);
}

bool nvn_steps_on(void)
{
    return g_fs_on;
}

void nvn_steps_counts(uint64_t by_k[O2N_PGATE_KMAX + 1], uint64_t *gaps, uint32_t *k_min,
                      uint32_t *k_max)
{
    for (uint32_t i = 0; i <= O2N_PGATE_KMAX; i++) {
        by_k[i] = __atomic_load_n(&g_fs.by_k[i], __ATOMIC_RELAXED);
    }
    *gaps = __atomic_load_n(&g_fs.gaps, __ATOMIC_RELAXED);
    *k_min = g_fs.k_min;
    *k_max = g_fs.k_max;
}

/* The steps of the frame this present ends (0: not a frame of several
   steps). Taken once, as the gate's group is. */
static uint32_t steps_take(void)
{
    return g_fs_on ? __atomic_exchange_n(&g_fs_frame, 0u, __ATOMIC_ACQ_REL) : 0;
}

/* --- the scene GPU time (game.ini scene_gpu_time) ----------------------------
 *
 * The game's dynamic-resolution controller reads a frame's GPU time from a
 * register; with dynamic resolution the hook gives it the runtime's own
 * figure, which the service thread sets for each shown frame it timed
 * (nvn_dk.c sgt_note): with the present gate the game's timestamps of a
 * frame that is not shown hold only its copies and compute, and the
 * controller would see a heavy and a light frame by turns.
 *
 * The figure comes some presents late (the frame pacing reads a frame's
 * timestamps FP_LAG presents on). A controller that acts after a few frames
 * over its budget would act again on the same old frames, down to its floor.
 * With the line's hold, the hook keeps the controller's count as the line
 * describes it (over: one down, from 0 at most; under: one up; else 0) and,
 * when the count says the controller acts, gives the hold figure (inside the
 * controller's dead band) until the frames presented after that are timed.
 * A hold for under-budget frames waits for the first one for over-budget
 * frames: until the controller has made the scene smaller, it has nothing to
 * grow back to, and what it does at full size with spare time is its own.
 * One thread runs the controller (the game's frame thread). */
#define SGT_REFRESH_NS 16666667ull
uint64_t g_sgt_ns;    /* the figure (service thread writes; 0: none yet) */
uint64_t g_sgt_of;    /* the present it timed (service thread) */
uint64_t g_sgt_now;   /* presents so far: the next present's number (service thread) */
uint32_t g_sgt_rate; /* effective fps of the normalized load */
uint32_t g_sgt_fps;   /* the fps limit aimed for (boot; 0: off) */
uint32_t g_sgt_aim = 100; /* scene_aim (boot) */
uint64_t g_sgt_reads, g_sgt_holds[2]; /* hook hits that got a figure; holds (over, under) */
static uint64_t g_sgt_over, g_sgt_under, g_sgt_hold; /* boot: figures in ns, 0: no hold */
static uint32_t g_sgt_over_n, g_sgt_under_n;         /* boot */
static uint64_t g_sgt_hold_to;                       /* frame thread */
static O2nSgtCount g_sgt_count;                      /* frame thread */

void o2n_nvn_scene_gpu_time_setup(uint32_t fps_limit, uint32_t aim, const O2nSceneGpuHold *hold)
{
    g_sgt_aim = aim >= 50 && aim <= 100 ? aim : 100;
    if (hold && hold->over_n && hold->under_n) {
        g_sgt_over = SGT_REFRESH_NS * hold->over / 1000u;
        g_sgt_under = SGT_REFRESH_NS * hold->under / 1000u;
        g_sgt_hold = SGT_REFRESH_NS * hold->hold / 1000u;
        g_sgt_over_n = hold->over_n;
        g_sgt_under_n = hold->under_n;
    }
    __atomic_store_n(&g_sgt_fps, fps_limit, __ATOMIC_RELEASE);
}

void o2n_nvn_scene_gpu_time(uint64_t *reg)
{
    if (!__atomic_load_n(&g_sgt_fps, __ATOMIC_ACQUIRE)) {
        return;
    }
    uint64_t of = __atomic_load_n(&g_sgt_of, __ATOMIC_ACQUIRE);
    uint64_t ns = __atomic_load_n(&g_sgt_ns, __ATOMIC_ACQUIRE);
    if (!ns) {
        return;
    }
    __atomic_add_fetch(&g_sgt_reads, 1, __ATOMIC_RELAXED);
    if (!g_sgt_hold) {
        *reg = ns;
        return;
    }
    if (of < g_sgt_hold_to) {
        ns = g_sgt_hold;
    }
    *reg = ns;
    int side = o2n_sgt_step(&g_sgt_count, ns, g_sgt_over, g_sgt_under, g_sgt_over_n,
                            g_sgt_under_n);
    if (side < 0) {
        return;
    }
    /* Until a frame presented after the next present is timed: the frame
       now being made may still have the old size. */
    g_sgt_hold_to = __atomic_load_n(&g_sgt_now, __ATOMIC_ACQUIRE) + 1;
    __atomic_add_fetch(&g_sgt_holds[side], 1, __ATOMIC_RELAXED);
}

/* --- the live scene size (game.ini scene_size live.lo/live.hi) ---------------
 *
 * For a game without a resolution controller of its own, the runtime picks
 * the scene size (o2n/livesize.h) and the profile's code reads it from
 * g_live_word: the width in its low 32 bits, the height in the high, one
 * aligned 64-bit word, so a read never sees half of a change. It starts at
 * the render size; with dynamic resolution the presenting game thread moves
 * it at each present from the scene GPU time figure, which the service
 * thread sets for each shown frame it timed (nvn_dk.c sgt_note). A change
 * made at a present is for the frames made after it: the present of the
 * first of them comes after those posted and not yet run (at most
 * NVN_POST_PRESENTS_AHEAD) and this one, and figures of earlier presents
 * are of the old size. */
uint64_t g_live_word __attribute__((aligned(8)));
uint32_t g_live_on; /* dynamic: the controller moves the size (boot) */
uint64_t g_live_moves[2]; /* steps down and up so far */
static O2nLiveSize g_live;
/* Publish individual stats without sharing mutable controller state. */
static uint64_t g_fixed_ns, g_pixel_ns, g_fast_downs, g_fixed_stops;

void o2n_nvn_live_window_log(void)
{
    uint64_t fixed = __atomic_load_n(&g_fixed_ns, __ATOMIC_RELAXED);
    uint64_t pixel = __atomic_load_n(&g_pixel_ns, __ATOMIC_RELAXED);
    O2N_INFO("frame pacing: live model: fixed %lu.%lu ms, pixel %lu.%lu ms at full size "
             "(60 Hz scale), fast_downs %lu, fixed_stops %lu so far",
             (unsigned long)(fixed / 1000000), (unsigned long)(fixed / 100000 % 10),
             (unsigned long)(pixel / 1000000), (unsigned long)(pixel / 100000 % 10),
             (unsigned long)__atomic_load_n(&g_fast_downs, __ATOMIC_RELAXED),
             (unsigned long)__atomic_load_n(&g_fixed_stops, __ATOMIC_RELAXED));
}

uint64_t o2n_nvn_live_addr(void)
{
    return (uint64_t)(uintptr_t)&g_live_word;
}

void o2n_nvn_live_setup(uint32_t rw, uint32_t rh, uint32_t fw, uint32_t fh, uint32_t sw,
                        uint32_t sh, bool dynamic, bool model)
{
    o2n_live_init(&g_live, rw, rh, dynamic ? fw : rw, dynamic ? fh : rh, sw, sh);
    g_live.model = model;
    __atomic_store_n(&g_live_word, o2n_live_size(&g_live), __ATOMIC_RELEASE);
    __atomic_store_n(&g_live_on, g_live.steps ? 1u : 0u, __ATOMIC_RELEASE);
}

/* scene_size framegen.lo/framegen.hi: nanoseconds (service thread writes,
   nvn_dk.c framegen_note; the game's frame thread reads). */
uint64_t g_framegen_ns __attribute__((aligned(8)));

uint64_t o2n_nvn_framegen_addr(void)
{
    return (uint64_t)(uintptr_t)&g_framegen_ns;
}

/* The presenting game thread, at each present. */
static void live_step(void)
{
    if (!__atomic_load_n(&g_live_on, __ATOMIC_ACQUIRE)) {
        return;
    }
    uint64_t of = __atomic_load_n(&g_sgt_of, __ATOMIC_ACQUIRE);
    uint64_t ns = __atomic_load_n(&g_sgt_ns, __ATOMIC_ACQUIRE);
    uint64_t now = __atomic_load_n(&g_sgt_now, __ATOMIC_ACQUIRE);
    uint32_t at = g_live.at;
    bool moved = o2n_live_note(&g_live, ns, SGT_REFRESH_NS, of, now + NVN_POST_PRESENTS_AHEAD + 2u);
    if (g_live.model) {
        __atomic_store_n(&g_fixed_ns, g_live.fixed_ns, __ATOMIC_RELAXED);
        __atomic_store_n(&g_pixel_ns, g_live.pixel_full_ns, __ATOMIC_RELAXED);
        __atomic_store_n(&g_fast_downs, g_live.fast_downs, __ATOMIC_RELAXED);
        __atomic_store_n(&g_fixed_stops, g_live.fixed_stops, __ATOMIC_RELAXED);
    }
    if (!moved) {
        return;
    }
    uint64_t sz = o2n_live_size(&g_live);
    __atomic_store_n(&g_live_word, sz, __ATOMIC_RELEASE);
    bool down = g_live.at > at;
    uint64_t n = __atomic_add_fetch(&g_live_moves[down ? 0 : 1], 1, __ATOMIC_RELAXED);
    if (n <= 8 || (n & (n - 1)) == 0) {
        uint32_t fps = __atomic_load_n(&g_sgt_rate, __ATOMIC_RELAXED);
        if (!fps) {
            return;
        }
        uint64_t load = ns * 60u * g_sgt_aim / (fps * 100u);
        uint32_t budget = 100u * g_sgt_aim / fps; /* tenths of a millisecond */
        O2N_INFO("NVN: live scene size: %ux%u (step %s %u: GPU + estimated overhead "
                 "%lu.%lu ms of %u.%u ms at %u fps, aim %u%%)",
                 (unsigned)(sz & 0xFFFFFFFFu), (unsigned)(sz >> 32), down ? "down" : "up",
                 (unsigned)n, (unsigned long)(load / 1000000), (unsigned long)(load / 100000 % 10),
                 budget / 10, budget % 10, fps, g_sgt_aim);
    }
}

/* The flags of a submit from this thread now. */
static uint64_t pgate_submit_flags(void)
{
    if (!g_pg_on || !__atomic_load_n(&g_pg_skip, __ATOMIC_ACQUIRE) ||
        tls_self() != __atomic_load_n(&g_pg_thread, __ATOMIC_ACQUIRE)) {
        return 0;
    }
    return NVN_SUBMIT_UNSHOWN;
}

/* The frame this thread is in, for gpu_sync_ahead: 1 the present gate's
   thread in a frame that is shown (or before its first gated frame), 2 in
   one that is not shown, 0 another thread or no gate. */
static uint32_t pgate_frame(void)
{
    if (!g_pg_on || tls_self() != __atomic_load_n(&g_pg_thread, __ATOMIC_ACQUIRE)) {
        return 0;
    }
    return __atomic_load_n(&g_pg_skip, __ATOMIC_ACQUIRE) ? 2 : 1;
}

/* --- frame trace (diagnostics) -----------------------------------------------------
 *
 * With diagnostics on: the game's queue and sync calls in order, with
 * their times, over three pairs of the present gate's frames, logged
 * FT_ROUNDS times in a run, and over six frames of several steps
 * (frame_steps), FT_SROUNDS times. In a game with neither, over
 * FT_PRESENTS frames from one present to another, FT_PROUNDS times, with
 * a letter for each calling thread. It shows where the game's sync waits
 * sit between its fences, its recordings and its submits, so what a wait
 * protects (gpu_sync_ahead answers some early). Recordings begun and
 * ended and mapped ranges flushed are counted between those calls. The
 * service thread adds when its replay of each submit ended and when each
 * present's swapchain image came, with how long each took: a present
 * that waits for an image holds back the submits queued behind it; and
 * when each queue got a fence or a wait. When the lists of the round ran
 * on the GPU comes some presents later (nvn_dk.c tl_present). */
typedef struct {
    uint64_t tick, tls;
    uint64_t first, last;       /* the counted calls before it: their first and last tick */
    uint32_t cnt[FT_COUNTED][2]; /* by kind: other threads, the gate's thread */
    uint32_t a, b, kind;
} FtEv;
#define FT_EVENTS 512u
#define FT_ROUNDS 4u
#define FT_SROUNDS 2u
#define FT_GATES 7u /* the gate calls of a round: three pairs of frames and the next */
/* The gate's frames a round begins after; the frames of several steps a
   round of theirs begins after. */
static const uint32_t k_ft_at[FT_ROUNDS] = {3000, 5000, 8000, 12000};
static const uint32_t k_ft_steps_at[FT_SROUNDS] = {1500, 4000};
#define FT_PROUNDS 5u
#define FT_PRESENTS 4u
/* The presents the rounds of a game without the gate begin at. */
static const uint32_t k_ft_presents_at[FT_PROUNDS] = {1800, 2700, 3600, 4500, 6000};
static FtEv g_ft_ev[FT_EVENTS];
static uint32_t g_ft_n, g_ft_on, g_ft_round, g_ft_gates;
static uint32_t g_ft_sround, g_ft_steps; /* rounds of frames of several steps; such frames */
static bool g_ft_kind_steps;             /* the round in progress is of such frames */
static bool g_ft_kind_presents;          /* ... is one of a game without the gate */
static uint32_t g_ft_begun;              /* rounds begun, of every kind */
static uint64_t g_ft_t0;                 /* when the last one did */
static uint32_t g_ft_cnt[FT_COUNTED][2];
static uint64_t g_ft_first, g_ft_last;

static void ft_count(uint32_t kind)
{
    if (!__atomic_load_n(&g_ft_on, __ATOMIC_ACQUIRE)) {
        return;
    }
    uint64_t t = armGetSystemTick();
    uint64_t none = 0;
    __atomic_compare_exchange_n(&g_ft_first, &none, t, false, __ATOMIC_ACQ_REL,
                                __ATOMIC_ACQUIRE);
    __atomic_store_n(&g_ft_last, t, __ATOMIC_RELEASE);
    bool gate = tls_self() == __atomic_load_n(&g_pg_thread, __ATOMIC_ACQUIRE);
    __atomic_add_fetch(&g_ft_cnt[kind][gate], 1, __ATOMIC_RELAXED);
}

static void ft_ev(uint32_t kind, uint32_t a, uint32_t b)
{
    if (!__atomic_load_n(&g_ft_on, __ATOMIC_ACQUIRE)) {
        return;
    }
    uint32_t i = __atomic_fetch_add(&g_ft_n, 1, __ATOMIC_ACQ_REL);
    if (i >= FT_EVENTS) {
        return;
    }
    FtEv *e = &g_ft_ev[i];
    e->tick = armGetSystemTick();
    e->tls = tls_self();
    e->first = __atomic_exchange_n(&g_ft_first, 0, __ATOMIC_ACQ_REL);
    e->last = __atomic_load_n(&g_ft_last, __ATOMIC_ACQUIRE);
    for (uint32_t k = 0; k < FT_COUNTED; k++) {
        e->cnt[k][0] = __atomic_exchange_n(&g_ft_cnt[k][0], 0, __ATOMIC_ACQ_REL);
        e->cnt[k][1] = __atomic_exchange_n(&g_ft_cnt[k][1], 0, __ATOMIC_ACQ_REL);
    }
    e->a = a;
    e->b = b;
    e->kind = kind;
}

static void ft_print(void)
{
    uint32_t n = g_ft_n < FT_EVENTS ? g_ft_n : FT_EVENTS;
    if (!n) {
        return;
    }
    uint64_t gate = __atomic_load_n(&g_pg_thread, __ATOMIC_ACQUIRE);
    uint64_t t0 = g_ft_t0;
    O2N_INFO("frame trace %u: %u calls from %s %u on%s (times from its start; "
             "calls of other threads are marked)",
             g_ft_begun, n,
             g_ft_kind_presents ? "present"
             : g_ft_kind_steps  ? "the frame of several steps"
                                : "the gate's frame",
             g_ft_ev[0].b, n == FT_EVENTS ? "; the table was full" : "");
    /* Without the gate each game thread gets a letter, in the order of
       their first calls: the one that presents is A. */
    uint64_t tls[26];
    uint32_t ntls = 0;
    char letter[] = " (thread A)";
/* (A call counted on another thread can come just before the first one.) */
#define FT_US(t) ((unsigned long)((t) > t0 ? armTicksToNs((t) - t0) / 1000u : 0))
#define FT_MS(t) FT_US(t) / 1000u, FT_US(t) % 1000u
    static const char *const k_res[4] = {"already signalled", "signalled", "timed out",
                                         "failed"};
    for (uint32_t i = 0; i < n; i++) {
        const FtEv *e = &g_ft_ev[i];
        const uint32_t (*c)[2] = e->cnt;
        if (c[0][0] | c[0][1] | c[1][0] | c[1][1] | c[2][0] | c[2][1]) {
            O2N_INFO("frame trace:   +%lu.%03lu to +%lu.%03lu ms: recordings begun %u (%u on the "
                     "gate's thread), ended %u (%u); mapped ranges flushed %u (%u)",
                     FT_MS(e->first ? e->first : e->last), FT_MS(e->last),
                     c[FT_REC_BEGIN][0] + c[FT_REC_BEGIN][1], c[FT_REC_BEGIN][1],
                     c[FT_REC_END][0] + c[FT_REC_END][1], c[FT_REC_END][1],
                     c[FT_FLUSH][0] + c[FT_FLUSH][1], c[FT_FLUSH][1]);
        }
        const char *who = e->tls == gate ? "" : " (another thread)";
        if (g_ft_kind_presents && !(e->kind >= FT_SV_ACQUIRE && e->kind < FT_KINDS)) {
            uint32_t k = 0;
            while (k < ntls && tls[k] != e->tls) {
                k++;
            }
            if (k == ntls && ntls < O2N_ARRAY_SIZE(tls)) {
                tls[ntls++] = e->tls;
            }
            letter[sizeof(letter) - 3] = k < O2N_ARRAY_SIZE(tls) ? (char)('A' + k) : '?';
            who = letter;
        }
        switch (e->kind) {
        case FT_GATE:
            if (g_ft_kind_steps) {
                O2N_INFO("frame trace: +%lu.%03lu ms gate: frame %u of several steps begins%s",
                         FT_MS(e->tick), e->b, who);
            } else {
                O2N_INFO("frame trace: +%lu.%03lu ms gate: frame %u %s%s", FT_MS(e->tick), e->b,
                         e->a ? "is shown" : "is not shown", who);
            }
            break;
        case FT_STEPS:
            O2N_INFO("frame trace: +%lu.%03lu ms frame steps: %u step(s), %u.%03u ms after the "
                     "last such frame began%s",
                     FT_MS(e->tick), e->a, e->b / 1000u, e->b % 1000u, who);
            break;
        case FT_SV_ACQUIRE:
            O2N_INFO("frame trace: +%lu.%03lu ms service thread: a present's swapchain image "
                     "(%u) came after %u.%03u ms",
                     FT_MS(e->tick), e->b, e->a / 1000u, e->a % 1000u);
            break;
        case FT_SV_REPLAY:
            O2N_INFO("frame trace: +%lu.%03lu ms service thread: replay of a submit of %u "
                     "list(s) ended after %u.%03u ms",
                     FT_MS(e->tick), e->a, e->b / 1000u, e->b % 1000u);
            break;
        case FT_SV_CPU:
            O2N_INFO("frame trace: +%lu.%03lu ms service thread: that replay ran %u.%03u ms on "
                     "the CPU and waited %u.%03u ms for command memory",
                     FT_MS(e->tick), e->a / 1000u, e->a % 1000u, e->b / 1000u, e->b % 1000u);
            break;
        case FT_SV_GPU:
            O2N_INFO("frame trace: +%lu.%03lu ms service thread: that replay handed work to the "
                     "GPU %u time(s) in %u.%03u ms and made %u GPU block(s) in %u.%03u ms",
                     FT_MS(e->tick), e->a >> 24, (e->a & 0xFFFFFFu) / 1000u,
                     (e->a & 0xFFFFFFu) % 1000u, e->b >> 24, (e->b & 0xFFFFFFu) / 1000u,
                     (e->b & 0xFFFFFFu) % 1000u);
            break;
        case FT_SV_LOAD:
            O2N_INFO("frame trace: +%lu.%03lu ms service thread: that replay loaded %u "
                     "shader(s) in %u.%03u ms (%u.%03u ms of it reading the shader pack)",
                     FT_MS(e->tick), e->a >> 24, (e->a & 0xFFFFFFu) / 1000u,
                     (e->a & 0xFFFFFFu) % 1000u, e->b / 1000u, e->b % 1000u);
            break;
        case FT_SV_FRAME:
            O2N_INFO("frame trace: +%lu.%03lu ms service thread: the frame presented %u.%03u ms "
                     "before this kept the GPU busy %u.%03u ms",
                     FT_MS(e->tick), e->b / 1000u, e->b % 1000u, e->a / 1000u, e->a % 1000u);
            break;
        case FT_SV_FENCE:
            O2N_INFO("frame trace: +%lu.%03lu ms service thread: queue %u gets the fence of "
                     "sync %u",
                     FT_MS(e->tick), e->b, e->a);
            break;
        case FT_SV_QWAIT:
            O2N_INFO("frame trace: +%lu.%03lu ms service thread: queue %u gets a wait for sync %u",
                     FT_MS(e->tick), e->b, e->a);
            break;
        case FT_FENCE:
            O2N_INFO("frame trace: +%lu.%03lu ms fence for sync %u on queue %u%s%s",
                     FT_MS(e->tick), e->a, e->b >> 8, e->b & 1 ? " (in a shown frame)" : "", who);
            break;
        case FT_WAIT:
            O2N_INFO("frame trace: +%lu.%03lu ms wait for sync %u, up to %u ms: its last fence "
                     "came from a %s, %u of its fences queued and not run%s%s",
                     FT_MS(e->tick), e->a, e->b >> 16,
                     e->b & 2 ? "shown frame" : "frame not shown or another thread",
                     e->b >> 8 & 0xff, e->b & 1 ? "; a wait of a frame not shown" : "", who);
            break;
        case FT_WAITED:
            O2N_INFO("frame trace: +%lu.%03lu ms the wait ends: %s after %u.%03u ms%s",
                     FT_MS(e->tick), k_res[e->a & 3], e->b / 1000u, e->b % 1000u, who);
            break;
        case FT_QWAIT:
            O2N_INFO("frame trace: +%lu.%03lu ms queue %u waits for sync %u%s", FT_MS(e->tick),
                     e->b, e->a, who);
            break;
        case FT_SUBMIT:
            O2N_INFO("frame trace: +%lu.%03lu ms submit of %u list(s) on queue %u%s%s",
                     FT_MS(e->tick), e->a & 0xFFFFFFu, e->a >> 24,
                     e->b & NVN_SUBMIT_UNSHOWN ? ", frame not shown" : "", who);
            break;
        case FT_ACQUIRE:
            O2N_INFO("frame trace: +%lu.%03lu ms window texture acquired (sync %u)%s",
                     FT_MS(e->tick), e->a, who);
            break;
        case FT_PRESENT:
            O2N_INFO("frame trace: +%lu.%03lu ms present%s", FT_MS(e->tick), who);
            break;
        default:
            O2N_INFO("frame trace: +%lu.%03lu ms queue finish%s", FT_MS(e->tick), who);
            break;
        }
    }
#undef FT_MS
#undef FT_US
}

static void ft_begin(void)
{
    g_ft_n = 0;
    g_ft_gates = 0;
    g_ft_begun++;
    g_ft_t0 = armGetSystemTick();
    __atomic_store_n(&g_ft_on, 1u, __ATOMIC_RELEASE);
}

/* Each present of a game without the gate and without frames of several
   steps: begins and ends its rounds. */
static void ft_present(void)
{
    static uint32_t presents;
    if (!g_o2n_gfx.diagnostics || g_pg_on || g_fs_on) {
        return;
    }
    presents++;
    if (!g_ft_on) {
        if (g_ft_round >= FT_PROUNDS || presents < k_ft_presents_at[g_ft_round]) {
            return;
        }
        g_ft_kind_presents = true;
        o2n_sched_begin(presents);
        ft_begin();
        ft_ev(FT_PRESENT, 0, presents);
        return;
    }
    ft_ev(FT_PRESENT, 0, presents);
    if (++g_ft_gates < FT_PRESENTS) {
        return;
    }
    o2n_sched_end();
    __atomic_store_n(&g_ft_on, 0u, __ATOMIC_RELEASE);
    ft_print();
    g_ft_round++;
}

/* The gate's hook, each frame: begins a round at a frame that is not shown
   (so the pairs line up), or at a frame that follows one of several steps
   (steps: such frames are all shown), and ends it FT_GATES gate calls on. */
static void ft_gate(bool show, bool steps)
{
    if (!g_o2n_gfx.diagnostics) {
        return;
    }
    if (steps) {
        g_ft_steps++;
    }
    if (!g_ft_on) {
        const bool gate_round = g_ft_round < FT_ROUNDS && !show &&
                                g_pg_frames.frames >= k_ft_at[g_ft_round];
        const bool steps_round = g_ft_sround < FT_SROUNDS && steps &&
                                 g_ft_steps >= k_ft_steps_at[g_ft_sround];
        if (!gate_round && !steps_round) {
            return;
        }
        g_ft_kind_steps = !gate_round;
        ft_begin();
    }
    ft_ev(FT_GATE, show, g_ft_kind_steps ? g_ft_steps : (uint32_t)g_pg_frames.frames);
    if (++g_ft_gates < FT_GATES) {
        return;
    }
    __atomic_store_n(&g_ft_on, 0u, __ATOMIC_RELEASE);
    ft_print();
    if (g_ft_kind_steps) {
        g_ft_sround++;
    } else {
        g_ft_round++;
    }
}

void nvn_ft_service(uint32_t what, uint32_t a, uint32_t b)
{
    static const uint8_t kind[] = {
        [NVN_FT_SV_ACQUIRE] = FT_SV_ACQUIRE, [NVN_FT_SV_REPLAY] = FT_SV_REPLAY,
        [NVN_FT_SV_CPU] = FT_SV_CPU,         [NVN_FT_SV_GPU] = FT_SV_GPU,
        [NVN_FT_SV_LOAD] = FT_SV_LOAD,       [NVN_FT_SV_FRAME] = FT_SV_FRAME,
        [NVN_FT_SV_FENCE] = FT_SV_FENCE,     [NVN_FT_SV_QWAIT] = FT_SV_QWAIT,
    };
    if (what && what < sizeof(kind)) {
        ft_ev(kind[what], a, b);
    }
}

bool nvn_ft_active(void)
{
    return __atomic_load_n(&g_ft_on, __ATOMIC_ACQUIRE) != 0;
}

uint32_t nvn_ft_start(uint64_t *tick)
{
    *tick = g_ft_t0;
    return g_ft_begun;
}

/* The fps_limit setting: the presenting game thread waits for its slot in
   a fixed schedule before the present goes to the service thread, so the
   service thread, which every game thread shares, never waits for it. A
   present that ends gated frames needs no wait: the gate's k is the limit
   there (60 / fps_limit refreshes a shown frame, which the present
   interval holds: nvn_dk.c present_frame). The same for a present that ends
   a frame of several steps (frame_steps). Presents with no such frame since
   the last (loading screens, menus that do not run the gate) get the plain
   limit. With gpu_present_wait = game and a present interval that already
   holds the game to the limit or below (60 refreshes a second), the game
   waits for its window texture instead: a wait here would count in the
   game's own frame time, which a game may read to pick its frame rate. */
static void present_limit(int32_t interval)
{
    static O2nFpsLimit lim;
    uint32_t fps = g_o2n_gfx.fps_limit;
    if (!fps || ((g_pg_on || g_fs_on) && __atomic_exchange_n(&g_pg_seen, 0u, __ATOMIC_ACQ_REL))) {
        return;
    }
    if (g_nvn_present_game && interval > 0 && (uint64_t)interval * fps >= 60u &&
        __atomic_load_n(&g_nvn_post.on, __ATOMIC_ACQUIRE)) {
        return;
    }
    if (!lim.interval) {
        lim.interval = armGetSystemTickFreq() / fps;
        O2N_INFO("NVN: frames limited to %u a second (fps_limit)", fps);
    }
    uint64_t wait = o2n_fps_limit_wait(&lim, armGetSystemTick());
    if (wait) {
        svcSleepThread((int64_t)armTicksToNs(wait));
        __atomic_add_fetch(&g_o2n_gfx.limit_ticks, wait, __ATOMIC_RELAXED);
    }
}

/* game.ini present_pacing = on (set at boot; o2n_nvn_set_present_pacing).
   After a game present is queued, the presenting thread sleeps, so that the
   game's next frame begins, and reads its input, later: when the service
   thread's present waits for a swapchain image, the frame was done that much
   before the display could take it. o2n_pace_step (o2n/fpsblock.h) moves the
   sleep from the image waits it sees (up to two presents later) and from
   presents late for their refresh (more than a quarter of a frame after the
   one before: fps_limit, or 60 a second); a present more than two frames
   after the last starts its window of waits again, and is not late. With the
   present gate it sleeps after the present that ends a group (frames not
   shown do not present). The sleep counts as fps_limit sleep: it is not the
   frame's work (dynamic resolution, the frame pacing report). */
static bool g_pace_on;

void o2n_nvn_set_present_pacing(bool on)
{
    g_pace_on = on;
}

bool o2n_nvn_present_pacing(void)
{
    return g_pace_on;
}

static void present_pace(void)
{
    if (!g_pace_on) {
        return;
    }
    static uint32_t seen;
    static uint64_t last;
    static O2nPace pace;
    uint32_t fps = g_o2n_gfx.fps_limit ? g_o2n_gfx.fps_limit : 60u;
    uint32_t period_us = 1000000u / fps;
    uint64_t now = armGetSystemTick();
    uint64_t gap_us = last ? armTicksToNs(now - last) / 1000u : 0;
    last = now;
    bool late = false;
    if (gap_us > 2u * (uint64_t)period_us) {
        o2n_pace_restart(&pace);
    } else if (gap_us > (uint64_t)period_us + period_us / 4u) {
        late = true;
    }
    uint32_t seq = __atomic_load_n(&g_o2n_gfx.acq_seq, __ATOMIC_ACQUIRE);
    bool has_wait = seq != seen;
    uint64_t w_us = 0;
    if (has_wait) {
        seen = seq;
        w_us = armTicksToNs(__atomic_load_n(&g_o2n_gfx.acq_wait, __ATOMIC_RELAXED)) / 1000u;
    }
    uint32_t d_us = o2n_pace_step(&pace, has_wait, w_us, late, period_us);
    __atomic_store_n(&g_o2n_gfx.pace_now_us, d_us, __ATOMIC_RELAXED);
    __atomic_store_n(&g_o2n_gfx.pace_backoffs, pace.backoffs, __ATOMIC_RELAXED);
    if (!d_us) {
        return;
    }
    uint64_t t0 = armGetSystemTick();
    svcSleepThread((int64_t)d_us * 1000);
    uint64_t slept = armGetSystemTick() - t0;
    __atomic_add_fetch(&g_o2n_gfx.pace_ticks, slept, __ATOMIC_RELAXED);
    __atomic_add_fetch(&g_o2n_gfx.pace_presents, 1u, __ATOMIC_RELAXED);
    __atomic_add_fetch(&g_o2n_gfx.limit_ticks, slept, __ATOMIC_RELAXED);
}

/* --- gpu_frame_wait (nvn_priv.h NvnFrameFence) ------------------------------- */

uint32_t g_nvn_fw_mode;
NvnFrameFence g_nvn_fw[NVN_FW_SLOTS];
NvnFrameWaitStats g_nvn_fw_st;

void o2n_nvn_set_frame_wait(uint32_t mode)
{
    __atomic_store_n(&g_nvn_fw_mode, mode <= 2 ? mode : 0u, __ATOMIC_RELEASE);
}

/* A fence that does not pass in this long is given up on (counted). */
#define FW_LIMIT_NS (100ull * 1000000ull)

/* After present n was queued: the GPU must have finished the work before
   present n - 1 (gpu_frame_wait on), or that it had not is counted (count). */
static void frame_wait(uint32_t n)
{
    uint64_t at;
    const uint32_t mode = __atomic_load_n(&g_nvn_fw_mode, __ATOMIC_ACQUIRE);
    if (!mode || n < 2) {
        return;
    }
    __atomic_add_fetch(&g_nvn_fw_st.presents, 1, __ATOMIC_RELAXED);
    int r = frame_fence_passed(g_nvn_fw, n - 1, &at);
    if (r == 1) {
        return;
    }
    __atomic_add_fetch(&g_nvn_fw_st.not_done, 1, __ATOMIC_RELAXED);
    if (r < 0) {
        __atomic_add_fetch(&g_nvn_fw_st.not_replayed, 1, __ATOMIC_RELAXED);
    }
    if (mode != 2) {
        return;
    }
    const uint64_t t0 = armGetSystemTick();
    for (;;) {
        uint64_t spent = armTicksToNs(armGetSystemTick() - t0);
        if (spent >= FW_LIMIT_NS || o2n_gfx_stuck()) {
            __atomic_add_fetch(&g_nvn_fw_st.gave_up, 1, __ATOMIC_RELAXED);
            break;
        }
        if (r < 0) {
            o2n_gfx_kick();
        }
        if (spent >= SYNC_SPIN_NS) {
            svcSleepThread((int64_t)SYNC_LOOK_NS);
        }
        r = frame_fence_passed(g_nvn_fw, n - 1, &at);
        if (r == 1) {
            break;
        }
    }
    const uint64_t dt = armGetSystemTick() - t0;
    __atomic_add_fetch(&g_nvn_fw_st.wait_ticks, dt, __ATOMIC_RELAXED);
    if (dt > __atomic_load_n(&g_nvn_fw_st.wait_max, __ATOMIC_RELAXED)) {
        __atomic_store_n(&g_nvn_fw_st.wait_max, dt, __ATOMIC_RELAXED);
    }
    /* Counted as a wait for the display (the frame pacing report). */
    __atomic_fetch_add(&g_nvn_wait_ticks[0], dt, __ATOMIC_RELAXED);
}

static void nvnQueuePresentTexture(NvnQueue *q, NvnWin *w, int idx)
{
    FIRST("nvnQueuePresentTexture");
    if (!queue_ok(q) || w->magic != NVN_WIN_MAGIC) {
        return;
    }
    if (g_pg_on || g_fs_on) {
        ft_ev(FT_PRESENT, 0, 0);
    } else {
        ft_present();
    }
    w->presents++;
    __atomic_store_n(&g_submits_since_present, 0, __ATOMIC_RELAXED);
    /* Which thread presents, for the freeze samples (stall.c); checked
       again every 256 presents in case another thread takes over. */
    if ((w->presents & 255) == 1) {
        uint64_t tid = 0;
        if (svcGetThreadId(&tid, CUR_THREAD_HANDLE) == 0) {
            __atomic_store_n(&g_o2n_gfx.present_tid, tid, __ATOMIC_RELAXED);
        }
    }
    /* The gate times this thread's SVCs (the frame pacing report). */
    __atomic_store_n(&g_o2n_frame_tls, tls_self(), __ATOMIC_RELAXED);
    /* The presenting thread's own CPU time from one present to the next
       (the frame pacing report): close to the time between presents, that
       thread is what limits the frame rate; its waits and the fps_limit
       sleep do not count. */
    static uint64_t last_cpu, last_tid;
    uint64_t cpu = 0, tid = 0;
    if (R_SUCCEEDED(svcGetInfo(&cpu, InfoType_ThreadTickCount, CUR_THREAD_HANDLE, UINT64_MAX)) &&
        R_SUCCEEDED(svcGetThreadId(&tid, CUR_THREAD_HANDLE))) {
        if (tid == last_tid && cpu >= last_cpu) {
            __atomic_add_fetch(&g_o2n_gfx.present_cpu, cpu - last_cpu, __ATOMIC_RELAXED);
        }
        if (g_pg_on && g_pg_show_t0 && tls_self() == __atomic_load_n(&g_pg_thread, __ATOMIC_ACQUIRE)) {
            if (cpu >= g_pg_show_t0) {
                __atomic_add_fetch(&g_o2n_gfx.present_show_cpu, cpu - g_pg_show_t0,
                                   __ATOMIC_RELAXED);
            }
            g_pg_show_t0 = 0;
        }
        last_cpu = cpu;
        last_tid = tid;
    }
    const NvnWinHost *wh = &g_nvn.wins[w->slot - 1];
    int32_t interval = wh->interval;
    present_limit(interval);
    live_step();
    if (g_pg_on && tls_self() == __atomic_load_n(&g_pg_thread, __ATOMIC_ACQUIRE)) {
        /* A present ends the frame: a frame the gate did not show never
           presents, so this only guards against a game that does. */
        __atomic_store_n(&g_pg_skip, 0u, __ATOMIC_RELEASE);
    }
    /* The gate group this present ends is taken now: queued, the present
       may run after the gate has begun the next frame. So are the window's
       crop and present interval (as the console takes them at the present):
       a[2] holds the interval above the texture index, a[4] and a[5] the
       crop (x, y and width, height). A frame of several steps (frame_steps)
       is held for the refreshes fps_limit asks for, whatever a gate said
       before it; its steps go along for the frame pacing report. */
    uint64_t hold = nvn_pgate_group();
    uint32_t steps = steps_take();
    if (g_fs_on) {
        __atomic_add_fetch(&g_fs_presents, 1u, __ATOMIC_RELAXED);
    }
    if (steps) {
        hold = NVN_PRESENT_PACK(g_fs.k_min, steps);
    }
    NvnCall c = {.op = NC_PRESENT,
                 .a = {q->slot, w->slot, (uint32_t)idx | (uint64_t)(uint32_t)interval << 32,
                       hold,
                       (uint32_t)wh->crop[0] | (uint64_t)(uint32_t)wh->crop[1] << 32,
                       (uint32_t)wh->crop[2] | (uint64_t)(uint32_t)wh->crop[3] << 32}};
    present_room();
    static uint32_t fw_n;
    const uint32_t fn = ++fw_n;
    bool posted = post(&c, NULL, 0, 3);
    if (!posted) {
        rpc(&c);
    }
    static bool present_done;
    if (!__atomic_exchange_n(&present_done, true, __ATOMIC_RELAXED)) {
        O2N_INFO("NVN: first nvnQueuePresentTexture %s (idx %d)",
                 posted ? "posted" : "completed", idx);
    }
    frame_wait(fn);
    present_pace();
}

/* --- command buffers ------------------------------------------------------------------------ */

#define CB(c) ((O2nNvnCmd *)(c))

static bool nvnCommandBufferInitialize(O2nNvnCmd *c, void *d)
{
    if (!c) {
        return false;
    }
    FIRST("nvnCommandBufferInitialize");
    o2n_nvn_cmd_init(c, d);
    return true;
}

static void nvnCommandBufferFinalize(O2nNvnCmd *c)
{
    if (!c) {
        return;
    }
    if (c->drops) {
        O2N_ERR("NVN: a command buffer dropped %u record(s) for lack of memory", c->drops);
    }
    if (c->cb_skipped) {
        O2N_INFO("NVN: a command buffer did not call its memory callback %u time(s): the game "
                 "had turned it off",
                 c->cb_skipped);
    }
    o2n_nvn_cmd_fini(c);
}

static void nvnCommandBufferSetMemoryCallback(O2nNvnCmd *c, O2nNvnMemCb cb)
{
    o2n_nvn_cmd_set_callback(c, cb);
}

static void nvnCommandBufferSetMemoryCallbackData(O2nNvnCmd *c, void *d)
{
    o2n_nvn_cmd_set_callback_data(c, d);
}

static void nvnCommandBufferAddCommandMemory(O2nNvnCmd *c, const NvnPool *p, int64_t off,
                                             size_t n)
{
    if (!c) {
        return;
    }
    if (p && off >= 0 && (uint64_t)off < p->size && n > p->size - (uint64_t)off) {
        /* A chunk that runs past the pool's end: a game engine may round
           every chunk up to 0x200 bytes, the pool's last one too (0x1c0
           bytes at 0x1e40 of 0x2000 added as 0x200), and the Switch 2
           driver does not check. The part inside the pool is used; refused
           whole, the command buffer would drop records. */
        static uint32_t clipped;
        if (__atomic_fetch_add(&clipped, 1, __ATOMIC_RELAXED) < 4) {
            O2N_INFO("NVN: command memory runs past its pool (pool %u of 0x%lx bytes, offset "
                     "0x%lx, size 0x%lx): the 0x%lx bytes inside it are used",
                     p->slot, (unsigned long)p->size, (unsigned long)off, (unsigned long)n,
                     (unsigned long)(p->size - (uint64_t)off));
        }
        n = (size_t)(p->size - (uint64_t)off);
    }
    if (!p || !p->mem || off < 0 || (uint64_t)off > p->size || n > p->size - (uint64_t)off) {
        static uint32_t told;
        if (__atomic_fetch_add(&told, 1, __ATOMIC_RELAXED) < 4) {
            O2N_ERR("NVN: command memory outside its pool (pool %u of 0x%lx bytes, %s; offset "
                    "0x%lx, size 0x%lx); called from 0x%lx",
                    p ? p->slot : 0, (unsigned long)(p ? p->size : 0),
                    !p ? "null" : p->magic == NVN_POOL_MAGIC ? "initialized" : "not initialized",
                    (unsigned long)off, (unsigned long)n,
                    (unsigned long)(uintptr_t)__builtin_return_address(0));
        }
        return;
    }
    NvnPoolHost *h = pool_host(p);
    if (h && !__atomic_load_n(&h->cmdmem, __ATOMIC_RELAXED)) {
        note_shader_pool_data(p);
        range_note_buffer(p, off, n);
        __atomic_store_n(&h->cmdmem, true, __ATOMIC_RELAXED);
    }
    o2n_nvn_cmd_add_command(c, p->mem + off, n);
}

static void nvnCommandBufferAddControlMemory(O2nNvnCmd *c, void *m, size_t n)
{
    o2n_nvn_cmd_add_control(c, m, n);
}

static void nvnCommandBufferBeginRecording(O2nNvnCmd *c)
{
    ft_count(FT_REC_BEGIN);
    o2n_nvn_cmd_begin(c);
}

static uint64_t nvnCommandBufferEndRecording(O2nNvnCmd *c)
{
    ft_count(FT_REC_END);
    uint64_t h = o2n_nvn_cmd_end(c);
    if (!h) {
        ONCE("NVN: a recording ended with no control memory for its end; handle 0");
    }
    return o2n_nvn_cmd_tag_deferred(c, h);
}

static size_t nvnCommandBufferGetCommandMemoryUsed(const O2nNvnCmd *c)
{
    return (size_t)c->cmd_used;
}

static size_t nvnCommandBufferGetControlMemoryUsed(const O2nNvnCmd *c)
{
    return (size_t)c->ctl_used;
}

static void nvnCommandBufferSetRecordingMode(O2nNvnCmd *c, int mode)
{
    (void)c;
    /* The recorder here has one record format, so the mode is ignored. What
       the modes change on the Switch 2 is not known; the mode the game asks
       for is logged once. */
    NOTE_ONCE("NVN: command buffer recording mode %d requested; ignored (the recorder has one "
              "mode)",
              mode);
}

/* NVN2: which pipeline the next draws use. The Switch 2 driver writes the
   mode into a 3D class method (0xe26, then 0 into 0xe3e). Games pass 0 for
   programs without a mesh stage, 1 with task and mesh stages and 2 with a
   mesh stage only, after each program bind. 0 is the vertex pipeline, the
   only one the Switch 1 GPU has: nothing to do. The others need mesh shaders,
   which the Switch 1 GPU lacks: said once (the draws of such programs are
   left out by DrawMeshTasks). */
static void nvnCommandBufferSetGeometryProcessingMode(O2nNvnCmd *c, int mode)
{
    (void)c;
    if (mode != 0) {
        static bool once;
        if (!__atomic_exchange_n(&once, true, __ATOMIC_RELAXED)) {
            O2N_ERR("NVN: geometry processing mode %d (a mesh shader pipeline): no mesh "
                    "shaders on the Switch 1 GPU; the vertex pipeline stays",
                    mode);
        }
    }
}

static void nvnCommandBufferSetCopyRowStride(O2nNvnCmd *c, int64_t s)
{
    c->copy_row = s;
}

static void nvnCommandBufferSetCopyImageStride(O2nNvnCmd *c, int64_t s)
{
    c->copy_image = s;
}

#define PUT(c, op, T) ((T *)o2n_nvn_cmd_put(CB(c), op, sizeof(T)))

static void target(RecTarget *t, const NvnTex *tex, const NvnView *v)
{
    tiled_use(tex);
    t->tex = tex && tex->magic == NVN_TEX_MAGIC ? tex->slot : 0;
    if (g_nvn_tiled_use && t->tex) {
        const NvnTexHost *host = nvn_tex_host(t->tex);
        if (!host || __atomic_load_n(&host->pending_raw_swap, __ATOMIC_ACQUIRE)) {
            t->tex = 0;
        }
    }
    t->generation = t->tex ? tex->generation : 0;
    if (v) {
        o2n_memcpy(&t->view, v, sizeof(t->view));
    } else {
        o2n_memset(&t->view, 0, sizeof(t->view));
    }
}

static void nvnCommandBufferSetRenderTargets(O2nNvnCmd *c, int n, const NvnTex *const *ct,
                                             const NvnView *const *cv, const NvnTex *dt,
                                             const NvnView *dv)
{
    if (n < 0 || n > 8) {
        n = n < 0 ? 0 : 8;
    }
    RecRenderTargets *r = PUT(c, OP_RENDER_TARGETS, RecRenderTargets);
    if (!r) {
        return;
    }
    r->ncolor = (uint32_t)n;
    r->reserved = 0;
    raw_drop(dt, true);
    for (int i = 0; i < n && ct; i++) {
        raw_drop(ct[i], true);
    }
    target(&r->depth, dt, dv);
    for (int i = 0; i < 8; i++) {
        target(&r->color[i], i < n && ct ? ct[i] : 0, i < n && cv ? cv[i] : 0);
    }
}

static void put_floats(O2nNvnCmd *c, uint32_t op, int first, int n, const float *v, int per)
{
    if (n <= 0 || first < 0 || first >= 16 || n > 16 - first || !v) {
        return;
    }
    RecFloats *r = o2n_nvn_cmd_put(c, op, 8 + (uint32_t)(n * per) * 4);
    if (!r) {
        return;
    }
    r->first = (uint32_t)first;
    r->n = (uint32_t)n;
    o2n_memcpy(r->v, v, (size_t)(n * per) * 4);
}

/* With diagnostics on, the first 16 viewport sizes at least 320 wide and
   near 16:9 (a scene, not a shadow map or a cube face): where
   the game set each (lr, then its callers from fp; raw addresses, as game
   threads may not name modules: subtract the log's "mapped main at"), to
   find the code that picks a scene size. */
static void viewport_seen(const float *v, uint64_t lr, const void *fp)
{
    static uint32_t seen[16], nseen;
    if (!v || !g_o2n_gfx.diagnostics) {
        return;
    }
    uint32_t key = (uint32_t)v[2] << 16 | ((uint32_t)v[3] & 0xffff);
    uint32_t n = __atomic_load_n(&nseen, __ATOMIC_RELAXED);
    float d = v[2] * 9.0f - v[3] * 16.0f;
    if (v[2] < 320.0f || n >= 16 || d * d > v[2] * v[2] * 2.0f) {
        return;
    }
    for (uint32_t i = 0; i < n; i++) {
        if (seen[i] == key) {
            return;
        }
    }
    uint32_t i = __atomic_fetch_add(&nseen, 1, __ATOMIC_RELAXED);
    if (i >= 16) {
        return;
    }
    seen[i] = key;
    uint64_t up[NVN_TEX_CALLERS] = {0};
    game_callers(fp, up, NVN_TEX_CALLERS);
    O2N_INFO("NVN: viewport %ux%u at %u,%u first set from 0x%lx < 0x%lx < 0x%lx < 0x%lx < "
             "0x%lx (raw addresses)",
             (unsigned)v[2], (unsigned)v[3], (unsigned)v[0], (unsigned)v[1], (unsigned long)lr,
             (unsigned long)up[0], (unsigned long)up[1], (unsigned long)up[2],
             (unsigned long)up[3]);
}

static void nvnCommandBufferSetViewports(O2nNvnCmd *c, int first, int n, const float *v)
{
    if (v && first == 0 && n > 0 && n <= 16) {
        viewport_seen(v, (uint64_t)(uintptr_t)__builtin_return_address(0),
                      __builtin_frame_address(0));
    }
    put_floats(c, OP_VIEWPORTS, first, n, v, 4);
}

static void nvnCommandBufferSetViewport(O2nNvnCmd *c, int x, int y, int w, int h)
{
    float v[4] = {(float)x, (float)y, (float)w, (float)h};
    viewport_seen(v, (uint64_t)(uintptr_t)__builtin_return_address(0),
                  __builtin_frame_address(0));
    put_floats(c, OP_VIEWPORTS, 0, 1, v, 4);
}

static void nvnCommandBufferSetDepthRanges(O2nNvnCmd *c, int first, int n, const float *r)
{
    put_floats(c, OP_DEPTH_RANGES, first, n, r, 2);
}

static void nvnCommandBufferSetDepthRange(O2nNvnCmd *c, float n_, float f)
{
    float r[2] = {n_, f};
    put_floats(c, OP_DEPTH_RANGES, 0, 1, r, 2);
}

static void nvnCommandBufferSetScissors(O2nNvnCmd *c, int first, int n, const int *r)
{
    put_floats(c, OP_SCISSORS, first, n, (const float *)r, 4);
}

static void nvnCommandBufferSetScissor(O2nNvnCmd *c, int x, int y, int w, int h)
{
    int r[4] = {x, y, w, h};
    put_floats(c, OP_SCISSORS, 0, 1, (const float *)r, 4);
}

static void nvnCommandBufferClearColor(O2nNvnCmd *c, int index, const float *rgba, int mask)
{
    if (!rgba || index < 0 || index >= 8) {
        return;
    }
    RecClearColor *r = PUT(c, OP_CLEAR_COLOR, RecClearColor);
    if (!r) {
        return;
    }
    r->index = (uint32_t)index;
    r->mask = (uint32_t)mask;
    o2n_memcpy(r->rgba, rgba, 16);
}

static void nvnCommandBufferClearDepthStencil(O2nNvnCmd *c, float depth, uint32_t dmask,
                                              int stencil, int smask)
{
    RecClearDs *r = PUT(c, OP_CLEAR_DS, RecClearDs);
    if (!r) {
        return;
    }
    r->depth = depth;
    r->depth_mask = dmask;
    r->stencil = (uint32_t)stencil;
    r->stencil_mask = (uint32_t)smask;
}

static void nvnCommandBufferBindProgram(O2nNvnCmd *c, const NvnProg *p, int stages)
{
    RecProgram *r = PUT(c, OP_PROGRAM, RecProgram);
    if (!r) {
        return;
    }
    r->prog = p && p->magic == NVN_PROG_MAGIC ? p->slot : 0;
    r->stages = (uint32_t)stages;
    r->identity = r->prog ? p->identity : 0;
}

_Static_assert(sizeof(RecBuffer) == O2N_NVN_BIND_PAYLOAD, "o2n_nvn_cmd_put_bind");

static void put_buffer(O2nNvnCmd *c, uint32_t op, int st, int i, uint64_t a, size_t n)
{
    static bool noted[3];
    uint32_t stage = (uint32_t)st;
    /* A uniform or storage buffer bind only sets the slot for the draws and
       dispatches after it: one over the same slot's bind just before. The
       replay leaves out a vertex buffer bind that no draw uses. */
    bool set = op != OP_VBUF && stage < NVN_STAGES && (uint32_t)i < 16;
    uint8_t key = (uint8_t)(1u + (op == OP_SSBO ? 128u : 0u) + stage * 16u + (uint32_t)i);
    RecBuffer *r = set ? o2n_nvn_cmd_put_bind(CB(c), op, key) : PUT(c, op, RecBuffer);
    if (!r) {
        return;
    }
    uint32_t k = op == OP_UBO ? 0 : op == OP_SSBO ? 1 : 2;
    static const char *const what[3] = {"uniform buffer bind", "storage buffer bind",
                                        "vertex buffer bind"};
    r->stage = stage;
    r->slot = (uint32_t)i;
    r->addr = game_buf_addr(a, n, what[k], &noted[k]);
    r->size = n;
}

static void nvnCommandBufferBindUniformBuffer(O2nNvnCmd *c, int st, int i, uint64_t a, size_t n)
{
    put_buffer(c, OP_UBO, st, i, a, n);
}

static void nvnCommandBufferBindStorageBuffer(O2nNvnCmd *c, int st, int i, uint64_t a, size_t n)
{
    put_buffer(c, OP_SSBO, st, i, a, n);
}

static void nvnCommandBufferBindVertexBuffer(O2nNvnCmd *c, int i, uint64_t a, size_t n)
{
    put_buffer(c, OP_VBUF, 0, i, a, n);
}

static void put_handle(O2nNvnCmd *c, uint32_t op, int st, int i, uint64_t h)
{
    RecHandle *r = PUT(c, op, RecHandle);
    if (!r) {
        return;
    }
    r->stage = (uint32_t)st;
    r->slot = (uint32_t)i;
    r->handle = h;
}

static void nvnCommandBufferBindTexture(O2nNvnCmd *c, int st, int i, uint64_t h)
{
    put_handle(c, OP_TEXTURE, st, i, h);
}

static void nvnCommandBufferBindImage(O2nNvnCmd *c, int st, int i, uint64_t h)
{
    put_handle(c, OP_IMAGE, st, i, h);
}

static void put_words(O2nNvnCmd *c, uint32_t op, int n, const void *w, uint32_t per)
{
    if (!c || n < 0 || n > 32 || (n && !w)) {
        return;
    }
    RecWords *r = o2n_nvn_cmd_put(c, op, 8 + (uint32_t)n * per * 4);
    if (!r) {
        return;
    }
    r->n = (uint32_t)n;
    r->id = 0;
    if (n) {
        o2n_memcpy(r->words, w, (size_t)n * per * 4);
    }
}

/* A vertex attribute or stream state: its number (o2n/vstates.h), or its
   words when it has none. */
static void put_vstate(O2nNvnCmd *c, uint32_t op, int n, const void *w, uint32_t per)
{
    const uint32_t id = n > 0 && n <= 32 ? o2n_vstate_id(w, (uint32_t)n * per) : 0;
    if (!id) {
        put_words(c, op, n, w, per);
        return;
    }
    RecWords *r = PUT(c, op, RecWords);
    if (r) {
        r->n = (uint32_t)n;
        r->id = id;
    }
}

/* NVN2 push constants: (command buffer, block, byte offset, size, data), as
   games call it (an upscaler may push the size of its target and two
   rectangles). The bytes go into block `block` of the graphics stages' or of
   compute's group (RecPush). */
static void *put_defer(O2nNvnCmd *c, uint32_t op, size_t payload, size_t at, size_t n,
                       const void *src);

static void push_const(O2nNvnCmd *c, uint16_t compute, uint64_t block, uint64_t off, uint64_t n,
                       const void *data, bool defer)
{
    uint64_t at = block * O2N_PUSH_BLOCK + off;
    if (!data || !n || block >= O2N_PUSH_GROUP / O2N_PUSH_BLOCK || off >= O2N_PUSH_GROUP ||
        at >= O2N_PUSH_GROUP || n > O2N_PUSH_GROUP - at) {
        ONCE("NVN: push constants into block %lu at 0x%lx (0x%lx bytes): outside the 8 blocks "
             "of 0x100 bytes; dropped",
             (unsigned long)block, (unsigned long)off, (unsigned long)n);
        return;
    }
    if (defer) {
        o2n_nvn_cmd_split(c);
    }
    RecPush *r = defer ? put_defer(c, OP_PUSH_CONST, sizeof(RecPush) + n, sizeof(RecPush), n, data)
                       : o2n_nvn_cmd_put(c, OP_PUSH_CONST, sizeof(RecPush) + (uint32_t)n);
    if (r) {
        r->compute = compute;
        r->offset = (uint16_t)at;
        r->size = (uint32_t)n;
        if (!defer) {
            o2n_memcpy(r->data, data, (size_t)n);
        }
    }
}

static void nvnCommandBufferPushGraphicsConstants(O2nNvnCmd *c, uint64_t block, uint64_t off,
                                                  uint64_t n, const void *data)
{
    push_const(c, 0, block, off, n, data, false);
}

static void nvnCommandBufferPushGraphicsConstantsDeferred(O2nNvnCmd *c, uint64_t block,
                                                          uint64_t off, uint64_t n,
                                                          const void *data)
{
    push_const(c, 0, block, off, n, data, true);
}

static void nvnCommandBufferPushComputeConstants(O2nNvnCmd *c, uint64_t block, uint64_t off,
                                                 uint64_t n, const void *data)
{
    push_const(c, 1, block, off, n, data, false);
}

static void nvnCommandBufferPushComputeConstantsDeferred(O2nNvnCmd *c, uint64_t block,
                                                         uint64_t off, uint64_t n,
                                                         const void *data)
{
    push_const(c, 1, block, off, n, data, true);
}

static void nvnCommandBufferBindVertexAttribState(O2nNvnCmd *c, int n,
                                                  const NvnVertexAttribState *s)
{
    put_vstate(c, OP_VATTRIB, n, s, 1);
}

static void nvnCommandBufferBindVertexStreamState(O2nNvnCmd *c, int n,
                                                  const NvnVertexStreamState *s)
{
    put_vstate(c, OP_VSTREAM, n, s, 2);
}

static void nvnCommandBufferBindBlendState(O2nNvnCmd *c, const NvnBlendState *s)
{
    put_words(c, OP_BLEND, 1, s, 2);
}

static void nvnCommandBufferBindColorState(O2nNvnCmd *c, const NvnColorState *s)
{
    put_words(c, OP_COLOR, 1, s, 1);
}

static void nvnCommandBufferBindChannelMaskState(O2nNvnCmd *c, const NvnChannelMaskState *s)
{
    put_words(c, OP_CHMASK, 1, s, 1);
}

static void nvnCommandBufferBindDepthStencilState(O2nNvnCmd *c, const NvnDepthStencilState *s)
{
    put_words(c, OP_DEPTH_STENCIL, 1, s, 2);
}

static void nvnCommandBufferBindPolygonState(O2nNvnCmd *c, const NvnPolygonState *s)
{
    put_words(c, OP_POLYGON, 1, s, 1);
}

static void nvnCommandBufferBindMultisampleState(O2nNvnCmd *c, const NvnMultisampleState *s)
{
    put_words(c, OP_MULTISAMPLE, 1, s, 2);
}

static void put_pool(O2nNvnCmd *c, uint32_t op, const NvnDescPool *dp)
{
    if (!desc_storage(dp)) {
        ONCE("NVN: binding an uninitialized texture or sampler pool");
        /* Invalidate the previous set even when there is no GPU address. */
        RecPool *r = PUT(c, op, RecPool);
        if (r) {
            o2n_memset(r, 0, sizeof(*r));
        }
        return;
    }
    /* 32-byte descriptors (texture and sampler alike). */
    uint64_t gpu =
        data_addr(dp->pool, dp->off, (uint64_t)(dp->n > 0 ? dp->n : 1) * 32u, false);
    RecPool *r = PUT(c, op, RecPool);
    if (!r) {
        return;
    }
    r->addr = gpu;
    r->n = (uint32_t)dp->n;
    r->slot = dp->pool->slot;
    r->serial = dp->pool_serial;
}

static void nvnCommandBufferSetTexturePool(O2nNvnCmd *c, const NvnDescPool *p)
{
    put_pool(c, OP_TEX_POOL, p);
}

static void nvnCommandBufferSetSamplerPool(O2nNvnCmd *c, const NvnDescPool *p)
{
    put_pool(c, OP_SAMP_POOL, p);
}

static void put_draw(O2nNvnCmd *c, int pr, int first, int n, int bi, int inst)
{
    RecDraw *r = PUT(c, OP_DRAW, RecDraw);
    if (!r) {
        return;
    }
    r->prim = (uint32_t)pr;
    r->first = (uint32_t)first;
    r->count = (uint32_t)n;
    r->base_instance = (uint32_t)bi;
    r->instances = (uint32_t)inst;
    r->reserved = 0;
}

static void nvnCommandBufferDrawArrays(O2nNvnCmd *c, int pr, int first, int n)
{
    put_draw(c, pr, first, n, 0, 1);
}

static void nvnCommandBufferDrawArraysInstanced(O2nNvnCmd *c, int pr, int first, int n, int bi,
                                                int inst)
{
    put_draw(c, pr, first, n, bi, inst);
}

/* Bytes per index of NVN index type it (unsigned byte, short, int). */
static uint64_t idx_size(int it)
{
    return it == 0 ? 1 : it == 1 ? 2 : 4;
}

/* The index bytes from ib that indexed draws whose arguments lie at the
   game's address ind (nd of them, stride apart: count, instance count,
   first index, ...) read, from the arguments as the CPU sees them now; 1
   when they cannot be read here or name bytes no pool holds whole. The GPU
   may write the arguments later (a culling pass may set the instance
   counts). */
static uint64_t ind_idx_bytes(uint64_t ib, uint64_t ind, int it, uint32_t nd, uint64_t stride)
{
    uint64_t off = 0, hi = 0;
    bool cross;
    if (!cpu_grain_hit(ind) || o2n_nvn_gpu_given(ind)) {
        return 1; /* a GPU address: its bytes are not at that number on the CPU */
    }
    uint32_t slot = o2n_nvn_cpu_pool(ind, (nd - 1) * stride + 12, &off, &cross);
    if (!slot || (g_nvn.pools[slot - 1].flags & NVN_POOL_CPU_NO_ACCESS)) {
        return 1;
    }
    for (uint32_t i = 0; i < nd; i++) {
        const volatile uint32_t *w = (const volatile uint32_t *)(uintptr_t)(ind + i * stride);
        uint64_t end = ((uint64_t)w[2] + w[0]) * idx_size(it);
        hi = end > hi ? end : hi;
    }
    if (!hi || !o2n_nvn_cpu_pool(ib, hi, &off, &cross)) {
        return 1;
    }
    return hi;
}

static void put_draw_idx(O2nNvnCmd *c, int pr, int it, int n, uint64_t ib, int bv, int bi,
                         int inst)
{
    static bool noted;
    RecDrawIdx *r = PUT(c, OP_DRAW_IDX, RecDrawIdx);
    if (!r) {
        return;
    }
    /* Over all the indices the draw reads: the GPU block picked for its
       first byte alone can end before the last index. */
    ib = game_idx_addr(ib, n > 0 ? (uint64_t)n * idx_size(it) : 1,
                       "indexed draw's index buffer", &noted);
    r->prim = (uint32_t)pr;
    r->type = (uint32_t)it;
    r->count = (uint32_t)n;
    r->base_vertex = bv;
    r->base_instance = (uint32_t)bi;
    r->instances = (uint32_t)inst;
    r->ib = ib;
}

static void nvnCommandBufferDrawElements(O2nNvnCmd *c, int pr, int it, int n, uint64_t ib)
{
    put_draw_idx(c, pr, it, n, ib, 0, 0, 1);
}

static void nvnCommandBufferDrawElementsBaseVertex(O2nNvnCmd *c, int pr, int it, int n,
                                                   uint64_t ib, int bv)
{
    put_draw_idx(c, pr, it, n, ib, bv, 0, 1);
}

static void nvnCommandBufferDrawElementsInstanced(O2nNvnCmd *c, int pr, int it, int n,
                                                  uint64_t ib, int bv, int bi, int inst)
{
    put_draw_idx(c, pr, it, n, ib, bv, bi, inst);
}

static bool g_noted_ind, g_noted_ind_ib;

static void nvnCommandBufferDrawArraysIndirect(O2nNvnCmd *c, int pr, uint64_t ind)
{
    RecDrawIndirect *r = PUT(c, OP_DRAW_INDIRECT, RecDrawIndirect);
    if (r) {
        r->prim = (uint32_t)pr;
        r->type = 0;
        r->ib = 0;
        r->indirect = game_buf_addr(ind, 16, "indirect draw's arguments", &g_noted_ind);
    }
}

static void nvnCommandBufferDrawElementsIndirect(O2nNvnCmd *c, int pr, int it, uint64_t ib,
                                                 uint64_t ind)
{
    RecDrawIndirect *r = PUT(c, OP_DRAW_IDX_INDIRECT, RecDrawIndirect);
    if (r) {
        r->prim = (uint32_t)pr;
        r->type = (uint32_t)it;
        r->ib = game_idx_addr(ib, ind_idx_bytes(ib, ind, it, 1, 20),
                              "indirect draw's index buffer", &g_noted_ind_ib);
        r->indirect = game_buf_addr(ind, 20, "indirect draw's arguments", &g_noted_ind);
    }
}

static void nvnCommandBufferDispatchCompute(O2nNvnCmd *c, int x, int y, int z)
{
    RecWords *r = o2n_nvn_cmd_put(c, OP_DISPATCH, 8 + 12);
    if (r) {
        r->n = 3;
        r->words[0] = (uint32_t)x;
        r->words[1] = (uint32_t)y;
        r->words[2] = (uint32_t)z;
    }
}

static void nvnCommandBufferBarrier(O2nNvnCmd *c, int bits)
{
    RecWords *r = o2n_nvn_cmd_put(c, OP_BARRIER, 8 + 4);
    if (r) {
        r->n = 1;
        r->words[0] = (uint32_t)bits;
    }
}

static void nvnCommandBufferFenceSync(O2nNvnCmd *c, NvnSync *s, int cond, int flags)
{
    (void)cond;
    (void)flags;
    uint32_t slot = sync_slot(s);
    RecWords *r = o2n_nvn_cmd_put(c, OP_FENCE, 8 + 4);
    if (r) {
        if (slot) {
            __atomic_store_n(&g_nvn.syncs[slot - 1].recorded, true, __ATOMIC_RELEASE);
        }
        r->n = 1;
        r->words[0] = slot;
        if (slot) {
            /* A wait on it waits for queued work from now on: the submit
               of this command buffer may be queued (NvnSyncHost). */
            __atomic_store_n(&g_nvn.syncs[slot - 1].cmd_fenced, 1u, __ATOMIC_RELEASE);
            sync_fenced(slot);
        }
    }
}

static void nvnCommandBufferWaitSync(O2nNvnCmd *c, const NvnSync *s)
{
    uint32_t slot = sync_slot(s);
    /* A window texture's sync whose present may still wait for a swapchain
       image (gpu_present_wait = game): the replay cannot run that present in
       the middle of a submit, so the recording thread waits for it here. */
    if (slot && __atomic_load_n(&g_nvn.syncs[slot - 1].state, __ATOMIC_ACQUIRE) == 3) {
        (void)present_sync_wait(&g_nvn.syncs[slot - 1], UINT64_MAX);
    }
    RecWords *r = o2n_nvn_cmd_put(c, OP_WAIT, 8 + 4);
    if (r) {
        r->n = 1;
        r->words[0] = slot;
    }
}

/* The bytes a copy between a buffer and region rg of texture t touches in
   the buffer (o2n_copy_extent): the copy strides, or the region packed. 0
   when the format has no image format. */
static uint64_t t2b_bytes(const NvnTex *t, const NvnCopyRegion *rg, int64_t row, int64_t image)
{
    const O2nNvnFormat *nf = t && t->magic == NVN_TEX_MAGIC ? o2n_nvn_format(t->format) : NULL;
    uint32_t bw = 0, bh = 0;
    uint32_t bpb = nf ? o2n_dk_format_block(nf->image, &bw, &bh) : 0;
    return rg ? o2n_copy_extent(rg->width, rg->height, rg->depth, bw, bh, bpb, row, image) : 0;
}

static void nvnCommandBufferCopyBufferToBuffer(O2nNvnCmd *c, uint64_t src, uint64_t dst, size_t n,
                                               int flags)
{
    static bool noted_src, noted_dst;
    src = game_buf_addr(src, n, "CopyBufferToBuffer source", &noted_src);
    dst = game_buf_addr(dst, n, "CopyBufferToBuffer destination", &noted_dst);
    pkg_copy(dst, n);
    raw_copy(dst, n, "CopyBufferToBuffer");
    RecCopyBuf *r = PUT(c, OP_COPY_BUF, RecCopyBuf);
    if (r) {
        r->src = src;
        r->dst = dst;
        r->size = n;
        r->flags = (uint32_t)flags;
        r->reserved = 0;
    }
}

/* True if [a, a + n) is mapped and readable (svcQueryMemory); else *bad is
   the first part that is not. */
static bool cc_readable(uint64_t a, uint64_t n, MemoryInfo *bad)
{
    for (uint64_t p = a; p < a + n;) {
        MemoryInfo mi = {0};
        u32 pi;
        if (R_FAILED(svcQueryMemory(&mi, &pi, p)) || mi.type == MemType_Unmapped ||
            !(mi.perm & Perm_R) || mi.addr + mi.size <= p) {
            *bad = mi;
            return false;
        }
        p = mi.addr + mi.size;
    }
    return true;
}

/* The pool (1-based slot) whose GPU block holds [gpu, gpu + n), *cpu the CPU
   address of gpu; 0 if none does. The GPU block index (lock-free; it keeps
   each block's pool offset) answers for whole-pool and range blocks alike;
   a pool's whole block is looked at when it cannot. *span: the index's
   answer (1 found, 0 none, -1 cannot say), *tag its pool. */
static uint32_t cc_gpu_pool(uint64_t gpu, uint64_t n, uint64_t *cpu, int *span, uint32_t *tag)
{
    O2nSpan sp = {0, 0, 0, 0};
    const int r = o2n_spanset_find_span(&g_nvn_gpu_spans, gpu, &sp);
    *span = r;
    *tag = r == 1 ? sp.tag : 0;
    if (r == 0) {
        return 0;
    }
    if (r == 1 && sp.aux != NVN_SPAN_OFF_NONE && sp.tag && sp.tag <= NVN_MAX_POOLS) {
        const NvnPoolHost *h = &g_nvn.pools[sp.tag - 1];
        const uint64_t off = (uint64_t)sp.aux << 12;
        if (__atomic_load_n(&h->used, __ATOMIC_ACQUIRE) && h->cpu && off <= h->size &&
            sp.hi - sp.lo <= h->size - off && n <= sp.hi - gpu) {
            *cpu = (uint64_t)(uintptr_t)h->cpu + off + (gpu - sp.lo);
            return sp.tag;
        }
        return 0;
    }
    for (uint32_t i = r == 1 && sp.tag ? sp.tag - 1 : 0,
                  top = r == 1 && sp.tag ? sp.tag : nvn_pools_top();
         i < top && i < NVN_MAX_POOLS; i++) {
        const NvnPoolHost *h = &g_nvn.pools[i];
        if (__atomic_load_n(&h->used, __ATOMIC_ACQUIRE) && h->cpu && h->gpu &&
            __atomic_load_n(&h->state, __ATOMIC_ACQUIRE) == 1 && gpu >= h->gpu &&
            gpu - h->gpu + n <= h->size) {
            *cpu = (uint64_t)(uintptr_t)h->cpu + (gpu - h->gpu);
            return i + 1;
        }
    }
    return 0;
}

/* The first few copies left out for each reason, logged. */
static void cc_skip(uint64_t *count, const char *why, uint64_t game, uint64_t src, uint64_t cpu,
                    uint64_t n, uint32_t slot, int span, uint32_t tag, const MemoryInfo *mi)
{
    if (__atomic_fetch_add(count, 1, __ATOMIC_RELAXED) >= 4) {
        return;
    }
    const NvnPoolHost *h = slot ? &g_nvn.pools[slot - 1] : NULL;
    O2N_INFO("NVN: copy check: a copy from 0x%lx (GPU 0x%lx, CPU 0x%lx, 0x%lx bytes) not "
             "checked when recorded: %s",
             (unsigned long)game, (unsigned long)src, (unsigned long)cpu, (unsigned long)n, why);
    O2N_INFO("NVN: copy check:   pool %u, flags 0x%x; GPU block index %d, pool %u; memory at "
             "0x%lx: type 0x%x, perm 0x%x, attr 0x%x",
             slot, h ? h->flags : 0, span, tag, mi ? (unsigned long)mi->addr : 0ul,
             mi ? mi->type : 0, mi ? mi->perm : 0, mi ? mi->attr : 0);
}

/* gpu_copy_check: the hash of a buffer-to-texture copy's source as the game
   left it when it recorded the copy (o2n/gfx.h o2n_nvn_set_copy_check). The
   game names the source by a GPU address (nvnBufferGetAddress gives its
   block's), or by a CPU address in a pool (src: what that resolved to).
   Without a hash the replay looks the source up itself. */
static void copy_check_note(RecCopyB2T *r, uint64_t game, uint64_t src, uint64_t n)
{
    r->check_slot = r->check_serial = 0;
    r->check_cpu = r->check_n = r->check_hash = r->check_k = 0;
    r->check_presents = 0;
    if (!__atomic_load_n(&g_nvn_copy_check, __ATOMIC_RELAXED) || !n) {
        return;
    }
    uint64_t off = 0, k = n < NVN_COPY_CHECK_MAX ? n : NVN_COPY_CHECK_MAX, cpu = game;
    r->check_k = k;
    r->check_presents = __atomic_load_n(&g_nvn_post.presents_posted, __ATOMIC_ACQUIRE);
    bool cross = false;
    int span = 0;
    uint32_t tag = 0;
    uint32_t slot = o2n_nvn_cpu_pool(game, k, &off, &cross);
    if (!slot) {
        cpu = 0;
        slot = cc_gpu_pool(src, k, &cpu, &span, &tag);
    }
    MemoryInfo mi;
    if (!slot) {
        cc_skip(&g_nvn_cc.no_pool, "no pool holds it", game, src, 0, k, 0, span, tag, NULL);
        return;
    }
    if (g_nvn.pools[slot - 1].flags & NVN_POOL_CPU_NO_ACCESS) {
        cc_skip(&g_nvn_cc.no_cpu, "its pool has no CPU access", game, src, cpu, k, slot, span,
                tag, NULL);
        return;
    }
    if (!cc_readable(cpu, k, &mi)) {
        cc_skip(&g_nvn_cc.unreadable, "its memory is not readable", game, src, cpu, k, slot,
                span, tag, &mi);
        return;
    }
    r->check_slot = slot;
    r->check_serial = g_nvn.pools[slot - 1].serial;
    r->check_cpu = cpu;
    r->check_n = k;
    r->check_hash = nvn_copy_hash((const uint8_t *)(uintptr_t)cpu, k);
}

/* Replay cannot dereference the guest texture or its pool object. */
void o2n_nvn_upload_written(const RecCopyB2T *upload)
{
    const RecTarget *dst = &upload->dst;
    const NvnTexHost *h = nvn_tex_host(dst->tex);
    if (!h || h->gen != dst->generation || !h->pool || h->pool > NVN_MAX_POOLS ||
        g_nvn.pools[h->pool - 1].serial != h->pool_serial) {
        return;
    }
    NvnPool pool = {.magic = NVN_POOL_MAGIC, .slot = h->pool};
    NvnTex t = {.magic = NVN_TEX_MAGIC, .slot = dst->tex, .generation = dst->generation,
                .pool = &pool, .off = h->poff, .storage_size = h->bytes, .format = h->format,
                .has_layout = upload->has_layout};
    pkg_tex_write(&t, "a GPU buffer-to-texture copy", NVN_WRITE_B2T);
}

static void nvnCommandBufferCopyBufferToTexture(O2nNvnCmd *c, uint64_t src, const NvnTex *t,
                                                const NvnView *v, const NvnCopyRegion *rg,
                                                int flags)
{
    static bool noted;
    const uint64_t game = src, n = t2b_bytes(t, rg, c->copy_row, c->copy_image);
    src = game_buf_addr(game, n, "CopyBufferToTexture source", &noted);
    if (!src || src == DK_GPU_ADDR_INVALID || !rg) {
        return;
    }
    RecCopyB2T *r = PUT(c, OP_COPY_B2T, RecCopyB2T);
    if (!r) {
        return;
    }
    r->src = src;
    r->row = c->copy_row;
    r->image = c->copy_image;
    target(&r->dst, t, v);
    o2n_memcpy(&r->r, rg, sizeof(r->r));
    r->flags = (uint32_t)flags;
    r->has_layout = t && t->has_layout;
    copy_check_note(r, game, src, n);
}

/* A whole level of a block-compressed texture copied into the same level
   of one some levels larger (o2n/levelshift.h): the copy goes to the level
   of the source's size. False: the source has no such level and the copy
   is left out. */
static bool t2t_level(const NvnTex *s, const RecTarget *st, const NvnCopyRegion *sr,
                      const NvnTex *d, RecTarget *dt, NvnCopyRegion *dr)
{
    if (!st->tex || !dt->tex || ((st->view.set | dt->view.set) & NVN_VIEW_FORMAT)) {
        return true;
    }
    uint32_t sbw, sbh, dbw, dbh, n = 0;
    uint32_t sl = (st->view.set & NVN_VIEW_LEVELS) ? st->view.base_level : 0;
    uint32_t dl = (dt->view.set & NVN_VIEW_LEVELS) ? dt->view.base_level : 0;
    o2n_nvn_block_size(s->format, &sbw, &sbh);
    o2n_nvn_block_size(d->format, &dbw, &dbh);
    if (sbw * sbh < 2 || sbw != dbw || sbh != dbh || sl != dl || s->width < 1 || s->height < 1 ||
        d->width < 1 || d->height < 1 || sr->x || sr->y || dr->x || dr->y ||
        sr->depth != dr->depth ||
        (uint32_t)sr->width != o2n_ls_side((uint32_t)s->width, sl) ||
        (uint32_t)sr->height != o2n_ls_side((uint32_t)s->height, sl) ||
        (uint32_t)dr->width != o2n_ls_side((uint32_t)d->width, dl) ||
        (uint32_t)dr->height != o2n_ls_side((uint32_t)d->height, dl)) {
        return true;
    }
    switch (o2n_level_shift((uint32_t)s->width, (uint32_t)s->height,
                            (uint32_t)(s->levels > 0 ? s->levels : 1), (uint32_t)d->width,
                            (uint32_t)d->height, (uint32_t)(d->levels > 0 ? d->levels : 1), sl,
                            &n)) {
    case O2N_LS_ASIS:
        return true;
    case O2N_LS_DROP:
        return false;
    }
    dt->view.set |= NVN_VIEW_LEVELS;
    dt->view.base_level = (uint8_t)(dl + n);
    dt->view.nlevels = 1;
    dr->width = sr->width;
    dr->height = sr->height;
    tex_skip(d, n);
    return true;
}

/* A texture-to-texture copy record; mark: REC_T2T_* (who made it). */
static void t2t_put(O2nNvnCmd *c, const NvnTex *s, const NvnView *sv, const NvnCopyRegion *sr,
                    const NvnTex *d, const NvnView *dv, const NvnCopyRegion *dr, int flags,
                    uint32_t mark)
{
    RecTarget st, dt;
    NvnCopyRegion dreg;
    target(&st, s, sv);
    target(&dt, d, dv);
    o2n_memcpy(&dreg, dr, sizeof(dreg));
    if (mark == REC_T2T_COPY && !t2t_level(s, &st, sr, d, &dt, &dreg)) {
        return;
    }
    pkg_tex_write(d, "a GPU texture-to-texture copy", NVN_WRITE_T2T);
    RecCopyT2T *r = PUT(c, OP_COPY_T2T, RecCopyT2T);
    if (!r) {
        return;
    }
    o2n_memcpy(&r->src, &st, sizeof(r->src));
    o2n_memcpy(&r->dst, &dt, sizeof(r->dst));
    o2n_memcpy(&r->sr, sr, sizeof(r->sr));
    o2n_memcpy(&r->dr, &dreg, sizeof(r->dr));
    r->flags = (uint32_t)flags;
    r->mark = mark;
}

static void nvnCommandBufferCopyTextureToTexture(O2nNvnCmd *c, const NvnTex *s,
                                                 const NvnView *sv, const NvnCopyRegion *sr,
                                                 const NvnTex *d, const NvnView *dv,
                                                 const NvnCopyRegion *dr, int flags)
{
    t2t_put(c, s, sv, sr, d, dv, dr, flags, REC_T2T_COPY);
}

static void nvnCommandBufferCopyTextureToBuffer(O2nNvnCmd *c, const NvnTex *t, const NvnView *v,
                                                const NvnCopyRegion *rg, uint64_t dst, int flags)
{
    uint64_t n = t2b_bytes(t, rg, c->copy_row, c->copy_image);
    static bool noted;
    dst = game_buf_addr(dst, n, "CopyTextureToBuffer destination", &noted);
    if (n) {
        pkg_copy(dst, n);
        raw_copy(dst, n, "CopyTextureToBuffer");
    }
    RecCopyT2B *r = PUT(c, OP_COPY_T2B, RecCopyT2B);
    if (!r) {
        return;
    }
    target(&r->src, t, v);
    o2n_memcpy(&r->r, rg, sizeof(r->r));
    r->flags = (uint32_t)flags;
    r->reserved = 0;
    r->dst = dst;
    r->row = c->copy_row;
    r->image = c->copy_image;
}

static void put2(O2nNvnCmd *c, uint32_t op, uint32_t a, uint32_t b, uint32_t d)
{
    RecWords *r = o2n_nvn_cmd_put(c, op, 8 + 12);
    if (r) {
        r->n = 3;
        r->words[0] = a;
        r->words[1] = b;
        r->words[2] = d;
    }
}

static void nvnCommandBufferSetPrimitiveRestart(O2nNvnCmd *c, uint32_t en, int idx)
{
    put2(c, OP_PRIM_RESTART, en, (uint32_t)idx, 0);
}

static void nvnCommandBufferSetPatchSize(O2nNvnCmd *c, int n)
{
    put2(c, OP_PATCH_SIZE, (uint32_t)n, 0, 0);
}

static void nvnCommandBufferSetRasterizerDiscard(O2nNvnCmd *c, uint32_t en)
{
    put2(c, OP_RAST_DISCARD, en, 0, 0);
}

static void nvnCommandBufferSetDepthBounds(O2nNvnCmd *c, uint32_t en, float n, float f)
{
    union {
        float f;
        uint32_t u;
    } a = {n}, b = {f};
    put2(c, OP_DEPTH_BOUNDS, (en & 0xFFu) != 0, a.u, b.u); /* NVNboolean: low byte */
}

/* Tiled cache (binning) control: recorded; the replay passes the action on
   only with gpu_tiled_cache (nvn_dk.c tc_action). Word 0: 0 an action
   (NVNtiledCacheAction in word 1), 1 a tile size (width, height). */
static void nvnCommandBufferSetTiledCacheAction(O2nNvnCmd *c, int action)
{
    put2(c, OP_TILED_CACHE, 0, (uint32_t)action, 0);
}

static void nvnCommandBufferSetTiledCacheTileSize(O2nNvnCmd *c, int w, int h)
{
    put2(c, OP_TILED_CACHE, 1, (uint32_t)w, (uint32_t)h);
}

static void nvnCommandBufferSetPolygonOffsetClamp(O2nNvnCmd *c, float fa, float un, float cl)
{
    union {
        float f;
        uint32_t u;
    } a = {fa}, b = {un}, d = {cl};
    put2(c, OP_POLY_OFFSET, a.u, b.u, d.u);
}

/* OP_STENCIL: words = {what (0 mask, 1 ref, 2 value mask), face, value} */
static void nvnCommandBufferSetStencilMask(O2nNvnCmd *c, int face, int m)
{
    put2(c, OP_STENCIL, 0, (uint32_t)face, (uint32_t)m);
}

static void nvnCommandBufferSetStencilRef(O2nNvnCmd *c, int face, int v)
{
    put2(c, OP_STENCIL, 1, (uint32_t)face, (uint32_t)v);
}

static void nvnCommandBufferSetStencilValueMask(O2nNvnCmd *c, int face, int m)
{
    put2(c, OP_STENCIL, 2, (uint32_t)face, (uint32_t)m);
}

static void nvnCommandBufferReportCounter(O2nNvnCmd *c, int type, uint64_t addr)
{
    /* Once the game records a non-timestamp counter, unseen culling cannot
       assume that graphics statistics are unobserved. No blocking lock. */
    if (type > 0 && type < 16) {
        __atomic_store_n(&g_nvn_graphics_counter_used, 1, __ATOMIC_RELEASE);
    }
    static bool noted;
    RecBuffer *r = PUT(c, OP_COUNTER, RecBuffer);
    if (r) {
        r->stage = (uint32_t)type;
        r->slot = 0;
        r->addr = game_buf_addr(addr, 16, "ReportCounter destination", &noted);
        r->size = 0;
    }
}

/* The same record with slot 1: reset the counter instead of reporting it. */
static void nvnCommandBufferResetCounter(O2nNvnCmd *c, int type)
{
    /* Once the game records a non-timestamp counter, unseen culling cannot
       assume that graphics statistics are unobserved. No blocking lock. */
    if (type > 0 && type < 16) {
        __atomic_store_n(&g_nvn_graphics_counter_used, 1, __ATOMIC_RELEASE);
    }
    RecBuffer *r = PUT(c, OP_COUNTER, RecBuffer);
    if (r) {
        r->stage = (uint32_t)type;
        r->slot = 1;
        r->addr = 0;
        r->size = 0;
    }
}

static void unsupported(O2nNvnCmd *c, uint32_t what)
{
    put2(c, OP_UNSUPPORTED, what, 0, 0);
}


static void nvnCommandBufferBeginTransformFeedback(O2nNvnCmd *c, uint64_t a)
{
    (void)a;
    unsupported(c, U_XFB_BEGIN);
}

static void nvnCommandBufferEndTransformFeedback(O2nNvnCmd *c, uint64_t a)
{
    (void)a;
    unsupported(c, U_XFB_END);
}

static void nvnCommandBufferBindTransformFeedbackBuffer(O2nNvnCmd *c, int i, uint64_t a, size_t n)
{
    (void)i;
    (void)a;
    (void)n;
    unsupported(c, U_XFB_BIND);
}

static void nvnCommandBufferDrawTransformFeedback(O2nNvnCmd *c, int m, uint64_t a)
{
    (void)m;
    (void)a;
    unsupported(c, U_XFB_DRAW);
}

/* --- more command buffer commands -------------------------------------------------------- */

/* NVNbufferRange */
typedef struct {
    uint64_t addr, size;
} NvnBufferRange;

#define NB(x) (((uint32_t)(x) & 0xFFu) != 0)

static int bind_count(int st, int first, int n, uint32_t limit)
{
    if ((unsigned)st >= NVN_STAGES || (unsigned)first >= limit || n <= 0) {
        return 0;
    }
    uint32_t room = limit - (uint32_t)first;
    return (uint32_t)n > room ? (int)room : n;
}

static void nvnCommandBufferBindUniformBuffers(O2nNvnCmd *c, int st, int first, int n,
                                               const NvnBufferRange *r)
{
    n = bind_count(st, first, n, 16);
    for (int i = 0; r && i < n; i++) {
        put_buffer(c, OP_UBO, st, first + i, r[i].addr, (size_t)r[i].size);
    }
}

static void nvnCommandBufferBindStorageBuffers(O2nNvnCmd *c, int st, int first, int n,
                                               const NvnBufferRange *r)
{
    n = bind_count(st, first, n, 16);
    for (int i = 0; r && i < n; i++) {
        put_buffer(c, OP_SSBO, st, first + i, r[i].addr, (size_t)r[i].size);
    }
}

static void nvnCommandBufferBindVertexBuffers(O2nNvnCmd *c, int first, int n,
                                              const NvnBufferRange *r)
{
    n = bind_count(0, first, n, 16);
    for (int i = 0; r && i < n; i++) {
        put_buffer(c, OP_VBUF, 0, first + i, r[i].addr, (size_t)r[i].size);
    }
}

static void nvnCommandBufferBindTextures(O2nNvnCmd *c, int st, int first, int n, const uint64_t *h)
{
    n = bind_count(st, first, n, 32);
    for (int i = 0; h && i < n; i++) {
        put_handle(c, OP_TEXTURE, st, first + i, h[i]);
    }
}

/* NVN2 deferred binds and pushes: the arguments of the plain calls, but the
   handles, buffer ranges or constants are read at submit, not when they are
   recorded. The Switch 2 driver reads them in nvnQueueSubmitCommands, so a
   game may rewrite them right after a submit. Each record keeps the game's
   address (RecDefer) and the records of one call begin a piece. A submit
   containing them completes replay before the caller can change the data. */
static void *put_defer(O2nNvnCmd *c, uint32_t op, size_t payload, size_t at, size_t n,
                       const void *src)
{
    if (!c || !src || !n || at > UINT16_MAX || n > UINT16_MAX || at > payload || n > payload - at ||
        payload > O2N_NVN_REC_MAX - 8 - sizeof(RecDefer)) {
        return NULL;
    }
    RecDefer *d = o2n_nvn_cmd_put(c, OP_DEFER, (uint32_t)(sizeof(RecDefer) + payload));
    if (!d) {
        return NULL;
    }
    d->op = op;
    d->at = (uint16_t)at;
    d->n = (uint16_t)n;
    d->src = (uint64_t)(uintptr_t)src;
    o2n_memset(d + 1, 0, payload);
    return d + 1;
}

static void bind_handles_deferred(O2nNvnCmd *c, uint32_t op, int st, int first, int n,
                                  const uint64_t *h)
{
    uint32_t limit = op == OP_TEXTURE ? 32u : op == OP_IMAGE ? 8u : O2N_PACK_C2_SEP_SLOTS;
    n = bind_count(st, first, n, limit);
    if (!c || !h || !n) {
        return;
    }
    o2n_nvn_cmd_split(c);
    for (int i = 0; h && i < n; i++) {
        RecHandle *r = put_defer(c, op, sizeof(RecHandle), 8, 8, &h[i]);
        if (!r) {
            return;
        }
        r->stage = (uint32_t)st;
        r->slot = (uint32_t)(first + i);
    }
}

static void bind_buffers_deferred(O2nNvnCmd *c, uint32_t op, int st, int first, int n,
                                  const NvnBufferRange *b)
{
    n = bind_count(st, first, n, 16);
    if (!c || !b || !n) {
        return;
    }
    o2n_nvn_cmd_split(c);
    for (int i = 0; b && i < n; i++) {
        RecBuffer *r = put_defer(c, op, sizeof(RecBuffer), 8, 16, &b[i]); /* addr, size */
        if (!r) {
            return;
        }
        r->stage = (uint32_t)st;
        r->slot = (uint32_t)(first + i);
    }
}

static void nvnCommandBufferBindTexturesDeferred(O2nNvnCmd *c, int st, int first, int n,
                                                 const uint64_t *h)
{
    bind_handles_deferred(c, OP_TEXTURE, st, first, n, h);
}

static void nvnCommandBufferBindImagesDeferred(O2nNvnCmd *c, int st, int first, int n,
                                               const uint64_t *h)
{
    bind_handles_deferred(c, OP_IMAGE, st, first, n, h);
}

static void nvnCommandBufferBindSeparateTexturesDeferred(O2nNvnCmd *c, int st, int first, int n,
                                                         const uint64_t *h)
{
    bind_handles_deferred(c, OP_SEP_TEXTURE, st, first, n, h);
}

static void nvnCommandBufferBindSeparateSamplersDeferred(O2nNvnCmd *c, int st, int first, int n,
                                                         const uint64_t *h)
{
    bind_handles_deferred(c, OP_SEP_SAMPLER, st, first, n, h);
}

static void nvnCommandBufferBindUniformBuffersDeferred(O2nNvnCmd *c, int st, int first, int n,
                                                       const NvnBufferRange *b)
{
    bind_buffers_deferred(c, OP_UBO, st, first, n, b);
}

static void nvnCommandBufferBindStorageBuffersDeferred(O2nNvnCmd *c, int st, int first, int n,
                                                       const NvnBufferRange *b)
{
    bind_buffers_deferred(c, OP_SSBO, st, first, n, b);
}

uint64_t o2n_nvn_deferred_buffer_addr(uint64_t addr, uint64_t size, bool storage)
{
    static bool noted[2];
    return buf_addr(addr, size, storage ? "deferred storage buffer bind" :
                                         "deferred uniform buffer bind",
                    &noted[storage], false, true);
}

static void nvnCommandBufferBindImages(O2nNvnCmd *c, int st, int first, int n, const uint64_t *h)
{
    n = bind_count(st, first, n, 8);
    for (int i = 0; h && i < n; i++) {
        put_handle(c, OP_IMAGE, st, first + i, h[i]);
    }
}

static void nvnCommandBufferBindTransformFeedbackBuffers(O2nNvnCmd *c, int first, int n,
                                                         const NvnBufferRange *r)
{
    (void)first;
    (void)n;
    (void)r;
    unsupported(c, U_XFB_BIND);
}

static void nvnCommandBufferPauseTransformFeedback(O2nNvnCmd *c, uint64_t a)
{
    (void)a;
    unsupported(c, U_XFB_PAUSE);
}

static void nvnCommandBufferResumeTransformFeedback(O2nNvnCmd *c, uint64_t a)
{
    (void)a;
    unsupported(c, U_XFB_RESUME);
}

/* Separate textures and samplers: the replay keeps them as the driver keeps
   them, in its bank 2 tables (nvn_dk.c c2_word), and makes a shader's
   handles from those where the shader pairs them. */
static void nvnCommandBufferBindSeparateTexture(O2nNvnCmd *c, int st, int i, uint64_t h)
{
    put_handle(c, OP_SEP_TEXTURE, st, i, h);
}

static void nvnCommandBufferBindSeparateSampler(O2nNvnCmd *c, int st, int i, uint64_t h)
{
    put_handle(c, OP_SEP_SAMPLER, st, i, h);
}

static void nvnCommandBufferBindSeparateTextures(O2nNvnCmd *c, int st, int first, int n,
                                                 const uint64_t *h)
{
    n = bind_count(st, first, n, O2N_PACK_C2_SEP_SLOTS);
    for (int i = 0; h && i < n; i++) {
        put_handle(c, OP_SEP_TEXTURE, st, first + i, h[i]);
    }
}

static void nvnCommandBufferBindSeparateSamplers(O2nNvnCmd *c, int st, int first, int n,
                                                 const uint64_t *h)
{
    n = bind_count(st, first, n, O2N_PACK_C2_SEP_SLOTS);
    for (int i = 0; h && i < n; i++) {
        put_handle(c, OP_SEP_SAMPLER, st, first + i, h[i]);
    }
}

static void nvnCommandBufferDrawTexture(O2nNvnCmd *c, uint64_t h, const float *dst,
                                        const float *src)
{
    (void)h;
    (void)dst;
    (void)src;
    unsupported(c, U_DRAW_TEXTURE);
}

static void nvnCommandBufferSetProgramSubroutines(O2nNvnCmd *c, const NvnProg *p, int st,
                                                  int first, int n, const int *v)
{
    (void)p;
    (void)st;
    (void)first;
    (void)n;
    (void)v;
    unsupported(c, U_SUBROUTINES);
}

/* An OP_STATE record: kind, then n words. */
static void put_state(O2nNvnCmd *c, uint32_t kind, int n, const void *v)
{
    if (n < 0 || n > 31) {
        return;
    }
    RecWords *r = o2n_nvn_cmd_put(c, OP_STATE, 8 + 4 + (uint32_t)n * 4);
    if (!r) {
        return;
    }
    r->n = (uint32_t)n + 1;
    r->id = 0;
    r->words[0] = kind;
    if (n) {
        o2n_memcpy(&r->words[1], v, (size_t)n * 4);
    }
}

static void put_state1(O2nNvnCmd *c, uint32_t kind, uint32_t v)
{
    put_state(c, kind, 1, &v);
}

static void put_statef(O2nNvnCmd *c, uint32_t kind, float f)
{
    put_state(c, kind, 1, &f);
}

static void nvnCommandBufferSetAlphaRef(O2nNvnCmd *c, float ref)
{
    put_statef(c, ST_ALPHA_REF, ref);
}

static void nvnCommandBufferSetBlendColor(O2nNvnCmd *c, const float *rgba)
{
    if (rgba) {
        put_state(c, ST_BLEND_COLOR, 4, rgba);
    }
}

static void nvnCommandBufferSetLineWidth(O2nNvnCmd *c, float w)
{
    put_statef(c, ST_LINE_WIDTH, w);
}

static void nvnCommandBufferSetPointSize(O2nNvnCmd *c, float s)
{
    put_statef(c, ST_POINT_SIZE, s);
}

static void nvnCommandBufferSetSampleMask(O2nNvnCmd *c, int m)
{
    put_state1(c, ST_SAMPLE_MASK, (uint32_t)m);
}

static void nvnCommandBufferSetConservativeRasterEnable(O2nNvnCmd *c, uint32_t e)
{
    put_state1(c, ST_CONSERVATIVE, NB(e));
}

static void nvnCommandBufferSetConservativeRasterDilate(O2nNvnCmd *c, float d)
{
    put_statef(c, ST_DILATE, d);
}

static void nvnCommandBufferSetSubpixelPrecisionBias(O2nNvnCmd *c, int x, int y)
{
    uint32_t v[2] = {(uint32_t)x, (uint32_t)y};
    put_state(c, ST_SUBPIXEL_BIAS, 2, v);
}

static void nvnCommandBufferSetDepthClamp(O2nNvnCmd *c, uint32_t e)
{
    put_state1(c, ST_DEPTH_CLAMP, NB(e));
}

/* NVN2: which vertex of a primitive gives its flat-shaded values, 0 the
   first, 1 the last. The console's driver writes the mode into the 3D class's
   SET_PROVOKING_VERTEX (method 0x1684; nxnative), the same encoding as
   deko3d's DkProvokingVertex, which keeps it in the rasterizer state
   (nvn_dk.c rast_bind). */
static void nvnCommandBufferSetProvokingVertexMode(O2nNvnCmd *c, int mode)
{
    NOTE_ONCE("NVN: SetProvokingVertexMode %d (the %s vertex) first set", mode,
              mode ? "last" : "first");
    put_state1(c, ST_PROVOKING, mode != 0);
}

static void nvnCommandBufferSetOuterTessellationLevels(O2nNvnCmd *c, const float *l)
{
    if (l) {
        put_state(c, ST_TESS_OUTER, 4, l);
    }
}

static void nvnCommandBufferSetInnerTessellationLevels(O2nNvnCmd *c, const float *l)
{
    if (l) {
        put_state(c, ST_TESS_INNER, 2, l);
    }
}

static void nvnCommandBufferBindCoverageModulationTable(O2nNvnCmd *c, const float *t)
{
    if (t) {
        put_state(c, ST_COVERAGE_TABLE, 16, t);
    }
}

/* NVNviewportSwizzle: x, y, z, w per viewport, the values deko3d's. */
static void nvnCommandBufferSetViewportSwizzles(O2nNvnCmd *c, int first, int n, const int *sw)
{
    if (first < 0 || n <= 0 || first + n > 16 || !sw) {
        return;
    }
    uint32_t v[2 + 16];
    v[0] = (uint32_t)first;
    v[1] = (uint32_t)n;
    for (int i = 0; i < n; i++) {
        v[2 + i] = (uint32_t)(sw[4 * i] & 7) | (uint32_t)(sw[4 * i + 1] & 7) << 8 |
                   (uint32_t)(sw[4 * i + 2] & 7) << 16 | (uint32_t)(sw[4 * i + 3] & 7) << 24;
    }
    put_state(c, ST_VIEWPORT_SWIZZLE, 2 + n, v);
}

static void nvnCommandBufferSetRenderEnable(O2nNvnCmd *c, uint32_t e)
{
    put_state1(c, ST_RENDER_ENABLE, NB(e));
}

/* Draws while the 64-bit values at a and a + 16 (two counter reports) are
   equal (mode 0) or not equal (mode 1): the 3D engine's render condition
   (nvn_dk.c ST_RENDER_COND). The Switch 1 driver writes the same: address
   and mode 3 or 4 at method 0x554, nothing for other modes. SetRenderEnable
   takes it off. */
static void nvnCommandBufferSetRenderEnableConditional(O2nNvnCmd *c, int mode, uint64_t a)
{
    static bool noted;
    uint64_t g = game_buf_addr(a, 32, "conditional render's counters", &noted);
    if (!g || !o2n_nvn_cond_mode((uint32_t)mode) ||
        o2n_nvn_bad_buffer(g, __atomic_load_n(&g_nvn_failed_size, __ATOMIC_ACQUIRE),
                           O2N_BAD_INDIRECT)) {
        unsupported(c, U_CONDITIONAL);
        return;
    }
    NOTE_ONCE("NVN: SetRenderEnableConditional first set: mode %d (draw while the counters "
              "are %s), counters at 0x%lx, GPU 0x%lx",
              mode, mode ? "not equal" : "equal", (unsigned long)a, (unsigned long)g);
    uint32_t v[3] = {(uint32_t)mode, (uint32_t)g, (uint32_t)(g >> 32)};
    put_state(c, ST_RENDER_COND, 3, v);
}

/* NVN2 (no prototypes known; modelled on SetRenderEnable and its
   conditional form). */
static void nvnCommandBufferSetComputeEnable(O2nNvnCmd *c, uint32_t e)
{
    put_state1(c, ST_COMPUTE_ENABLE, NB(e));
}

static void nvnCommandBufferSetCopyEnable(O2nNvnCmd *c, uint32_t e)
{
    put_state1(c, ST_COPY_ENABLE, NB(e));
}

static void nvnCommandBufferSetComputeEnableConditional(O2nNvnCmd *c, int mode, uint64_t a)
{
    (void)mode;
    (void)a;
    unsupported(c, U_CONDITIONAL);
}

static void nvnCommandBufferSetCopyEnableConditional(O2nNvnCmd *c, int mode, uint64_t a)
{
    (void)mode;
    (void)a;
    unsupported(c, U_CONDITIONAL);
}

static void nvnCommandBufferDiscardColor(O2nNvnCmd *c, int i)
{
    put_state1(c, ST_DISCARD_COLOR, (uint32_t)i);
}

static void nvnCommandBufferDiscardDepthStencil(O2nNvnCmd *c)
{
    put_state(c, ST_DISCARD_DS, 0, NULL);
}

static void nvnCommandBufferResolveDepthBuffer(O2nNvnCmd *c)
{
    put_state(c, ST_RESOLVE_DEPTH, 0, NULL);
}

/* The clear value goes to the GPU as raw words, read by the target's format:
   ClearColor's floats and these integers take the same record. */
static void nvnCommandBufferClearColori(O2nNvnCmd *c, int index, const int *rgba, int mask)
{
    if (rgba) {
        nvnCommandBufferClearColor(c, index, (const float *)rgba, mask);
    }
}

static void nvnCommandBufferClearColorui(O2nNvnCmd *c, int index, const uint32_t *rgba, int mask)
{
    if (rgba) {
        nvnCommandBufferClearColor(c, index, (const float *)rgba, mask);
    }
}

static void clear_tex(O2nNvnCmd *c, const NvnTex *t, const NvnView *v, const NvnCopyRegion *rg,
                      const void *rgba, int mask)
{
    if (!rg || !rgba) {
        return;
    }
    tiled_use(t);
    pkg_tex_write(t, "a texture clear", NVN_WRITE_CLEAR);
    RecClearTex *r = PUT(c, OP_CLEAR_TEX, RecClearTex);
    if (!r) {
        return;
    }
    target(&r->dst, t, v);
    o2n_memcpy(&r->r, rg, sizeof(r->r));
    r->mask = (uint32_t)mask;
    r->reserved = 0;
    o2n_memcpy(r->rgba, rgba, 16);
}

static void nvnCommandBufferClearTexture(O2nNvnCmd *c, const NvnTex *t, const NvnView *v,
                                         const NvnCopyRegion *rg, const float *rgba, int mask)
{
    clear_tex(c, t, v, rg, rgba, mask);
}

static void nvnCommandBufferClearTexturei(O2nNvnCmd *c, const NvnTex *t, const NvnView *v,
                                          const NvnCopyRegion *rg, const int *rgba, int mask)
{
    clear_tex(c, t, v, rg, rgba, mask);
}

static void nvnCommandBufferClearTextureui(O2nNvnCmd *c, const NvnTex *t, const NvnView *v,
                                           const NvnCopyRegion *rg, const uint32_t *rgba, int mask)
{
    clear_tex(c, t, v, rg, rgba, mask);
}

static void nvnCommandBufferClearBuffer(O2nNvnCmd *c, uint64_t dst, size_t n, uint32_t value)
{
    static bool noted;
    dst = game_buf_addr(dst, n, "ClearBuffer destination", &noted);
    pkg_copy(dst, n);
    raw_copy(dst, n, "ClearBuffer");
    RecClearBuf *r = PUT(c, OP_CLEAR_BUF, RecClearBuf);
    if (r) {
        r->dst = dst;
        r->size = n;
        r->value = value;
        r->reserved = 0;
    }
}

static void nvnCommandBufferDispatchComputeIndirect(O2nNvnCmd *c, uint64_t a)
{
    static bool noted;
    RecBuffer *r = PUT(c, OP_DISPATCH_INDIRECT, RecBuffer);
    if (r) {
        r->stage = NVN_STAGE_COMPUTE;
        r->slot = 0;
        r->addr = game_buf_addr(a, 12, "indirect dispatch's arguments", &noted);
        r->size = 12;
    }
}

static void nvnCommandBufferReportValue(O2nNvnCmd *c, uint32_t value, uint64_t a)
{
    static bool noted;
    RecBuffer *r = PUT(c, OP_REPORT_VALUE, RecBuffer);
    if (r) {
        r->stage = 0;
        r->slot = value;
        r->addr = game_buf_addr(a, 4, "ReportValue destination", &noted);
        r->size = 4;
    }
}

/* Inline update of a uniform buffer, ordered with the draws around it. A
   large update is split into records the recorder can hold. */
static void nvnCommandBufferUpdateUniformBuffer(O2nNvnCmd *c, uint64_t ubo, size_t ubo_size,
                                                int64_t off, size_t n, const void *data)
{
    if (!data || off < 0 || ubo_size > 0x10000 || (uint64_t)off + n > ubo_size) {
        ONCE("NVN: a uniform buffer update outside its buffer (offset 0x%lx, 0x%lx bytes, "
             "buffer 0x%lx); skipped",
             (unsigned long)off, (unsigned long)n, (unsigned long)ubo_size);
        return;
    }
    static bool noted;
    ubo = game_buf_addr(ubo, ubo_size, "UpdateUniformBuffer's buffer", &noted);
    const uint8_t *d = data;
    const size_t chunk = 0x7000; /* deko3d pushes at most 0x7FFC bytes at a time */
    for (size_t done = 0; done < n; done += chunk) {
        size_t k = n - done < chunk ? n - done : chunk;
        RecUpdateUbo *r = o2n_nvn_cmd_put(c, OP_UPDATE_UBO, sizeof(RecUpdateUbo) + (uint32_t)k);
        if (!r) {
            return;
        }
        r->ubo = ubo;
        r->ubo_size = (uint32_t)ubo_size;
        r->off = (uint32_t)((uint64_t)off + done);
        r->size = (uint32_t)k;
        r->reserved = 0;
        o2n_memcpy(r->data, d + done, k);
    }
}

static void resolve(O2nNvnCmd *c, const NvnTex *s, const NvnView *sv, const NvnTex *d,
                    const NvnView *dv)
{
    tiled_use(d);
    pkg_tex_write(d, "a multisample resolve", NVN_WRITE_RESOLVE);
    RecResolve *r = PUT(c, OP_RESOLVE, RecResolve);
    if (r) {
        target(&r->src, s, sv);
        target(&r->dst, d, dv);
    }
}

static void nvnCommandBufferDownsample(O2nNvnCmd *c, const NvnTex *s, const NvnTex *d)
{
    resolve(c, s, NULL, d, NULL);
}

static void nvnCommandBufferDownsampleTextureView(O2nNvnCmd *c, const NvnTex *s, const NvnView *sv,
                                                  const NvnTex *d, const NvnView *dv)
{
    resolve(c, s, sv, d, dv);
}

/* The tiled variants resolve inside the tiled cache on the console; here
   the same resolve, after the pass. */
static void nvnCommandBufferTiledDownsample(O2nNvnCmd *c, const NvnTex *s, const NvnTex *d)
{
    resolve(c, s, NULL, d, NULL);
}

static void nvnCommandBufferTiledDownsampleTextureView(O2nNvnCmd *c, const NvnTex *s,
                                                       const NvnView *sv, const NvnTex *d,
                                                       const NvnView *dv)
{
    resolve(c, s, sv, d, dv);
}

static void multi_draw(O2nNvnCmd *c, int pr, uint32_t type, uint64_t ib, uint64_t ind,
                       uint64_t count, int max, int64_t stride)
{
    static bool noted[3];
    RecMultiDraw *r = PUT(c, OP_MULTI_DRAW_COUNT, RecMultiDraw);
    if (r) {
        r->prim = (uint32_t)pr;
        r->type = type;
        /* type ~0: no index buffer (arrays); the index bytes from the first
           256 draws' arguments otherwise. */
        uint32_t nd = max > 0 ? (max < 256 ? (uint32_t)max : 256u) : 1u;
        r->ib = game_idx_addr(ib,
                              type == ~0u ? 1
                                          : ind_idx_bytes(ib, ind, (int)type, nd,
                                                          stride > 0 ? (uint64_t)stride : 20),
                              "multi-draw's index buffer", &noted[0]);
        r->indirect = game_buf_addr(ind, 16, "multi-draw's arguments", &noted[1]);
        r->count = game_buf_addr(count, 4, "multi-draw's count", &noted[2]);
        r->max = max > 0 ? (uint32_t)max : 0;
        r->stride = stride > 0 ? (uint32_t)stride : 0;
    }
}

static void nvnCommandBufferMultiDrawArraysIndirectCount(O2nNvnCmd *c, int pr, uint64_t ind,
                                                         uint64_t count, int max, int64_t stride)
{
    multi_draw(c, pr, ~0u, 0, ind, count, max, stride);
}

static void nvnCommandBufferMultiDrawElementsIndirectCount(O2nNvnCmd *c, int pr, int it,
                                                           uint64_t ib, uint64_t ind,
                                                           uint64_t count, int max, int64_t stride)
{
    multi_draw(c, pr, (uint32_t)it, ib, ind, count, max, stride);
}

/* NVNevent: a 32-bit value in a pool, signalled and waited for by the GPU
   (semaphores) or the CPU. */
static uint64_t event_gpu(const NvnEvent *e)
{
    if (!e || e->magic != NVN_EVENT_MAGIC) {
        ONCE("NVN: a GPU signal or wait on an uninitialized event; skipped");
        return 0;
    }
    uint64_t a = data_addr(e->pool, e->off, 4, false);
    if (!a) {
        ONCE("NVN: an event's memory has no GPU address; its signals and waits are skipped");
    }
    return a;
}

/* Event waits keep the game's mode: an exact value (mode 0) is waited for
   exactly, as the Switch 2 driver does (GPFIFO acquire 0x1001). A game may
   reset its events to 0xFFFFFFFF each frame and then signal counter values
   0, 1, 2 ... from one queue to another; a wait for a value or later would
   pass on the previous frame's values. */
static void nvnCommandBufferSignalEvent(O2nNvnCmd *c, const NvnEvent *e, int mode, int loc,
                                        int flags, uint32_t value)
{
    (void)flags;
    uint64_t a = event_gpu(e);
    if (!a) {
        return;
    }
    RecEvent *r = PUT(c, OP_EVENT, RecEvent);
    if (r) {
        *r = (RecEvent){a, 0, (uint32_t)mode, (uint32_t)loc, value};
    }
}

static void nvnCommandBufferWaitEvent(O2nNvnCmd *c, const NvnEvent *e, int mode, uint32_t value)
{
    uint64_t a = event_gpu(e);
    if (!a) {
        return;
    }
    RecEvent *r = PUT(c, OP_EVENT, RecEvent);
    if (r) {
        *r = (RecEvent){a, 1, (uint32_t)mode, 0, value};
    }
}

static void nvnCommandBufferCallCommands(O2nNvnCmd *c, int n, const uint64_t *h)
{
    for (int i = 0; h && i < n; i++) {
        if (!o2n_nvn_cmd_call(c, h[i])) {
            ONCE("NVN: CallCommands: handle 0x%lx could not be called (a bad list or no control "
                 "memory)",
                 (unsigned long)h[i]);
        }
    }
}

static void nvnCommandBufferCopyCommands(O2nNvnCmd *c, int n, const uint64_t *h)
{
    for (int i = 0; h && i < n; i++) {
        if (!o2n_nvn_cmd_copy(c, h[i], OP_DEFER)) {
            ONCE("NVN: CopyCommands: handle 0x%lx could not be copied (a bad list or no command "
                 "memory)",
                 (unsigned long)h[i]);
        }
    }
}

static size_t nvnCommandBufferGetCommandMemorySize(const O2nNvnCmd *c)
{
    return (size_t)c->cmd_size;
}

static size_t nvnCommandBufferGetControlMemorySize(const O2nNvnCmd *c)
{
    return (size_t)c->ctl_size;
}

static size_t nvnCommandBufferGetCommandMemoryFree(const O2nNvnCmd *c)
{
    return o2n_nvn_cmd_command_free(c);
}

static size_t nvnCommandBufferGetControlMemoryFree(const O2nNvnCmd *c)
{
    return o2n_nvn_cmd_control_free(c);
}

static int64_t nvnCommandBufferGetCopyRowStride(const O2nNvnCmd *c)
{
    return c->copy_row;
}

static int64_t nvnCommandBufferGetCopyImageStride(const O2nNvnCmd *c)
{
    return c->copy_image;
}

static O2nNvnMemCb nvnCommandBufferGetMemoryCallback(const O2nNvnCmd *c)
{
    return c->cb;
}

static void *nvnCommandBufferGetMemoryCallbackData(const O2nNvnCmd *c)
{
    return c->cb_data;
}

static bool nvnCommandBufferIsRecording(const O2nNvnCmd *c)
{
    return c->recording != 0;
}

/* NVN2 (cmdbuf, bool): with a callback off the game keeps the memory topped
   up itself, and the recorder no longer calls that callback for this command
   buffer (a record that does not fit is dropped). Up to EVT62 it still
   called it, and every run that reached the scene where the game turns it
   off crashed in the game's draw-list code soon after. */
static void nvnCommandBufferSetCommandMemoryCallbackEnabled(O2nNvnCmd *c, uint32_t e)
{
    o2n_nvn_cmd_set_callback_enabled(c, O2N_NVN_OUT_OF_COMMAND_MEMORY, NB(e));
    if (!NB(e)) {
        NOTE_ONCE("NVN: the command memory callback was turned off; the recorder no longer calls "
                  "it for that command buffer");
    }
}

static void nvnCommandBufferSetControlMemoryCallbackEnabled(O2nNvnCmd *c, uint32_t e)
{
    o2n_nvn_cmd_set_callback_enabled(c, O2N_NVN_OUT_OF_CONTROL_MEMORY, NB(e));
    if (!NB(e)) {
        NOTE_ONCE("NVN: the control memory callback was turned off; the recorder no longer calls "
                  "it for that command buffer");
    }
}

/* --- more device, queue, memory pool and event calls ---------------------------------------- */

static uint64_t nvnDeviceGetTexelFetchHandle(const NvnDev *d, int id)
{
    (void)d;
    return (uint64_t)(uint32_t)id;
}

/* The two halves of a combined handle (nvnDeviceGetTextureHandle). */
static uint64_t nvnDeviceGetSeparateTextureHandle(const NvnDev *d, int id)
{
    (void)d;
    return (uint64_t)(uint32_t)id;
}

static uint64_t nvnDeviceGetSeparateSamplerHandle(const NvnDev *d, int id)
{
    (void)d;
    return (uint64_t)(uint32_t)id << 20;
}

/* The CPU's clock: the GPU's timer is not readable here, but both count
   from the same moment (the frame pacing summary's GPU clock line). */
static uint64_t nvnDeviceGetCurrentTimestampInNanoseconds(const NvnDev *d)
{
    (void)d;
    return armTicksToNs(armGetSystemTick());
}

/* NVNcounterData: counter, then timestamp. With gpu_timestamps ns a report
   is converted in place once its submit is done; raw ones are converted
   here (614.4 ticks a microsecond). */
static uint64_t nvnDeviceGetTimestampInNanoseconds(const NvnDev *d, const uint64_t *data)
{
    (void)d;
    if (!data) {
        return 0;
    }
    uint64_t t = data[1];
    if (o2n_nvn_ts_mode() == O2N_TS_RAW) {
        t = t / 384 * 625 + t % 384 * 625 / 384;
    }
    if (tls_self() == __atomic_load_n(&g_nvn_feed.win_tls, __ATOMIC_RELAXED)) {
        frame_time_gpu(t);
    }
    return t;
}

static void nvnDeviceInstallDebugCallback(NvnDev *d, void *cb, void *user, uint32_t enable)
{
    (void)d;
    (void)cb;
    (void)user;
    (void)enable;
    NOTE_ONCE("NVN: a debug callback was installed; there is no debug layer here, so it is never "
              "called");
}

static int nvnDeviceGenerateDebugDomainId(const NvnDev *d, const char *name)
{
    (void)d;
    (void)name;
    static int next;
    return __atomic_add_fetch(&next, 1, __ATOMIC_RELAXED);
}

static bool nvnDeviceIsExternalDebuggerAttached(const NvnDev *d)
{
    (void)d;
    return false;
}

static void nvnDeviceSetIntermediateShaderCache(NvnDev *d, int n)
{
    (void)d;
    (void)n;
}

static void nvnDeviceWalkDebugDatabase(const NvnDev *d, int type, void *cb, void *user)
{
    (void)d;
    (void)type;
    (void)cb;
    (void)user;
    NOTE_ONCE("NVN: WalkDebugDatabase: there is no debug database here; the callback is not "
              "called");
}

/* No zero-bandwidth clear table here: nothing is registered, clears with
   any value still work. */
static bool fast_clear_none(void)
{
    NOTE_ONCE("NVN: fast clear values are not registered on the Switch 1 backend (clears with "
              "any value still work)");
    return false;
}

static bool nvnDeviceRegisterFastClearColor(NvnDev *d, const float *c, int f)
{
    (void)d;
    (void)c;
    (void)f;
    return fast_clear_none();
}

static bool nvnDeviceRegisterFastClearColori(NvnDev *d, const int *c, int f)
{
    (void)d;
    (void)c;
    (void)f;
    return fast_clear_none();
}

static bool nvnDeviceRegisterFastClearColorui(NvnDev *d, const uint32_t *c, int f)
{
    (void)d;
    (void)c;
    (void)f;
    return fast_clear_none();
}

static bool nvnDeviceRegisterFastClearDepth(NvnDev *d, float z)
{
    (void)d;
    (void)z;
    return fast_clear_none();
}

static bool nvnDeviceRegisterFastClearStencil(NvnDev *d, int s)
{
    (void)d;
    (void)s;
    return fast_clear_none();
}

/* NVNqueueGetErrorResult: 0 no error, 1 an unknown GPU error. The error
   info is not filled in (its layout is not known). */
static int nvnQueueGetError(NvnQueue *q, void *info)
{
    (void)info;
    if (!queue_ok(q)) {
        return 0;
    }
    return __atomic_load_n(&g_nvn.queues[q->slot - 1].in_error, __ATOMIC_ACQUIRE) ? 1 : 0;
}

static size_t queue_mem_used(void)
{
    NOTE_ONCE("NVN: queue memory use is not counted (the queues keep their own command rings); "
              "0 returned");
    return 0;
}

static size_t nvnQueueGetTotalCommandMemoryUsed(NvnQueue *q)
{
    (void)q;
    return queue_mem_used();
}

static size_t nvnQueueGetTotalComputeMemoryUsed(NvnQueue *q)
{
    (void)q;
    return queue_mem_used();
}

static size_t nvnQueueGetTotalControlMemoryUsed(NvnQueue *q)
{
    (void)q;
    return queue_mem_used();
}

static void nvnQueueResetMemoryUsageCounts(NvnQueue *q)
{
    (void)q;
}

/* Virtual pools: the GPU pages are mapped on the service thread
   (nvn_vpool.c). Requests go over in batches; the first refused one ends the
   call with false, the ones before it stay done. */
#define VMAP_BATCH 16
static bool nvnMemoryPoolMapVirtual(NvnPool *p, int n, const void *req)
{
    FIRST("nvnMemoryPoolMapVirtual");
    NvnPoolHost *h = pool_host(p);
    if (!h || !(p->flags & NVN_POOL_VIRTUAL) || n < 0 || (n && !req)) {
        ONCE("NVN: MapVirtual on pool %u (flags 0x%x, %d requests), which is no virtual memory "
             "pool; refused",
             p ? p->slot : 0, p ? p->flags : 0, n);
        return false;
    }
    const NvnMapRequest *r = req;
    NvnVmapReq q[VMAP_BATCH];
    for (int i = 0; i < n;) {
        uint32_t k = 0;
        for (; k < VMAP_BATCH && i < n; k++, i++) {
            const NvnPool *ph = r[i].phys;
            if (ph && !pool_host(ph)) {
                ONCE("NVN: MapVirtual request %d names no memory pool; refused", i);
                return false;
            }
            q[k].pslot = ph ? ph->slot : 0;
            q[k].storage_class = r[i].storage_class;
            q[k].poff = r[i].poff;
            q[k].voff = r[i].voff;
            q[k].size = r[i].size;
        }
        NvnCall c = {.op = NC_VMAP, .a = {p->slot, k}, .p = {q}};
        if (rpc(&c) != 0) {
            return false;
        }
        descriptor_changed();
    }
    return true;
}

static bool nvnEventInitialize(NvnEvent *e, const NvnEventBuilder *b)
{
    FIRST("nvnEventInitialize");
    o2n_memset(e, 0, sizeof(*e));
    if (!b || !b->pool || b->pool->magic != NVN_POOL_MAGIC || b->off < 0 || !b->pool->mem ||
        (uint64_t)b->off + 4 > b->pool->size) {
        ONCE("NVN: an event without valid storage; not initialized");
        return false;
    }
    note_shader_pool_data(b->pool);
    e->magic = NVN_EVENT_MAGIC;
    nvn_pool_mixed(pool_host(b->pool));
    e->pool = b->pool;
    e->off = b->off;
    return true;
}

static void nvnEventFinalize(NvnEvent *e)
{
    e->magic = 0;
}

static volatile uint32_t *event_cpu(const NvnEvent *e)
{
    if (!e || e->magic != NVN_EVENT_MAGIC) {
        return NULL;
    }
    return (volatile uint32_t *)(e->pool->mem + e->off);
}

static uint32_t nvnEventGetValue(const NvnEvent *e)
{
    volatile uint32_t *p = event_cpu(e);
    if (!p) {
        return 0;
    }
    cache_flush(e->pool, e->off, 4); /* lines cached before the GPU wrote */
    const uint32_t v = __atomic_load_n(p, __ATOMIC_ACQUIRE);
    o2n_gate_event_read(p, v, (e->pool->flags & NVN_POOL_CPU_CACHED) != 0);
    return v;
}

/* NVNeventSignalMode: 0 write, 1 add. Earlier CPU writes are published
   first (release). */
static void nvnEventSignal(NvnEvent *e, int mode, uint32_t value)
{
    volatile uint32_t *p = event_cpu(e);
    if (!p) {
        return;
    }
    if (mode == 1) {
        __atomic_fetch_add(p, value, __ATOMIC_RELEASE);
    } else {
        __atomic_store_n(p, value, __ATOMIC_RELEASE);
    }
    cache_flush(e->pool, e->off, 4);
}

/* --- more texture calls ---------------------------------------------------------------- */

/* The bytes per block row and block rows of a region (the format's blocks). */
static bool region_rows(const NvnTex *t, const NvnView *v, const NvnCopyRegion *r, uint64_t *row,
                        uint32_t *rows, uint32_t *bh)
{
    uint32_t f = v && (v->set & NVN_VIEW_FORMAT) ? v->format : (t ? t->format : 0);
    const O2nNvnFormat *nf = o2n_nvn_format(f);
    uint32_t bw = 1, h = 1;
    uint32_t bpb = nf && nf->image ? o2n_dk_format_block(nf->image, &bw, &h) : 0;
    if (!bpb || !r || r->width <= 0 || r->height <= 0) {
        return false;
    }
    *row = ((uint64_t)r->width + bw - 1) / bw * bpb;
    *rows = (uint32_t)(((uint64_t)r->height + h - 1) / h);
    *bh = h;
    return true;
}

/* Strided texel access: the packed call when the strides are the packed
   ones, else one call per block row (each a copy of its own). */
static void texels_strided(const NvnTex *t, const NvnView *v, const NvnCopyRegion *r, uint8_t *data,
                           int64_t row_stride, int64_t img_stride, bool read)
{
    uint64_t prow;
    uint32_t rows, bh;
    if (!data || !region_rows(t, v, r, &prow, &rows, &bh)) {
        ONCE("NVN: a strided texel %s with a region or format it cannot size; skipped",
             read ? "read" : "write");
        return;
    }
    uint64_t rs = row_stride > 0 ? (uint64_t)row_stride : prow;
    uint64_t is = img_stride > 0 ? (uint64_t)img_stride : rs * rows;
    uint32_t depth = r->depth > 0 ? (uint32_t)r->depth : 1;
    if (rs == prow && (depth == 1 || is == prow * rows)) {
        if (read) {
            nvnTextureReadTexels(t, v, r, data);
        } else {
            nvnTextureWriteTexels(t, v, r, data);
        }
        return;
    }
    for (uint32_t z = 0; z < depth; z++) {
        for (uint32_t y = 0; y < rows; y++) {
            int32_t ty = r->y + (int32_t)(y * bh);
            int32_t th = r->height - (int32_t)(y * bh);
            NvnCopyRegion one = {r->x, ty, r->z + (int32_t)z, r->width,
                                 th < (int32_t)bh ? th : (int32_t)bh, 1};
            uint8_t *p = data + z * is + y * rs;
            if (read) {
                nvnTextureReadTexels(t, v, &one, p);
            } else {
                nvnTextureWriteTexels(t, v, &one, p);
            }
        }
    }
}

static void nvnTextureReadTexelsStrided(const NvnTex *t, const NvnView *v, const NvnCopyRegion *r,
                                        void *out, int64_t row_stride, int64_t img_stride)
{
    texels_strided(t, v, r, out, row_stride, img_stride, true);
}

static void nvnTextureWriteTexelsStrided(const NvnTex *t, const NvnView *v, const NvnCopyRegion *r,
                                         const void *src, int64_t row_stride, int64_t img_stride)
{
    texels_strided(t, v, r, (uint8_t *)(uintptr_t)src, row_stride, img_stride, false);
}

/* Byte offset of a view's first level and layer in the texture's storage
   (deko3d's layout): layers by the layer stride (the size over the layer
   count); levels by the size of the levels before it, as deko3d sizes them
   (exact for a level that starts a layout of its own; block heights that
   shrink between levels may not match). */
static int64_t view_offset(const NvnTex *t0, const NvnView *v)
{
    if (!v || !(v->set & (NVN_VIEW_LEVELS | NVN_VIEW_LAYERS))) {
        return 0;
    }
    ensure_device();
    NvnTex t = *t0;
    DkImageLayout l;
    if (!o2n_nvn_layout(&t, &l)) {
        return 0;
    }
    int64_t off = 0;
    uint32_t layers = t.target == NVN_TARGET_1D_ARRAY       ? (uint32_t)t.height
                      : t.target == NVN_TARGET_CUBEMAP       ? 6u
                      : t.target == NVN_TARGET_2D_ARRAY ||
                              t.target == NVN_TARGET_CUBEMAP_ARRAY ||
                              t.target == NVN_TARGET_2D_MULTISAMPLE_ARRAY
                          ? (uint32_t)t.depth
                          : 1u;
    if ((v->set & NVN_VIEW_LAYERS) && v->min_layer) {
        if (layers <= 1) {
            ONCE("NVN: a view offset for layer %u of a texture with no layers (target %u); "
                 "layer ignored",
                 v->min_layer, t.target);
        } else {
            off += (int64_t)(dkImageLayoutGetSize(&l) / layers) * v->min_layer;
        }
    }
    if ((v->set & NVN_VIEW_LEVELS) && v->base_level) {
        t.levels = v->base_level;
        if (layers > 1) {
            /* one layer's levels */
            if (t.target == NVN_TARGET_1D_ARRAY) {
                t.target = NVN_TARGET_1D;
                t.height = 1;
            } else {
                t.target = t.samples > 1 ? NVN_TARGET_2D_MULTISAMPLE : NVN_TARGET_2D;
                t.depth = 1;
            }
        }
        DkImageLayout lv;
        if (o2n_nvn_layout(&t, &lv)) {
            off += (int64_t)dkImageLayoutGetSize(&lv);
        }
    }
    return off;
}

static int64_t nvnTextureGetViewOffset(const NvnTex *t, const NvnView *v)
{
    return t && t->magic == NVN_TEX_MAGIC ? view_offset(t, v) : 0;
}

/* NVN2 (no prototype known; as nvnTextureGetViewOffset). */
static int64_t nvnTextureBuilderGetViewOffset(const NvnTexBuilder *b, const NvnView *v)
{
    NvnTex t;
    tex_from_builder(&t, b);
    return view_offset(&t, v);
}

/* --- more program and window calls ------------------------------------------------------- */

static bool nvnProgramSetSubroutineLinkage(NvnProg *p, int n, const void *maps)
{
    (void)p;
    (void)maps;
    ONCE("NVN: shader subroutine linkage (%d maps): the Switch 1 backend has no subroutines; "
         "failed",
         n);
    return false;
}

/* NVN2 program builders, modelled on nvnProgramSetShaders, whose shader data
   the builder keeps a pointer to until nvnProgramInitializeFromBuilder. The
   Switch 2 driver's builder keeps the device at +8, sample shading at +24,
   the shader count and array at +40 and +48 (the 16-byte NVNshaderData its
   nvnProgramSetShaders takes too), and debug data hashes (24-byte entries per
   stage, which it hands its shader setup as nvnProgramSetShadersExt's
   per-stage data; not applied here either), ray tracing modules and
   subroutine linkage after them. Games only use the calls, so this smaller
   layout fits in the game's builder. */
typedef struct {
    void *dev;
    const NvnShaderData *shaders;
    int32_t n;
    int32_t sample_shading;
} NvnProgBuilder;
_Static_assert(sizeof(NvnProgBuilder) <= 24, "NVNprogramBuilder");

static void nvnProgramBuilderSetDefaults(NvnProgBuilder *b)
{
    FIRST("nvnProgramBuilderSetDefaults (NVN2)");
    o2n_memset(b, 0, sizeof(*b));
}

static void nvnProgramBuilderSetDevice(NvnProgBuilder *b, void *d)
{
    b->dev = d;
}

static void *nvnProgramBuilderGetDevice(const NvnProgBuilder *b)
{
    return b->dev;
}

static void nvnProgramBuilderSetShaders(NvnProgBuilder *b, int n, const NvnShaderData *sd)
{
    b->shaders = sd;
    b->n = n;
}

static int nvnProgramBuilderGetShaderCount(const NvnProgBuilder *b)
{
    return b->n;
}

static const NvnShaderData *nvnProgramBuilderGetShaders(const NvnProgBuilder *b)
{
    return b->shaders;
}

static void nvnProgramBuilderSetSampleShading(NvnProgBuilder *b, int s)
{
    b->sample_shading = s;
}

static int nvnProgramBuilderGetSampleShading(const NvnProgBuilder *b)
{
    return b->sample_shading;
}

static bool nvnProgramInitializeFromBuilder(NvnProg *p, const NvnProgBuilder *b)
{
    FIRST("nvnProgramInitializeFromBuilder (NVN2)");
    if (!b || !nvnProgramInitialize(p, b->dev)) {
        return false;
    }
    if (b->n > 0 && b->shaders && !nvnProgramSetShaders(p, b->n, b->shaders)) {
        nvnProgramFinalize(p);
        return false;
    }
    return true;
}

/* NVN2: SetShaders with 24-byte elements (o2n/nvn_abi.h NvnShaderDataExt).
   The per-stage data behind ext is not known and not applied (logged once). */
static bool nvnProgramSetShadersExt(NvnProg *p, int n, const NvnShaderDataExt *se)
{
    FIRST("nvnProgramSetShadersExt");
    if (n < 0 || n > NVN_STAGES || (n && !se)) {
        O2N_ERR("NVN: nvnProgramSetShadersExt with %d stages", n);
        return false;
    }
    NvnShaderData sd[NVN_STAGES];
    for (int i = 0; i < n; i++) {
        sd[i] = se[i].sd;
        if (se[i].ext) {
            const uint64_t *x = se[i].ext;
            NOTE_ONCE("NVN: nvnProgramSetShadersExt: per-stage data 0x%016lx 0x%016lx 0x%016lx (stage "
                      "%d); its meaning is unknown and it is not applied",
                      (unsigned long)x[0], (unsigned long)x[1], (unsigned long)x[2], i);
        }
    }
    return nvnProgramSetShaders(p, n, sd);
}

static void nvnProgramSetSampleShading(NvnProg *p, int s)
{
    (void)p;
    if (s) {
        NOTE_ONCE("NVN: per-program sample shading %d asked for; not available here", s);
    }
}

/* NVN2 (no prototype known): the most scratch any loaded stage needs. */
static size_t nvnProgramGetScratchBytesPerWarp(const NvnProg *p)
{
    NvnProgHost *h = p && p->magic == NVN_PROG_MAGIC ? nvn_prog_host(p->slot) : NULL;
    if (!h || __atomic_load_n(&h->used, __ATOMIC_ACQUIRE) != 1) {
        return 0;
    }
    uint32_t m = __atomic_load_n(&h->max_scratch, __ATOMIC_ACQUIRE);
    return __atomic_load_n(&h->identity, __ATOMIC_ACQUIRE) == p->identity ? m : 0;
}

/* NVN2 (no prototype known): fewer textures in the acquire rotation. */
static void nvnWindowSetNumActiveTextures(NvnWin *w, int n)
{
    if (w->magic != NVN_WIN_MAGIC || n <= 0 || n > w->ntex) {
        return;
    }
    w->nactive = n; /* nvnWindowAcquireTexture rotates the first n */
}

/* --- NVN2's DLSS ----------------------------------------------------------------------------
 *
 * The Switch 1 GPU has no DLSS, and a Switch 2 title may evaluate a network
 * whatever nvnDeviceGetInteger says (even in its menus, with the capability
 * items answering unsupported). An evaluation here is a filtered, scaled copy
 * of the input colour's rectangle onto the output's (the 2D engine, as
 * nvnCommandBufferCopyTextureToTexture with NVN_COPY_LINEAR_FILTER), between
 * barriers that order it after the rendering of its input and before the
 * passes reading its output (the console's driver orders its own network).
 * Depth, motion vectors, jitter, the bias mask and the history are not used,
 * so the picture is softer than DLSS's. The layouts and argument orders are
 * nxnative's (dm/gfx/nvn/hle_nvn.c, "NVN2's DLSS"): the builder is packed in
 * the game's (0x108 bytes on its stack), the network in the memory the game
 * gives it (0x800 bytes), the parameters in the game's object.
 * GetOptimalSettings answers the method's input (0: half the output, 1: a
 * third, 2: the output) and the range of inputs, from a third of the output
 * to the output, smallest first (a game may evaluate only inside it). The
 * network's texture IDs and storage are the console driver's own needs and
 * are dropped. The capability items still say unsupported, so a title that
 * asks keeps its own upscaler. */
enum { DLSS_COLOR, DLSS_DEPTH, DLSS_MOTION, DLSS_OUTPUT, DLSS_BIAS, DLSS_EXPOSURE, DLSS_TEX };
typedef struct {
    int32_t w, h, method, preset;
    uint32_t flags;
} NvnDlssBuilder;
#define NVN_DLSS_MAGIC NVN_MAGIC('O', 'D', 'L', 'S')
typedef struct {
    NvnDlssBuilder b;
    uint32_t magic, serial, evals; /* evaluations recorded (diagnostics) */
} NvnDlssNet;
typedef struct {
    const NvnTex *tex[DLSS_TEX];
    int32_t iw, ih, base[DLSS_TEX][2];
    float mv[2], jitter[2], pre_exposure;
    uint32_t reset;
} NvnDlssParams;
_Static_assert(sizeof(NvnDlssBuilder) <= 0x108, "NVNdlssNetworkBuilder");
_Static_assert(sizeof(NvnDlssNet) <= 0x800, "NVNdlssNetwork");
_Static_assert(sizeof(NvnDlssParams) == 128, "NVNdlssParameters (nxnative's size)");

static int32_t dlss_factor(int32_t method)
{
    return method == 1 ? 3 : method == 2 ? 1 : 2;
}

static int32_t dlss_div(int32_t v, int32_t d)
{
    return v > 0 ? (v + d - 1) / d : 0;
}

static void nvnDlssNetworkBuilderSetDefaults(NvnDlssBuilder *b)
{
    o2n_memset(b, 0, sizeof(*b));
}

static void nvnDlssNetworkBuilderSetDevice(NvnDlssBuilder *b, const void *dev)
{
    (void)b;
    (void)dev;
}

static void nvnDlssNetworkBuilderSetOutputResolution(NvnDlssBuilder *b, int w, int h)
{
    b->w = w;
    b->h = h;
}

static void nvnDlssNetworkBuilderSetMethod(NvnDlssBuilder *b, int m)
{
    b->method = m;
}

static void nvnDlssNetworkBuilderSetPreset(NvnDlssBuilder *b, int p)
{
    b->preset = p;
}

static void nvnDlssNetworkBuilderSetFlags(NvnDlssBuilder *b, uint32_t f)
{
    b->flags = f;
}

static void nvnDlssNetworkBuilderSetMaxEvaluationEntries(NvnDlssBuilder *b, int n)
{
    (void)b;
    (void)n;
}

static void nvnDlssNetworkBuilderSetTextureIDs(NvnDlssBuilder *b, const void *pool, const int *ids,
                                               int n)
{
    (void)b;
    (void)pool;
    (void)ids;
    (void)n;
}

static void nvnDlssNetworkBuilderSetStorage(NvnDlssBuilder *b, void *mem, size_t n)
{
    (void)b;
    (void)mem;
    (void)n;
}

static size_t nvnDlssNetworkBuilderGetStorageSize(const NvnDlssBuilder *b)
{
    (void)b;
    return 0x1000; /* a page, for a game that allocates what it is told */
}

static bool nvnDlssNetworkBuilderGetOptimalSettings(const NvnDlssBuilder *b, int *ow, int *oh,
                                                    int *minw, int *minh, int *maxw, int *maxh,
                                                    float *sharp)
{
    int32_t f = dlss_factor(b->method);
    int32_t w = dlss_div(b->w, f), h = dlss_div(b->h, f);
    if (ow) {
        *ow = w;
    }
    if (oh) {
        *oh = h;
    }
    if (minw) {
        *minw = dlss_div(b->w, 3);
    }
    if (minh) {
        *minh = dlss_div(b->h, 3);
    }
    if (maxw) {
        *maxw = b->w;
    }
    if (maxh) {
        *maxh = b->h;
    }
    if (sharp) {
        *sharp = 0.0f;
    }
    /* The first few (the boot self-test asks once before the game). */
    static uint32_t told;
    if (__atomic_fetch_add(&told, 1, __ATOMIC_RELAXED) < 4) {
        O2N_INFO("NVN: DLSS optimal settings for a %dx%d network (method %d): input %dx%d, "
                 "%dx%d to %dx%d",
                 b->w, b->h, b->method, w, h, dlss_div(b->w, 3), dlss_div(b->h, 3), b->w, b->h);
    }
    return true;
}

static bool nvnDlssNetworkInitialize(NvnDlssNet *n, const NvnDlssBuilder *b)
{
    static uint32_t serial;
    n->b = *b;
    n->magic = NVN_DLSS_MAGIC;
    n->evals = 0;
    n->serial = __atomic_add_fetch(&serial, 1, __ATOMIC_RELAXED);
    if (n->serial <= 8) {
        O2N_INFO("NVN: DLSS network %u: %dx%d, method %d (input 1/%d), preset %d, flags 0x%x: a "
                 "filtered scaled copy stands in (no DLSS on the Switch 1 GPU)",
                 n->serial, b->w, b->h, b->method, dlss_factor(b->method), b->preset, b->flags);
    }
    return true;
}

static void nvnDlssNetworkFinalize(NvnDlssNet *n)
{
    if (n && n->magic == NVN_DLSS_MAGIC) {
        if (n->serial <= 16) {
            O2N_INFO("NVN: DLSS network %u finalized after %u evaluations recorded", n->serial,
                     __atomic_load_n(&n->evals, __ATOMIC_RELAXED));
        }
        n->magic = 0;
    }
}

static bool nvnDlssNetworkResize(NvnDlssNet *n, int w, int h)
{
    (void)n;
    NOTE_ONCE("NVN: DLSS network resized to %dx%d (each evaluation copies onto the network's "
              "output size)",
              w, h);
    return true;
}

static void nvnDlssParametersSetDefaults(NvnDlssParams *p)
{
    o2n_memset(p, 0, sizeof(*p));
    p->pre_exposure = 1.0f;
    p->mv[0] = p->mv[1] = 1.0f;
}

static void dlss_set_tex(NvnDlssParams *p, int k, const NvnTex *t, const NvnView *v)
{
    p->tex[k] = t;
    if (v) {
        NOTE_ONCE("NVN: a DLSS texture was given with a view; the whole texture is used");
    }
}

static void nvnDlssParametersSetInputColor(NvnDlssParams *p, const NvnTex *t, const NvnView *v)
{
    dlss_set_tex(p, DLSS_COLOR, t, v);
}

static void nvnDlssParametersSetDepth(NvnDlssParams *p, const NvnTex *t, const NvnView *v)
{
    dlss_set_tex(p, DLSS_DEPTH, t, v);
}

static void nvnDlssParametersSetMotionVectors(NvnDlssParams *p, const NvnTex *t, const NvnView *v)
{
    dlss_set_tex(p, DLSS_MOTION, t, v);
}

static void nvnDlssParametersSetOutputColor(NvnDlssParams *p, const NvnTex *t, const NvnView *v)
{
    dlss_set_tex(p, DLSS_OUTPUT, t, v);
}

static void nvnDlssParametersSetBiasCurrentColorMask(NvnDlssParams *p, const NvnTex *t,
                                                     const NvnView *v)
{
    dlss_set_tex(p, DLSS_BIAS, t, v);
}

static void nvnDlssParametersSetExposureTexture(NvnDlssParams *p, const NvnTex *t,
                                                const NvnView *v)
{
    dlss_set_tex(p, DLSS_EXPOSURE, t, v);
}

static void nvnDlssParametersSetInputSubrectangleSize(NvnDlssParams *p, int w, int h)
{
    p->iw = w;
    p->ih = h;
}

static void dlss_set_base(NvnDlssParams *p, int k, int x, int y)
{
    p->base[k][0] = x;
    p->base[k][1] = y;
}

static void nvnDlssParametersSetInputColorSubrectangleBase(NvnDlssParams *p, int x, int y)
{
    dlss_set_base(p, DLSS_COLOR, x, y);
}

static void nvnDlssParametersSetDepthSubrectangleBase(NvnDlssParams *p, int x, int y)
{
    dlss_set_base(p, DLSS_DEPTH, x, y);
}

static void nvnDlssParametersSetMotionVectorSubrectangleBase(NvnDlssParams *p, int x, int y)
{
    dlss_set_base(p, DLSS_MOTION, x, y);
}

static void nvnDlssParametersSetOutputSubrectangleBase(NvnDlssParams *p, int x, int y)
{
    dlss_set_base(p, DLSS_OUTPUT, x, y);
}

static void nvnDlssParametersSetBiasCurrentColorSubrectangleBase(NvnDlssParams *p, int x, int y)
{
    dlss_set_base(p, DLSS_BIAS, x, y);
}

static void nvnDlssParametersSetMotionVectorScale(NvnDlssParams *p, float x, float y)
{
    p->mv[0] = x;
    p->mv[1] = y;
}

static void nvnDlssParametersSetJitterOffset(NvnDlssParams *p, float x, float y)
{
    p->jitter[0] = x;
    p->jitter[1] = y;
}

static void nvnDlssParametersSetPreExposure(NvnDlssParams *p, float e)
{
    p->pre_exposure = e;
}

static void nvnDlssParametersSetHistoryReset(NvnDlssParams *p, uint32_t on)
{
    p->reset = on & 0xFFu; /* an NVNboolean: only its low 8 bits are the game's */
}

static void nvnDlssParametersSetEvaluationIndex(NvnDlssParams *p, int i)
{
    (void)p;
    (void)i;
}

/* One side of the copy: the rectangle at (x, y) of size w x h, cut to the
   texture's level 0. False if nothing is left. */
static bool dlss_rect(const NvnTex *t, int32_t x, int32_t y, int32_t w, int32_t h,
                      NvnCopyRegion *r)
{
    x = x < 0 ? 0 : x;
    y = y < 0 ? 0 : y;
    w = w > 0 ? w : t->width - x;
    h = h > 0 ? h : t->height - y;
    w = x + w > t->width ? t->width - x : w;
    h = y + h > t->height ? t->height - y : h;
    *r = (NvnCopyRegion){x, y, 0, w, h, 1};
    return w > 0 && h > 0;
}

static void nvnCommandBufferEvaluateDlss(O2nNvnCmd *c, NvnDlssNet *n, const NvnDlssParams *p)
{
    const NvnTex *in = p ? p->tex[DLSS_COLOR] : NULL, *out = p ? p->tex[DLSS_OUTPUT] : NULL;
    if (!n || n->magic != NVN_DLSS_MAGIC || !in || !out || in->magic != NVN_TEX_MAGIC ||
        out->magic != NVN_TEX_MAGIC) {
        ONCE("NVN: nvnCommandBufferEvaluateDlss without a network made here or without its "
             "input or output colour texture; skipped");
        return;
    }
    NvnCopyRegion sr, dr;
    int32_t ow = n->b.w, oh = n->b.h;
    /* A title that sizes the network's output as its input times a scale
       of its own truncates: one or two texels short of the texture's edge,
       the output still covers to it (928 * (1280 / 928) can come out as
       1279). */
    int32_t ox = p->base[DLSS_OUTPUT][0] > 0 ? p->base[DLSS_OUTPUT][0] : 0;
    int32_t oy = p->base[DLSS_OUTPUT][1] > 0 ? p->base[DLSS_OUTPUT][1] : 0;
    if (ow > 0 && out->width - ox - ow > 0 && out->width - ox - ow <= 2) {
        ow = out->width - ox;
    }
    if (oh > 0 && out->height - oy - oh > 0 && out->height - oy - oh <= 2) {
        oh = out->height - oy;
    }
    if (!dlss_rect(in, p->base[DLSS_COLOR][0], p->base[DLSS_COLOR][1], p->iw, p->ih, &sr) ||
        !dlss_rect(out, p->base[DLSS_OUTPUT][0], p->base[DLSS_OUTPUT][1], ow, oh, &dr)) {
        ONCE("NVN: a DLSS evaluation whose input or output rectangle lies outside its texture "
             "(input %dx%d at %d,%d of %dx%d, output %dx%d at %d,%d of %dx%d); skipped",
             p->iw, p->ih, p->base[DLSS_COLOR][0], p->base[DLSS_COLOR][1], in->width, in->height,
             n->b.w, n->b.h, p->base[DLSS_OUTPUT][0], p->base[DLSS_OUTPUT][1], out->width,
             out->height);
        return;
    }
    /* Logged at each network's first evaluation and when the sizes change
       (a title with a dynamic resolution renders a new input size into the
       same textures), up to 32 lines. */
    static uint32_t logged, last_key;
    uint32_t key = (uint32_t)sr.width * 2654435761u ^ (uint32_t)sr.height * 40503u ^
                   (uint32_t)dr.width * 97u ^ (uint32_t)dr.height ^ (uint32_t)in->format << 24;
    bool first = __atomic_add_fetch(&n->evals, 1, __ATOMIC_RELAXED) == 1;
    if ((__atomic_exchange_n(&last_key, key, __ATOMIC_RELAXED) != key || first) &&
        __atomic_fetch_add(&logged, 1, __ATOMIC_RELAXED) < 32) {
        O2N_INFO("NVN: DLSS network %u: %dx%d at %d,%d of texture %u (%dx%d, format 0x%x) copied "
                 "filtered onto %dx%d at %d,%d of texture %u (%dx%d, format 0x%x)%s",
                 n->serial, sr.width, sr.height, sr.x, sr.y, in->slot, in->width, in->height,
                 in->format, dr.width, dr.height, dr.x, dr.y, out->slot, out->width, out->height,
                 out->format, p->reset ? ", history reset" : "");
    }
    /* The copy is marked: with Bilinear + sharpening or FSR 1 for the
       scene (scene_upscale) the replay runs that upscaler in its place
       (nvn_dk.c dlss_upscale), else it is the filtered copy. */
    nvnCommandBufferBarrier(c, NVN_BARRIER_ORDER_FRAGMENTS | NVN_BARRIER_INVALIDATE_TEXTURE);
    t2t_put(c, in, NULL, &sr, out, NULL, &dr, NVN_COPY_LINEAR_FILTER, REC_T2T_DLSS);
    nvnCommandBufferBarrier(c, NVN_BARRIER_ORDER_FRAGMENTS | NVN_BARRIER_INVALIDATE_TEXTURE);
}

/* --- NVN2 entry points the Switch 1 backend cannot carry ---------------------------------
 *
 * Ray tracing, mesh shaders, DLSS, dirty tile maps, variable rate shading
 * and the other Switch 2 features below have no counterpart on the Switch 1
 * GPU, or their prototypes are not known. Each says once in the log that it
 * was called and does nothing: no argument is read, so a guessed signature
 * cannot write through a pointer, and it returns 0 in both return registers
 * (x0 and v0), which is NVN's failure (FALSE, NULL, 0, 0.0f).
 * nvnDeviceGetInteger answers 0 (unsupported) for the capability items of
 * these features. */
#define S2(name, what)                                                                            \
    static uint64_t name##_calls;                                                                 \
    static uint64_t name(void)                                                                    \
    {                                                                                             \
        if (__atomic_fetch_add(&name##_calls, 1, __ATOMIC_RELAXED) == 0) {                        \
            O2N_ERR("NVN: " #name ": " what "; it does nothing here");                            \
        }                                                                                         \
        __asm__ volatile("movi v0.2d, #0" ::: "v0");                                              \
        return 0;                                                                                 \
    }

#define S2_RT "no ray tracing on the Switch 1 GPU"
#define S2_MESH "no mesh shaders on the Switch 1 GPU"
#define S2_DLSS "no DLSS on the Switch 1 GPU"
#define S2_DTM "no dirty tile maps or colour reduction on the Switch 1 GPU"
#define S2_VRS "no variable rate shading on the Switch 1 GPU"
#define S2_HDR "no HDR output here (the picture is SDR)"
#define S2_DEVCMD "no GPU-generated commands or device messages on the Switch 1 backend"
#define S2_GL "no OpenGL interop here"
#define S2_SUB "no shader subroutines on the Switch 1 backend"
#define S2_S2U "a Switch 2 call whose prototype is not known"
/* (command buffer, compare function, reference, mask): a stencil test for
   zcull to cull by. Zcull only skips work the test would drop anyway. */
#define S2_ZCULL "a stencil hint for zcull; the picture is the same without it"

/* Calls whose doing nothing is what the Switch 1 GPU would do: scheduling
   hints (it runs the work in order anyway), the stencil hint for zcull (the
   same picture) and the DLSS debug overlay's switches (no DLSS, so no
   overlay; the stand-in draws none). Said once as a note, not an error. They
   return nothing. */
#define S2_NOP(name, what)                                                                         \
    static uint64_t name##_calls;\
    static void name(void)                                                                         \
    {                                                                                              \
        if (__atomic_fetch_add(&name##_calls, 1, __ATOMIC_RELAXED) == 0) {                                \
            O2N_INFO("NVN: " #name ": " what "; nothing to do here");                             \
        }                                                                                          \
    }
#define S2_HINT "a Switch 2 scheduling hint (the Switch 1 GPU runs the work in order)"
#define S2_OVERLAY "the DLSS debug overlay's switch (no DLSS overlay is drawn)"


/* One entry and counter per stub, including games that call more than 32. */
#define NVN_S2_STUBS(X) \
    X(nvnCommandBufferBeginDeviceCommands, S2_DEVCMD) \
    X(nvnCommandBufferBindAccelerationStructure, S2_RT) \
    X(nvnCommandBufferBindAccelerationStructures, S2_RT) \
    X(nvnCommandBufferBindAccelerationStructuresDeferred, S2_RT) \
    X(nvnCommandBufferBindDeviceMessageBuffer, S2_DEVCMD) \
    X(nvnCommandBufferBindDeviceMessageBufferDeferred, S2_DEVCMD) \
    X(nvnCommandBufferBindShadingRateImage, S2_VRS) \
    X(nvnCommandBufferBuildAccelerationStructures, S2_RT) \
    X(nvnCommandBufferCompactAccelerationStructure, S2_RT) \
    X(nvnCommandBufferComputeDirtyTileMap, S2_DTM) \
    X(nvnCommandBufferComputeDirtyTileMapEx, S2_DTM) \
    X(nvnCommandBufferCopyAccelerationStructure, S2_RT) \
    X(nvnCommandBufferDispatchRays, S2_RT) \
    X(nvnCommandBufferDispatchRaysIndirect, S2_RT) \
    X(nvnCommandBufferDrawMeshTasks, S2_MESH) \
    X(nvnCommandBufferDrawMeshTasks3D, S2_MESH) \
    X(nvnCommandBufferDrawMeshTasks3DIndirect, S2_MESH) \
    X(nvnCommandBufferDrawMeshTasksIndirect, S2_MESH) \
    X(nvnCommandBufferEnableExclusiveScissor, S2_S2U) \
    X(nvnCommandBufferEndDeviceCommands, S2_DEVCMD) \
    X(nvnCommandBufferGetAccelerationStructureVisualizationData, S2_RT) \
    X(nvnCommandBufferMultiDrawMeshTasks3DIndirect, S2_MESH) \
    X(nvnCommandBufferMultiDrawMeshTasks3DIndirectCount, S2_MESH) \
    X(nvnCommandBufferMultiDrawMeshTasksIndirect, S2_MESH) \
    X(nvnCommandBufferMultiDrawMeshTasksIndirectCount, S2_MESH) \
    X(nvnCommandBufferOverrideSubtileSize, S2_DTM) \
    X(nvnCommandBufferRelocateAccelerationStructure, S2_RT) \
    X(nvnCommandBufferResetDeviceMessageBuffer, S2_DEVCMD) \
    X(nvnCommandBufferResetDeviceMessageBufferDeferred, S2_DEVCMD) \
    X(nvnCommandBufferSetColorReductionEnable, S2_DTM) \
    X(nvnCommandBufferSetColorReductionThresholds, S2_DTM) \
    X(nvnCommandBufferSetConservativeRasterMode, S2_S2U) \
    X(nvnCommandBufferSetExclusiveScissor, S2_S2U) \
    X(nvnCommandBufferSetExclusiveScissors, S2_S2U) \
    X(nvnCommandBufferSetFloatBlendClamp, S2_S2U) \
    X(nvnCommandBufferSetRepresentativeFragmentTest, S2_S2U) \
    X(nvnCommandBufferSetShadingRatePaletteMode, S2_VRS) \
    X(nvnCommandBufferSetStencilCullCriteria, S2_S2U) \
    X(nvnCommandBufferSetZCullZF32CompressionEnable, S2_S2U) \
    X(nvnCommandBufferShadingRateImagePalette, S2_VRS) \
    X(nvnCommandBufferSubmitDeviceCommands, S2_DEVCMD) \
    X(nvnDeviceCalculateAccelerationStructureMemoryRequirements, S2_RT) \
    X(nvnDeviceCommandBufferGetHandle, S2_DEVCMD) \
    X(nvnDeviceCommandBufferSetCommandMemorySize, S2_DEVCMD) \
    X(nvnDeviceCommandBufferSetComputeMemorySize, S2_DEVCMD) \
    X(nvnDeviceCommandBufferSetDefaults, S2_DEVCMD) \
    X(nvnDeviceCommandBufferSetDevice, S2_DEVCMD) \
    X(nvnDeviceCommandBufferSetStorage, S2_DEVCMD) \
    X(nvnDeviceCompactAccelerationStructure, S2_RT) \
    X(nvnDeviceCopyAccelerationStructure, S2_RT) \
    X(nvnDeviceGetCommandHandleMemorySize, S2_DEVCMD) \
    X(nvnDeviceGetUniformBufferHandle, S2_S2U) \
    X(nvnDeviceMessageBufferBeginMessages, S2_DEVCMD) \
    X(nvnDeviceMessageBufferEndMessages, S2_DEVCMD) \
    X(nvnDeviceMessageBufferGetNextMessage, S2_DEVCMD) \
    X(nvnDeviceMessageBufferReset, S2_DEVCMD) \
    X(nvnDeviceMessageBufferSetDefaults, S2_DEVCMD) \
    X(nvnDeviceMessageBufferSetDevice, S2_DEVCMD) \
    X(nvnDeviceMessageBufferSetStorage, S2_DEVCMD) \
    X(nvnDeviceRegisterFastClearColoriIndex, S2_S2U) \
    X(nvnDeviceRegisterFastClearColorIndex, S2_S2U) \
    X(nvnDeviceRegisterFastClearColoruiIndex, S2_S2U) \
    X(nvnDeviceRegisterFastClearDepthIndex, S2_S2U) \
    X(nvnDeviceRegisterFastClearStencilIndex, S2_S2U) \
    X(nvnDeviceRelocateAccelerationStructure, S2_RT) \
    X(nvnDirtyTileMapParametersGetConstantColorTable, S2_DTM) \
    X(nvnDirtyTileMapParametersGetDepthStencilMask, S2_DTM) \
    X(nvnDirtyTileMapParametersGetExpandFootprint, S2_DTM) \
    X(nvnDirtyTileMapParametersGetInputs, S2_DTM) \
    X(nvnDirtyTileMapParametersGetOutputs, S2_DTM) \
    X(nvnDirtyTileMapParametersGetTexture, S2_DTM) \
    X(nvnDirtyTileMapParametersSetConstantColorTable, S2_DTM) \
    X(nvnDirtyTileMapParametersSetDefaults, S2_DTM) \
    X(nvnDirtyTileMapParametersSetDepthStencilMask, S2_DTM) \
    X(nvnDirtyTileMapParametersSetExpandFootprint, S2_DTM) \
    X(nvnDirtyTileMapParametersSetInputs, S2_DTM) \
    X(nvnDirtyTileMapParametersSetOutputs, S2_DTM) \
    X(nvnDirtyTileMapParametersSetTexture, S2_DTM) \
    X(nvnDlssNetworkBuilderGetDevice, S2_DLSS) \
    X(nvnDlssNetworkBuilderGetFlags, S2_DLSS) \
    X(nvnDlssNetworkBuilderGetMaxEvaluationEntries, S2_DLSS) \
    X(nvnDlssNetworkBuilderGetMemory, S2_DLSS) \
    X(nvnDlssNetworkBuilderGetMemorySize, S2_DLSS) \
    X(nvnDlssNetworkBuilderGetMethod, S2_DLSS) \
    X(nvnDlssNetworkBuilderGetOutputResolution, S2_DLSS) \
    X(nvnDlssNetworkBuilderGetPreset, S2_DLSS) \
    X(nvnDlssNetworkBuilderGetTextureIDs, S2_DLSS) \
    X(nvnDlssNetworkBuilderGetTexturePool, S2_DLSS) \
    X(nvnDlssParametersGetBiasCurrentColorSubrectangleBase, S2_DLSS) \
    X(nvnDlssParametersGetDepthSubrectangleBase, S2_DLSS) \
    X(nvnDlssParametersGetEvaluationIndex, S2_DLSS) \
    X(nvnDlssParametersGetHistoryReset, S2_DLSS) \
    X(nvnDlssParametersGetInputColorSubrectangleBase, S2_DLSS) \
    X(nvnDlssParametersGetInputSubrectangleSize, S2_DLSS) \
    X(nvnDlssParametersGetJitterOffset, S2_DLSS) \
    X(nvnDlssParametersGetMotionVectorScale, S2_DLSS) \
    X(nvnDlssParametersGetMotionVectorSubrectangleBase, S2_DLSS) \
    X(nvnDlssParametersGetOutputSubrectangleBase, S2_DLSS) \
    X(nvnDlssParametersGetPreExposure, S2_DLSS) \
    X(nvnEventBuilderGetStorage, S2_S2U) \
    X(nvnMultisampleStateGetSampleLocations, S2_S2U) \
    X(nvnProgramBuilderGetDebugDataHashes, S2_S2U) \
    X(nvnProgramBuilderGetMaxCallableRecursionDepth, S2_RT) \
    X(nvnProgramBuilderGetMaxTraceRecursionDepth, S2_RT) \
    X(nvnProgramBuilderGetProgramRayTracingFlags, S2_RT) \
    X(nvnProgramBuilderGetRayTracingModuleCount, S2_RT) \
    X(nvnProgramBuilderGetRayTracingModuleData, S2_RT) \
    X(nvnProgramBuilderGetSubroutineLinkage, S2_SUB) \
    X(nvnProgramBuilderGetSubroutineLinkageCount, S2_SUB) \
    X(nvnProgramBuilderSetMaxCallableRecursionDepth, S2_RT) \
    X(nvnProgramBuilderSetMaxTraceRecursionDepth, S2_RT) \
    X(nvnProgramBuilderSetProgramRayTracingFlags, S2_RT) \
    X(nvnProgramBuilderSetRayTracingModules, S2_RT) \
    X(nvnProgramBuilderSetSubroutineLinkage, S2_SUB) \
    X(nvnProgramGetDeviceComputeMemorySize, S2_DEVCMD) \
    X(nvnProgramGetShaderGroupHandle, S2_RT) \
    X(nvnProgramGetSubtileSize, S2_DTM) \
    X(nvnQueueGetTotalRayTracingMemoryUsed, S2_RT) \
    X(nvnSyncCreateGLSync, S2_GL) \
    X(nvnSyncInitializeFromFencedGLSync, S2_GL) \
    X(nvnWindowBuilderGetHdrContentMetadata, S2_HDR) \
    X(nvnWindowBuilderGetHdrDisplayMetadata, S2_HDR) \
    X(nvnWindowBuilderSetHdrContentMetadata, S2_HDR) \
    X(nvnWindowBuilderSetHdrDisplayMetadata, S2_HDR) \
    X(nvnWindowGetHdrContentMetadata, S2_HDR) \
    X(nvnWindowGetHdrDisplayMetadata, S2_HDR) \
    X(nvnWindowSetHdrContentMetadata, S2_HDR) \
    X(nvnWindowSetHdrDisplayMetadata, S2_HDR)

#define NVN_S2_HINTS(X) \
    X(nvnCommandBufferSetComputeOverlapMode, S2_HINT) \
    X(nvnCommandBufferSetComputeWorkloadPriority, S2_HINT) \
    X(nvnCommandBufferSetGraphicsWorkloadPriority, S2_HINT) \
    X(nvnCommandBufferSetResourceOccupancy, S2_HINT) \
    X(nvnDlssParametersSetOverlayDebugLayer, S2_OVERLAY) \
    X(nvnDlssParametersSetOverlayFullScreen, S2_OVERLAY) \
    X(nvnDlssParametersSetOverlayJitterDebug, S2_OVERLAY) \
    X(nvnDlssParametersSetOverlayShowNans, S2_OVERLAY)

NVN_S2_STUBS(S2)
NVN_S2_HINTS(S2_NOP)
#undef S2_NOP
#undef S2

#define S2_ENTRY(name, what) {#name, &name##_calls},
const NvnS2Stub g_o2n_nvn_s2_stubs[] = {NVN_S2_STUBS(S2_ENTRY) NVN_S2_HINTS(S2_ENTRY)};
const size_t g_o2n_nvn_s2_stub_count = O2N_ARRAY_SIZE(g_o2n_nvn_s2_stubs);
#undef S2_ENTRY
#undef NVN_S2_STUBS
#undef NVN_S2_HINTS

#undef S2_RT
#undef S2_MESH
#undef S2_DLSS
#undef S2_DTM
#undef S2_VRS
#undef S2_HDR
#undef S2_DEVCMD
#undef S2_GL
#undef S2_SUB
#undef S2_HINT
#undef S2_S2U

/* Commands with no effect on this backend's output: tiled caching (the
   Switch 1 GPU's binning is driven by deko3d itself), scratch memory
   (deko3d's queue owns it), debug groups, labels and markers, GPU
   checkpoints (crash breadcrumbs), and saving or restoring ZCull data
   (deko3d keeps no ZCull state to save; depth tests stay exact). */
static void nvn_ignored(void)
{
}

/* --- the table --------------------------------------------------------------------------- */

typedef struct {
    const char *name;
    void *fn;
} Entry;

#define E(f) {#f, (void *)&f}
#define EI(name) {name, (void *)&nvn_ignored}

static const Entry g_entries[] = {
    E(nvnDeviceBuilderSetDefaults),
    E(nvnDeviceBuilderSetFlags),
    E(nvnDeviceInitialize),
    E(nvnDeviceFinalize),
    E(nvnDeviceGetInteger),
    E(nvnDeviceSetWindowOriginMode),
    E(nvnDeviceSetDepthMode),
    E(nvnDeviceGetTextureHandle),
    E(nvnDeviceGetImageHandle),
    E(nvnDeviceFinalizeCommandHandle),
    E(nvnQueueBuilderSetDefaults),
    E(nvnQueueBuilderSetDevice),
    E(nvnQueueBuilderSetFlags),
    E(nvnQueueBuilderSetCommandMemorySize),
    E(nvnQueueBuilderSetComputeMemorySize),
    E(nvnQueueBuilderSetControlMemorySize),
    E(nvnQueueBuilderSetCommandFlushThreshold),
    E(nvnQueueBuilderSetPrimaryQueue),
    E(nvnQueueInitialize),
    E(nvnQueueFinalize),
    E(nvnQueueSubmitCommands),
    E(nvnQueueFlush),
    E(nvnQueueFinish),
    E(nvnQueueFenceSync),
    E(nvnQueueWaitSync),
    E(nvnQueuePresentTexture),
    E(nvnSyncInitialize),
    E(nvnSyncFinalize),
    E(nvnSyncWait),
    E(nvnMemoryPoolBuilderSetDefaults),
    E(nvnMemoryPoolBuilderSetDevice),
    E(nvnMemoryPoolBuilderSetFlags),
    E(nvnMemoryPoolBuilderSetStorage),
    E(nvnMemoryPoolInitialize),
    E(nvnMemoryPoolFinalize),
    E(nvnMemoryPoolMap),
    E(nvnMemoryPoolFlushMappedRange),
    E(nvnMemoryPoolInvalidateMappedRange),
    E(nvnMemoryPoolGetBufferAddress),
    E(nvnMemoryPoolGetFlags),
    E(nvnBufferBuilderSetDefaults),
    E(nvnBufferBuilderSetDevice),
    E(nvnBufferBuilderSetStorage),
    E(nvnBufferInitialize),
    E(nvnBufferFinalize),
    E(nvnBufferGetAddress),
    E(nvnBufferGetMemoryPool),
    E(nvnBufferGetSize),
    E(nvnBufferMap),
    E(nvnBufferFlushMappedRange),
    E(nvnBufferInvalidateMappedRange),
    E(nvnTextureBuilderSetDefaults),
    E(nvnTextureBuilderSetDevice),
    E(nvnTextureBuilderSetFlags),
    E(nvnTextureBuilderSetTarget),
    E(nvnTextureBuilderSetFormat),
    E(nvnTextureBuilderSetWidth),
    E(nvnTextureBuilderSetHeight),
    E(nvnTextureBuilderSetDepth),
    E(nvnTextureBuilderSetSize1D),
    E(nvnTextureBuilderSetSize2D),
    E(nvnTextureBuilderSetSize3D),
    E(nvnTextureBuilderSetLevels),
    E(nvnTextureBuilderSetSamples),
    E(nvnTextureBuilderSetStride),
    E(nvnTextureBuilderSetStorage),
    E(nvnTextureBuilderSetPackagedTextureLayout),
    E(nvnTextureBuilderGetWidth),
    E(nvnTextureBuilderGetHeight),
    E(nvnTextureBuilderGetStorageSize),
    E(nvnTextureBuilderGetStorageAlignment),
    E(nvnTextureInitialize),
    {"nvnNativeImageInitialize", (void *)&o2n_nvn_native_image_initialize},
    {"nvnNativeImageFinalize", (void *)&o2n_nvn_native_image_finalize},
    {"nvnTextureInitializeFromNativeImage", (void *)&o2n_nvn_texture_initialize_from_native_image},
    E(nvnTextureFinalize),
    E(nvnTextureGetWidth),
    E(nvnTextureGetHeight),
    E(nvnTextureGetFormat),
    E(nvnTextureGetFlags),
    E(nvnTextureGetTarget),
    E(nvnTextureGetStorageSize),
    E(nvnTextureGetTextureAddress),
    E(nvnTextureWriteTexels),
    E(nvnTextureReadTexels),
    E(nvnTextureFlushTexels),
    E(nvnTextureInvalidateTexels),
    E(nvnTextureViewSetDefaults),
    E(nvnTextureViewSetLevels),
    E(nvnTextureViewSetLayers),
    E(nvnTextureViewSetFormat),
    E(nvnTextureViewSetTarget),
    E(nvnTextureViewSetSwizzle),
    E(nvnTextureViewSetDepthStencilMode),
    E(nvnTexturePoolInitialize),
    E(nvnTexturePoolFinalize),
    E(nvnTexturePoolGetMemoryPool),
    E(nvnTexturePoolGetMemoryOffset),
    E(nvnTexturePoolGetSize),
    E(nvnTexturePoolRegisterTexture),
    E(nvnTexturePoolRegisterImage),
    E(nvnSamplerPoolInitialize),
    E(nvnSamplerPoolFinalize),
    {"nvnSamplerPoolGetMemoryPool", (void *)&nvnTexturePoolGetMemoryPool},
    {"nvnSamplerPoolGetMemoryOffset", (void *)&nvnTexturePoolGetMemoryOffset},
    {"nvnSamplerPoolGetSize", (void *)&nvnTexturePoolGetSize},
    E(nvnSamplerPoolRegisterSampler),
    E(nvnSamplerPoolRegisterSamplerBuilder),
    E(nvnSamplerBuilderSetDevice),
    E(nvnSamplerBuilderSetMinMagFilter),
    E(nvnSamplerBuilderSetWrapMode),
    E(nvnSamplerBuilderSetLodClamp),
    E(nvnSamplerBuilderSetLodBias),
    E(nvnSamplerBuilderSetCompare),
    E(nvnSamplerBuilderSetBorderColor),
    E(nvnSamplerBuilderSetMaxAnisotropy),
    E(nvnSamplerBuilderSetReductionFilter),
    E(nvnSamplerInitialize),
    E(nvnSamplerFinalize),
    E(nvnProgramInitialize),
    E(nvnProgramSetShaders),
    E(nvnProgramFinalize),
    E(nvnWindowBuilderSetDefaults),
    E(nvnWindowBuilderSetDevice),
    E(nvnWindowBuilderSetNativeWindow),
    E(nvnWindowBuilderSetPresentInterval),
    E(nvnWindowBuilderSetTextures),
    E(nvnWindowInitialize),
    E(nvnWindowFinalize),
    E(nvnWindowAcquireTexture),
    E(nvnWindowGetPresentInterval),
    E(nvnWindowSetPresentInterval),
    E(nvnWindowSetCrop),
    E(nvnCommandBufferInitialize),
    E(nvnCommandBufferFinalize),
    E(nvnCommandBufferSetMemoryCallback),
    E(nvnCommandBufferSetMemoryCallbackData),
    E(nvnCommandBufferAddCommandMemory),
    E(nvnCommandBufferAddControlMemory),
    E(nvnCommandBufferBeginRecording),
    E(nvnCommandBufferEndRecording),
    E(nvnCommandBufferGetCommandMemoryUsed),
    E(nvnCommandBufferGetControlMemoryUsed),
    E(nvnCommandBufferSetRecordingMode),
    E(nvnCommandBufferSetCopyRowStride),
    E(nvnCommandBufferSetCopyImageStride),
    E(nvnCommandBufferSetRenderTargets),
    E(nvnCommandBufferSetViewports),
    E(nvnCommandBufferSetViewport),
    E(nvnCommandBufferSetDepthRanges),
    E(nvnCommandBufferSetDepthRange),
    E(nvnCommandBufferSetScissors),
    E(nvnCommandBufferSetScissor),
    E(nvnCommandBufferClearColor),
    E(nvnCommandBufferClearDepthStencil),
    E(nvnCommandBufferBindProgram),
    E(nvnCommandBufferBindUniformBuffer),
    E(nvnCommandBufferBindStorageBuffer),
    E(nvnCommandBufferBindVertexBuffer),
    E(nvnCommandBufferBindTexture),
    E(nvnCommandBufferBindImage),
    E(nvnCommandBufferBindVertexAttribState),
    E(nvnCommandBufferBindVertexStreamState),
    E(nvnCommandBufferBindBlendState),
    E(nvnCommandBufferBindColorState),
    E(nvnCommandBufferBindChannelMaskState),
    E(nvnCommandBufferBindDepthStencilState),
    E(nvnCommandBufferBindPolygonState),
    E(nvnCommandBufferBindMultisampleState),
    E(nvnCommandBufferSetTexturePool),
    E(nvnCommandBufferSetSamplerPool),
    E(nvnCommandBufferDrawArrays),
    E(nvnCommandBufferDrawArraysInstanced),
    E(nvnCommandBufferDrawElements),
    E(nvnCommandBufferDrawElementsBaseVertex),
    E(nvnCommandBufferDrawElementsInstanced),
    E(nvnCommandBufferDrawArraysIndirect),
    E(nvnCommandBufferDrawElementsIndirect),
    E(nvnCommandBufferDispatchCompute),
    E(nvnCommandBufferBarrier),
    E(nvnCommandBufferFenceSync),
    E(nvnCommandBufferWaitSync),
    E(nvnCommandBufferCopyBufferToBuffer),
    E(nvnCommandBufferCopyBufferToTexture),
    E(nvnCommandBufferCopyTextureToTexture),
    E(nvnCommandBufferCopyTextureToBuffer),
    E(nvnCommandBufferSetPrimitiveRestart),
    E(nvnCommandBufferSetPatchSize),
    E(nvnCommandBufferSetRasterizerDiscard),
    E(nvnCommandBufferSetPolygonOffsetClamp),
    E(nvnCommandBufferSetDepthBounds),
    E(nvnCommandBufferSetStencilMask),
    E(nvnCommandBufferSetStencilRef),
    E(nvnCommandBufferSetStencilValueMask),
    E(nvnCommandBufferReportCounter),
    E(nvnCommandBufferResetCounter),
    E(nvnCommandBufferBeginTransformFeedback),
    E(nvnCommandBufferEndTransformFeedback),
    E(nvnCommandBufferBindTransformFeedbackBuffer),
    E(nvnCommandBufferDrawTransformFeedback),
    E(nvnCommandBufferSetTiledCacheAction),
    E(nvnCommandBufferSetTiledCacheTileSize),
    EI("nvnCommandBufferSetShaderScratchMemory"),
    EI("nvnCommandBufferPushDebugGroupGraphics"),
    EI("nvnCommandBufferPopDebugGroupGraphics"),
    EI("nvnCommandBufferPushDebugGroupCompute"),
    EI("nvnCommandBufferPopDebugGroupCompute"),
    EI("nvnCommandBufferInsertDebugMarker"),
    EI("nvnTexturePoolSetDebugLabel"),
    EI("nvnSamplerPoolSetDebugLabel"),
    EI("nvnMemoryPoolSetDebugLabel"),
    EI("nvnTextureSetDebugLabel"),
    EI("nvnBufferSetDebugLabel"),
    EI("nvnProgramSetDebugLabel"),
    EI("nvnSyncSetDebugLabel"),
    EI("nvnQueueSetDebugLabel"),
    EI("nvnWindowSetDebugLabel"),
    EI("nvnCommandBufferSetDebugLabel"),
    EI("nvnSamplerSetDebugLabel"),
    /* More NVN entry points: */
    E(nvnCommandBufferBindCoverageModulationTable),
    E(nvnCommandBufferBindImages),
    E(nvnCommandBufferBindSeparateSampler),
    E(nvnCommandBufferBindSeparateSamplers),
    E(nvnCommandBufferBindSeparateTexture),
    E(nvnCommandBufferBindSeparateTextures),
    E(nvnCommandBufferBindStorageBuffers),
    E(nvnCommandBufferBindTextures),
    E(nvnCommandBufferBindTransformFeedbackBuffers),
    E(nvnCommandBufferBindUniformBuffers),
    E(nvnCommandBufferBindVertexBuffers),
    E(nvnCommandBufferCallCommands),
    E(nvnCommandBufferClearBuffer),
    E(nvnCommandBufferClearColori),
    E(nvnCommandBufferClearColorui),
    E(nvnCommandBufferClearTexture),
    E(nvnCommandBufferClearTexturei),
    E(nvnCommandBufferClearTextureui),
    E(nvnCommandBufferCopyCommands),
    E(nvnCommandBufferDiscardColor),
    E(nvnCommandBufferDiscardDepthStencil),
    E(nvnCommandBufferDispatchComputeIndirect),
    E(nvnCommandBufferDownsample),
    E(nvnCommandBufferDownsampleTextureView),
    E(nvnCommandBufferDrawTexture),
    E(nvnCommandBufferGetCommandMemoryFree),
    E(nvnCommandBufferGetCommandMemorySize),
    E(nvnCommandBufferGetControlMemoryFree),
    E(nvnCommandBufferGetControlMemorySize),
    E(nvnCommandBufferGetCopyImageStride),
    E(nvnCommandBufferGetCopyRowStride),
    E(nvnCommandBufferGetMemoryCallback),
    E(nvnCommandBufferGetMemoryCallbackData),
    E(nvnCommandBufferIsRecording),
    E(nvnCommandBufferMultiDrawArraysIndirectCount),
    E(nvnCommandBufferMultiDrawElementsIndirectCount),
    E(nvnCommandBufferPauseTransformFeedback),
    E(nvnCommandBufferReportValue),
    E(nvnCommandBufferResolveDepthBuffer),
    E(nvnCommandBufferResumeTransformFeedback),
    E(nvnCommandBufferSetAlphaRef),
    E(nvnCommandBufferSetBlendColor),
    E(nvnCommandBufferSetCommandMemoryCallbackEnabled),
    E(nvnCommandBufferSetComputeEnable),
    E(nvnCommandBufferSetComputeEnableConditional),
    E(nvnCommandBufferSetConservativeRasterDilate),
    E(nvnCommandBufferSetConservativeRasterEnable),
    E(nvnCommandBufferSetControlMemoryCallbackEnabled),
    E(nvnCommandBufferSetCopyEnable),
    E(nvnCommandBufferSetCopyEnableConditional),
    E(nvnCommandBufferSetDepthClamp),
    E(nvnCommandBufferSetInnerTessellationLevels),
    E(nvnCommandBufferSetLineWidth),
    E(nvnCommandBufferSetOuterTessellationLevels),
    E(nvnCommandBufferSetPointSize),
    E(nvnCommandBufferSetProgramSubroutines),
    E(nvnCommandBufferSetRenderEnable),
    E(nvnCommandBufferSetRenderEnableConditional),
    E(nvnCommandBufferSetSampleMask),
    E(nvnCommandBufferSetSubpixelPrecisionBias),
    E(nvnCommandBufferSetViewportSwizzles),
    E(nvnCommandBufferSignalEvent),
    E(nvnCommandBufferTiledDownsample),
    E(nvnCommandBufferTiledDownsampleTextureView),
    E(nvnCommandBufferUpdateUniformBuffer),
    E(nvnCommandBufferWaitEvent),
    E(nvnDeviceGenerateDebugDomainId),
    E(nvnDeviceGetCurrentTimestampInNanoseconds),
    E(nvnDeviceGetSeparateSamplerHandle),
    E(nvnDeviceGetSeparateTextureHandle),
    E(nvnDeviceGetTexelFetchHandle),
    E(nvnDeviceGetTimestampInNanoseconds),
    E(nvnDeviceInstallDebugCallback),
    E(nvnDeviceIsExternalDebuggerAttached),
    E(nvnDeviceRegisterFastClearColor),
    E(nvnDeviceRegisterFastClearColori),
    E(nvnDeviceRegisterFastClearColorui),
    E(nvnDeviceRegisterFastClearDepth),
    E(nvnDeviceRegisterFastClearStencil),
    E(nvnDeviceSetIntermediateShaderCache),
    E(nvnDeviceWalkDebugDatabase),
    E(nvnEventFinalize),
    E(nvnEventGetValue),
    E(nvnEventInitialize),
    E(nvnEventSignal),
    E(nvnMemoryPoolMapVirtual),
    E(nvnProgramBuilderGetDevice),
    E(nvnProgramBuilderGetSampleShading),
    E(nvnProgramBuilderGetShaderCount),
    E(nvnProgramBuilderGetShaders),
    E(nvnProgramBuilderSetDefaults),
    E(nvnProgramBuilderSetDevice),
    E(nvnProgramBuilderSetSampleShading),
    E(nvnProgramBuilderSetShaders),
    E(nvnProgramGetScratchBytesPerWarp),
    E(nvnProgramInitializeFromBuilder),
    E(nvnProgramSetSampleShading),
    E(nvnProgramSetShadersExt),
    E(nvnProgramSetSubroutineLinkage),
    E(nvnQueueGetError),
    E(nvnQueueGetTotalCommandMemoryUsed),
    E(nvnQueueGetTotalComputeMemoryUsed),
    E(nvnQueueGetTotalControlMemoryUsed),
    E(nvnQueueResetMemoryUsageCounts),
    E(nvnTextureBuilderGetViewOffset),
    E(nvnTextureGetViewOffset),
    E(nvnTextureReadTexelsStrided),
    E(nvnTextureWriteTexelsStrided),
    E(nvnWindowSetNumActiveTextures),
    EI("nvnCommandBufferInsertCheckpointDynamic"),
    EI("nvnCommandBufferInsertCheckpointStatic"),
    EI("nvnCommandBufferInsertDebugMarkerCompute"),
    EI("nvnCommandBufferInsertDebugMarkerGraphics"),
    EI("nvnCommandBufferPopDebugGroup"),
    EI("nvnCommandBufferPushDebugGroup"),
    EI("nvnCommandBufferRestoreZCullData"),
    EI("nvnCommandBufferSaveZCullData"),
    EI("nvnDeviceSetAutomaticCheckpointsByDebugGroup"),
    EI("nvnDeviceSetAutomaticCheckpointsEnable"),
    EI("nvnDeviceSetAutomaticCheckpointsMask"),
    EI("nvnDeviceSetAutomaticCheckpointsSamplingInterval"),
    EI("nvnDeviceSetCheckpointCallStacksEnable"),
    EI("nvnDeviceSetCheckpointMaxCallStacksDepth"),
    EI("nvnDeviceSetDebugLabel"),
    EI("nvnProgramBuilderSetDebugDataHashes"),
    /* NVN2 entry points with no Switch 1 counterpart (S2): */
    E(nvnCommandBufferBeginDeviceCommands),
    E(nvnCommandBufferBindAccelerationStructure),
    E(nvnCommandBufferBindAccelerationStructures),
    E(nvnCommandBufferBindAccelerationStructuresDeferred),
    E(nvnCommandBufferBindDeviceMessageBuffer),
    E(nvnCommandBufferBindDeviceMessageBufferDeferred),
    E(nvnCommandBufferBindImagesDeferred),
    E(nvnCommandBufferBindSeparateSamplersDeferred),
    E(nvnCommandBufferBindSeparateTexturesDeferred),
    E(nvnCommandBufferBindShadingRateImage),
    E(nvnCommandBufferBindStorageBuffersDeferred),
    E(nvnCommandBufferBindTexturesDeferred),
    E(nvnCommandBufferBindUniformBuffersDeferred),
    E(nvnCommandBufferBuildAccelerationStructures),
    E(nvnCommandBufferCompactAccelerationStructure),
    E(nvnCommandBufferComputeDirtyTileMap),
    E(nvnCommandBufferComputeDirtyTileMapEx),
    E(nvnCommandBufferCopyAccelerationStructure),
    E(nvnCommandBufferDispatchRays),
    E(nvnCommandBufferDispatchRaysIndirect),
    E(nvnCommandBufferDrawMeshTasks),
    E(nvnCommandBufferDrawMeshTasks3D),
    E(nvnCommandBufferDrawMeshTasks3DIndirect),
    E(nvnCommandBufferDrawMeshTasksIndirect),
    E(nvnCommandBufferEnableExclusiveScissor),
    E(nvnCommandBufferEndDeviceCommands),
    E(nvnCommandBufferEvaluateDlss),
    E(nvnCommandBufferGetAccelerationStructureVisualizationData),
    E(nvnCommandBufferMultiDrawMeshTasks3DIndirect),
    E(nvnCommandBufferMultiDrawMeshTasks3DIndirectCount),
    E(nvnCommandBufferMultiDrawMeshTasksIndirect),
    E(nvnCommandBufferMultiDrawMeshTasksIndirectCount),
    E(nvnCommandBufferOverrideSubtileSize),
    E(nvnCommandBufferPushComputeConstants),
    E(nvnCommandBufferPushComputeConstantsDeferred),
    E(nvnCommandBufferPushGraphicsConstants),
    E(nvnCommandBufferPushGraphicsConstantsDeferred),
    E(nvnCommandBufferRelocateAccelerationStructure),
    E(nvnCommandBufferResetDeviceMessageBuffer),
    E(nvnCommandBufferResetDeviceMessageBufferDeferred),
    E(nvnCommandBufferSetColorReductionEnable),
    E(nvnCommandBufferSetColorReductionThresholds),
    E(nvnCommandBufferSetComputeOverlapMode),
    E(nvnCommandBufferSetComputeWorkloadPriority),
    E(nvnCommandBufferSetConservativeRasterMode),
    E(nvnCommandBufferSetExclusiveScissor),
    E(nvnCommandBufferSetExclusiveScissors),
    E(nvnCommandBufferSetFloatBlendClamp),
    E(nvnCommandBufferSetGeometryProcessingMode),
    E(nvnCommandBufferSetGraphicsWorkloadPriority),
    E(nvnCommandBufferSetProvokingVertexMode),
    E(nvnCommandBufferSetRepresentativeFragmentTest),
    E(nvnCommandBufferSetResourceOccupancy),
    E(nvnCommandBufferSetShadingRatePaletteMode),
    E(nvnCommandBufferSetStencilCullCriteria),
    E(nvnCommandBufferSetZCullZF32CompressionEnable),
    E(nvnCommandBufferShadingRateImagePalette),
    E(nvnCommandBufferSubmitDeviceCommands),
    E(nvnDeviceCalculateAccelerationStructureMemoryRequirements),
    E(nvnDeviceCommandBufferGetHandle),
    E(nvnDeviceCommandBufferSetCommandMemorySize),
    E(nvnDeviceCommandBufferSetComputeMemorySize),
    E(nvnDeviceCommandBufferSetDefaults),
    E(nvnDeviceCommandBufferSetDevice),
    E(nvnDeviceCommandBufferSetStorage),
    E(nvnDeviceCompactAccelerationStructure),
    E(nvnDeviceCopyAccelerationStructure),
    E(nvnDeviceGetCommandHandleMemorySize),
    E(nvnDeviceGetUniformBufferHandle),
    E(nvnDeviceMessageBufferBeginMessages),
    E(nvnDeviceMessageBufferEndMessages),
    E(nvnDeviceMessageBufferGetNextMessage),
    E(nvnDeviceMessageBufferReset),
    E(nvnDeviceMessageBufferSetDefaults),
    E(nvnDeviceMessageBufferSetDevice),
    E(nvnDeviceMessageBufferSetStorage),
    E(nvnDeviceRegisterFastClearColoriIndex),
    E(nvnDeviceRegisterFastClearColorIndex),
    E(nvnDeviceRegisterFastClearColoruiIndex),
    E(nvnDeviceRegisterFastClearDepthIndex),
    E(nvnDeviceRegisterFastClearStencilIndex),
    E(nvnDeviceRelocateAccelerationStructure),
    E(nvnDirtyTileMapParametersGetConstantColorTable),
    E(nvnDirtyTileMapParametersGetDepthStencilMask),
    E(nvnDirtyTileMapParametersGetExpandFootprint),
    E(nvnDirtyTileMapParametersGetInputs),
    E(nvnDirtyTileMapParametersGetOutputs),
    E(nvnDirtyTileMapParametersGetTexture),
    E(nvnDirtyTileMapParametersSetConstantColorTable),
    E(nvnDirtyTileMapParametersSetDefaults),
    E(nvnDirtyTileMapParametersSetDepthStencilMask),
    E(nvnDirtyTileMapParametersSetExpandFootprint),
    E(nvnDirtyTileMapParametersSetInputs),
    E(nvnDirtyTileMapParametersSetOutputs),
    E(nvnDirtyTileMapParametersSetTexture),
    E(nvnDlssNetworkBuilderGetDevice),
    E(nvnDlssNetworkBuilderGetFlags),
    E(nvnDlssNetworkBuilderGetMaxEvaluationEntries),
    E(nvnDlssNetworkBuilderGetMemory),
    E(nvnDlssNetworkBuilderGetMemorySize),
    E(nvnDlssNetworkBuilderGetMethod),
    E(nvnDlssNetworkBuilderGetOptimalSettings),
    E(nvnDlssNetworkBuilderGetOutputResolution),
    E(nvnDlssNetworkBuilderGetPreset),
    E(nvnDlssNetworkBuilderGetStorageSize),
    E(nvnDlssNetworkBuilderGetTextureIDs),
    E(nvnDlssNetworkBuilderGetTexturePool),
    E(nvnDlssNetworkBuilderSetDefaults),
    E(nvnDlssNetworkBuilderSetDevice),
    E(nvnDlssNetworkBuilderSetFlags),
    E(nvnDlssNetworkBuilderSetMaxEvaluationEntries),
    E(nvnDlssNetworkBuilderSetMethod),
    E(nvnDlssNetworkBuilderSetOutputResolution),
    E(nvnDlssNetworkBuilderSetPreset),
    E(nvnDlssNetworkBuilderSetStorage),
    E(nvnDlssNetworkBuilderSetTextureIDs),
    E(nvnDlssNetworkFinalize),
    E(nvnDlssNetworkInitialize),
    E(nvnDlssNetworkResize),
    E(nvnDlssParametersGetBiasCurrentColorSubrectangleBase),
    E(nvnDlssParametersGetDepthSubrectangleBase),
    E(nvnDlssParametersGetEvaluationIndex),
    E(nvnDlssParametersGetHistoryReset),
    E(nvnDlssParametersGetInputColorSubrectangleBase),
    E(nvnDlssParametersGetInputSubrectangleSize),
    E(nvnDlssParametersGetJitterOffset),
    E(nvnDlssParametersGetMotionVectorScale),
    E(nvnDlssParametersGetMotionVectorSubrectangleBase),
    E(nvnDlssParametersGetOutputSubrectangleBase),
    E(nvnDlssParametersGetPreExposure),
    E(nvnDlssParametersSetBiasCurrentColorMask),
    E(nvnDlssParametersSetBiasCurrentColorSubrectangleBase),
    E(nvnDlssParametersSetDefaults),
    E(nvnDlssParametersSetDepth),
    E(nvnDlssParametersSetDepthSubrectangleBase),
    E(nvnDlssParametersSetEvaluationIndex),
    E(nvnDlssParametersSetExposureTexture),
    E(nvnDlssParametersSetHistoryReset),
    E(nvnDlssParametersSetInputColor),
    E(nvnDlssParametersSetInputColorSubrectangleBase),
    E(nvnDlssParametersSetInputSubrectangleSize),
    E(nvnDlssParametersSetJitterOffset),
    E(nvnDlssParametersSetMotionVectors),
    E(nvnDlssParametersSetMotionVectorScale),
    E(nvnDlssParametersSetMotionVectorSubrectangleBase),
    E(nvnDlssParametersSetOutputColor),
    E(nvnDlssParametersSetOutputSubrectangleBase),
    E(nvnDlssParametersSetOverlayDebugLayer),
    E(nvnDlssParametersSetOverlayFullScreen),
    E(nvnDlssParametersSetOverlayJitterDebug),
    E(nvnDlssParametersSetOverlayShowNans),
    E(nvnDlssParametersSetPreExposure),
    E(nvnEventBuilderGetStorage),
    E(nvnMultisampleStateGetSampleLocations),
    E(nvnProgramBuilderGetDebugDataHashes),
    E(nvnProgramBuilderGetMaxCallableRecursionDepth),
    E(nvnProgramBuilderGetMaxTraceRecursionDepth),
    E(nvnProgramBuilderGetProgramRayTracingFlags),
    E(nvnProgramBuilderGetRayTracingModuleCount),
    E(nvnProgramBuilderGetRayTracingModuleData),
    E(nvnProgramBuilderGetSubroutineLinkage),
    E(nvnProgramBuilderGetSubroutineLinkageCount),
    E(nvnProgramBuilderSetMaxCallableRecursionDepth),
    E(nvnProgramBuilderSetMaxTraceRecursionDepth),
    E(nvnProgramBuilderSetProgramRayTracingFlags),
    E(nvnProgramBuilderSetRayTracingModules),
    E(nvnProgramBuilderSetSubroutineLinkage),
    E(nvnProgramGetDeviceComputeMemorySize),
    E(nvnProgramGetShaderGroupHandle),
    E(nvnProgramGetSubtileSize),
    E(nvnQueueGetTotalRayTracingMemoryUsed),
    E(nvnSyncCreateGLSync),
    E(nvnSyncInitializeFromFencedGLSync),
    E(nvnWindowBuilderGetHdrContentMetadata),
    E(nvnWindowBuilderGetHdrDisplayMetadata),
    E(nvnWindowBuilderSetHdrContentMetadata),
    E(nvnWindowBuilderSetHdrDisplayMetadata),
    E(nvnWindowGetHdrContentMetadata),
    E(nvnWindowGetHdrDisplayMetadata),
    E(nvnWindowSetHdrContentMetadata),
    E(nvnWindowSetHdrDisplayMetadata),
};

/* --- movie frames (movie.c) ----------------------------------------------------- */

static const uint32_t k_bad = MAKERESULT(Module_Libnx, LibnxError_BadInput);

bool o2n_nvn_movie_texture(const void *p, int *w, int *h, uint32_t *format)
{
    const NvnTex *t = p;
    if (!t || t->magic != NVN_TEX_MAGIC || !t->slot) {
        return false;
    }
    *w = t->width;
    *h = t->height;
    *format = t->format;
    return true;
}

uint32_t o2n_nvn_movie_write(const void *p, const void *rgba, int w, int h)
{
    const NvnTex *t = p;
    if (!t || t->magic != NVN_TEX_MAGIC || !rgba || w <= 0 || h <= 0 || w > t->width ||
        h > t->height) {
        return k_bad;
    }
    NvnCopyRegion r = {0, 0, 0, w, h, 1};
    size_t row, bytes;
    uint8_t *dst = texel_base(t, &r, &row, &bytes);
    if (dst) {
        nvn_pool_mixed(pool_host(t->pool));
        const uint8_t *s = rgba;
        for (int y = 0; y < h; y++) {
            o2n_memcpy(dst + (size_t)y * row, s + (size_t)y * (size_t)w * 4, (size_t)w * 4);
        }
        return 0;
    }
    NvnCall c = {.op = NC_TEXELS, .a = {0, t->slot, 0}, .p = {NULL, &r, rgba}};
    return rpc(&c);
}

uint32_t o2n_nvn_movie_signal(void *p)
{
    uint32_t slot = sync_slot(p);
    if (!slot) {
        return k_bad;
    }
    NvnCall c = {.op = NC_SYNC_SIGNAL, .a = {slot}};
    return rpc(&c);
}

void *o2n_nvn_lookup(const char *name)
{
    for (unsigned i = 0; i < sizeof(g_entries) / sizeof(g_entries[0]); i++) {
        if (o2n_strcmp(g_entries[i].name, name) == 0) {
            return g_entries[i].fn;
        }
    }
    return o2n_nvn_state_lookup(name);
}

unsigned o2n_nvn_implemented(void)
{
    return (unsigned)(sizeof(g_entries) / sizeof(g_entries[0]) + o2n_nvn_state_count);
}
#endif /* !O2N_NVN_HOST_TEST */
