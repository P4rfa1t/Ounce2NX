#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define O2N_AVC_PACKET_MAX (4u << 20)

#ifdef __SWITCH__
/* Worker-side GPU arena allocation with bounded OOM reclaim. */
void *o2n_avc_arena_alloc(size_t n);
#endif

/* One complete access unit per send. All calls run on the movie worker. */
typedef struct O2nAvc O2nAvc;
typedef struct {
    int w, h;
    bool bt709, full;
    int64_t pts;
} O2nAvcPicture;

O2nAvc *o2n_avc_open(const uint8_t *config, size_t len);
void o2n_avc_close(O2nAvc **avc);
void o2n_avc_flush(O2nAvc *avc);
int o2n_avc_send(O2nAvc *avc, const uint8_t *data, size_t len, int64_t pts);
/* 1 picture, 0 buffered or drained, negative on failure. */
int o2n_avc_receive(O2nAvc *avc, O2nAvcPicture *pic);
void o2n_avc_copy(O2nAvc *avc, uint8_t *dst);
