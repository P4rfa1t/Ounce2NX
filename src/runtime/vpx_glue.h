#pragma once

/*
 * What the runtime's two libvpx users share (movie_vpx.c defines it): the
 * movie::Decoder worker (movie_vpx.c) and the nn::codec decoder's worker
 * (vdec_vpx.c). libvpx's own threads come from the worker interface defined
 * in movie_vpx.c; VP9 reference frames come from a frame buffer set each,
 * whose blocks use separately mapped video memory. libnx threads only.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "vpx/vpx_decoder.h"
#include "o2n/spin.h"

#define O2N_VPX_THREADS 3
#define O2N_VPX_FB_MAX 24

typedef struct {
    uint8_t *p;
    size_t size;
    bool used;
} O2nVpxFb;

typedef struct {
    O2nSpin lk;
    O2nVpxFb fb[O2N_VPX_FB_MAX];
    size_t bytes;
    const char *who; /* for the log: "movie" or "vdec" */
    uint32_t k;      /* the decoder's number */
} O2nVpxFbSet;

/* Worker-only buffers fall back to newlib when video mappings are unavailable. */
void *o2n_vpx_alloc_buffer(size_t n);
void o2n_vpx_free(void *p);

/* libvpx's frame buffer callbacks; priv is the O2nVpxFbSet. */
int o2n_vpx_get_fb(void *priv, size_t min, vpx_codec_frame_buffer_t *fb);
int o2n_vpx_release_fb(void *priv, vpx_codec_frame_buffer_t *fb);
/* After the codec is destroyed: no buffer is in use (kept for the next). */
void o2n_vpx_fb_unuse(O2nVpxFbSet *s);
void o2n_vpx_fb_free_all(O2nVpxFbSet *s);
uint32_t o2n_vpx_fb_count(const O2nVpxFbSet *s);
