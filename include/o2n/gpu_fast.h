#pragma once

#include "o2n/config.h"
#include "o2n/nvn_abi.h"
#include "o2n/nvn_vmap.h"

#define O2N_GPU_SHADER_SKIP_SLOTS (2u * O2N_SHADER_SKIP_MAX)

/* Zero marks a free slot. Boot inserts at most O2N_SHADER_SKIP_MAX keys. */
static inline uint32_t o2n_gpu_shader_skip_slot(const uint64_t *table, uint64_t key)
{
    const uint32_t mask = O2N_GPU_SHADER_SKIP_SLOTS - 1u;
    uint32_t slot = (uint32_t)(key ^ (key >> 32)) & mask;
    while (table[slot] && table[slot] != key) {
        slot = (slot + 1u) & mask;
    }
    return slot;
}

static inline bool o2n_gpu_shader_skip(const uint64_t *table, uint64_t vs, uint64_t ps)
{
    return (vs && table[o2n_gpu_shader_skip_slot(table, vs)]) ||
           (ps && table[o2n_gpu_shader_skip_slot(table, ps)]);
}

/* The swapchain is RGBA8_UNORM. The sRGB window view is explicitly
   reinterpreted as UNORM for scanout. Neither path may decode its bytes. */
static inline bool o2n_gpu_window_copy(uint32_t format, uint32_t target, uint32_t levels,
                                       uint32_t layers, uint32_t samples, bool special)
{
    return (format == NVN_FORMAT_RGBA8 || format == NVN_FORMAT_RGBA8_SRGB) &&
           target == NVN_TARGET_2D && levels == 1 && layers == 1 && samples == 1 && !special;
}

/* A GPU-only block still needs the exact big-page kind and a free slot.
   A retired block occupies both its slot and its charge until completion. */
static inline uint32_t o2n_gpu_own_charge(uint64_t size, uint32_t alignment, uint32_t budget,
                                          uint32_t count, uint32_t capacity)
{
    if (!size || size > budget || budget > (128u << 20) || alignment != O2N_VMAP_PAGE ||
        count >= capacity) {
        return 0;
    }
    uint64_t charge = (size + O2N_VMAP_PAGE - 1) & ~(O2N_VMAP_PAGE - 1);
    return charge <= budget ? (uint32_t)charge : 0;
}

static inline bool o2n_gpu_own_size(int32_t width, int32_t height)
{
    return width > 0 && height > 0 && (uint64_t)width * height >= 256u * 256u;
}

/* A partial pool allocation cannot use an exclusive whole-pool block. A
   range mapping can only qualify if it is independently returnable. */
static inline bool o2n_gpu_own_early(uint64_t offset, uint64_t bytes, uint64_t pool,
                                     bool whole_block, bool returnable)
{
    return (offset || bytes != pool) && (whole_block || !returnable);
}

static inline bool o2n_gpu_quad_draw(bool strip, uint32_t first, uint32_t base_instance,
                                     uint32_t count, uint32_t instances)
{
    return strip && !first && !base_instance && count == 4 && instances == 1;
}

/* The strip certificate alone says nothing about coverage by vertices 0..2.
   An unseen_cover_ps entry certifies the triangle for that exact pair. */
static inline bool o2n_gpu_triangle_cover(const O2nShaderReplay *r, uint64_t ps, uint64_t vs)
{
    if (!ps || !vs || r->unseen_cover_ps_n > O2N_SHADER_REPLAY_MAX) {
        return false;
    }
    for (uint32_t i = 0; i < r->unseen_cover_ps_n; i++) {
        if (r->unseen_cover_ps[i].ps == ps && r->unseen_cover_ps[i].vs == vs) {
            return true;
        }
    }
    return false;
}

static inline bool o2n_gpu_full_scissor(uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                                        uint32_t width, uint32_t height)
{
    return width && height && !x && !y && w >= width && h >= height;
}

/* Handheld scanout can crop a larger docked image at (0,0). Only distinct
   images can use a region copy across layouts with different dimensions. */
static inline bool o2n_gpu_window_extent(uint32_t width, uint32_t height, uint32_t backing_w,
                                         uint32_t backing_h, bool same_storage)
{
    return width && height && width <= backing_w && height <= backing_h &&
           (!same_storage || (width == backing_w && height == backing_h));
}

static inline bool o2n_gpu_present_direct(uint32_t width, uint32_t height, uint32_t out_width,
                                          uint32_t out_height, bool full, bool compatible,
                                          bool post)
{
    return width && height && width == out_width && height == out_height && full &&
           compatible && !post;
}

static inline bool o2n_gpu_quad_clear(const O2nShaderReplay *r, uint64_t ps, uint64_t vs,
                                      bool viewport, bool scissor, bool opaque, bool depth_free,
                                      bool no_stores)
{
    if (!r->gpu_quad_clear || !viewport || !scissor || !opaque || !depth_free || !no_stores ||
        !ps || !vs || r->quad_clear_n > O2N_SHADER_REPLAY_MAX) {
        return false;
    }
    for (uint32_t i = 0; i < r->quad_clear_n; i++) {
        if (r->quad_clear_zero[i].ps == ps && r->quad_clear_zero[i].vs == vs) {
            return true;
        }
    }
    return false;
}
