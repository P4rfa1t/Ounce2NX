#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <lz4.h>
#include "o2n/codec.h"

/* The prefetch worker owns the encoder state. Keep the original allocation
   on failure or poor compression. The graphics service decodes after unlock. */
static inline uint8_t *o2n_shader_pack_ram(void *state, uint8_t *raw, uint32_t *size)
{
    if (!state || *size < 256 || *size > (4u << 20)) {
        return raw;
    }
    uint32_t cap = *size - *size / 4;
    uint8_t *buf = malloc(cap);
    if (!buf) {
        return raw;
    }
    int n = LZ4_compress_fast_extState(state, (const char *)raw, (char *)buf, *size, cap, 1);
    if (!n) {
        free(buf);
        return raw;
    }
    free(raw);
    *size = (uint32_t)n;
    uint8_t *smaller = realloc(buf, *size);
    return smaller ? smaller : buf;
}

static inline uint8_t *o2n_shader_unpack_ram(uint8_t *buf, uint32_t stored, uint32_t size)
{
    if (!buf || stored == size) {
        return buf;
    }
    uint8_t *out = malloc(size);
    if (out && o2n_lz4_decompress(buf, stored, out, size) != (long)size) {
        free(out);
        out = NULL;
    }
    free(buf);
    return out; /* NULL falls back to the original pack read */
}

static inline uint32_t o2n_shader_block_size(bool compact, unsigned blocks, uint32_t normal)
{
    return compact && !blocks ? 512u << 10 : normal;
}
