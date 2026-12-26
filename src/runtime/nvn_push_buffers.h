#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define O2N_PUSH_BUFFER_BLOCK 0x100u
#define O2N_PUSH_BUFFER_ROW 16u
#define O2N_PUSH_BUFFER_COMPUTE 1u
#define O2N_PUSH_BUFFER_GRAPHICS_LAST 5u
#define O2N_PUSH_BUFFER_FULL 0x80u

typedef uint64_t (*O2nPushBufferResolve)(void *ctx, uint64_t addr, uint64_t size);
typedef bool (*O2nPushBufferContains)(void *ctx, uint64_t addr, uint64_t size);

/* Replay-only tag outside graphics blocks 1..5. The compute producer can
   write an opaque 64-bit header separately, followed by a complete array. */
#define O2N_PUSH_BUFFER_AFTER_HEADER 0x60u
static inline uint8_t o2n_push_buffer_layout(bool compute, uint32_t offset, uint32_t size)
{
    uint32_t block = offset / O2N_PUSH_BUFFER_BLOCK;
    if (compute && offset == O2N_PUSH_BUFFER_BLOCK + 8 && size &&
        size <= O2N_PUSH_BUFFER_BLOCK - 8 && !(size % O2N_PUSH_BUFFER_ROW)) {
        return O2N_PUSH_BUFFER_AFTER_HEADER | (size / O2N_PUSH_BUFFER_ROW);
    }
    if (offset % O2N_PUSH_BUFFER_BLOCK || !block ||
        block > (compute ? O2N_PUSH_BUFFER_COMPUTE : O2N_PUSH_BUFFER_GRAPHICS_LAST) ||
        !size || size > O2N_PUSH_BUFFER_BLOCK ||
        size % O2N_PUSH_BUFFER_ROW) {
        return 0;
    }
    return (uint8_t)(block << 4 | (size == O2N_PUSH_BUFFER_BLOCK
                                     ? O2N_PUSH_BUFFER_FULL : size / O2N_PUSH_BUFFER_ROW));
}

static inline uint32_t o2n_push_buffer_start(uint8_t layout)
{
    if ((layout & 0xf0u) == O2N_PUSH_BUFFER_AFTER_HEADER) {
        return O2N_PUSH_BUFFER_BLOCK + 8;
    }
    return ((layout >> 4) & 7u) * O2N_PUSH_BUFFER_BLOCK;
}

static inline uint32_t o2n_push_buffer_length(uint8_t layout)
{
    return layout & O2N_PUSH_BUFFER_FULL ? O2N_PUSH_BUFFER_BLOCK
                                        : (layout & 15u) * O2N_PUSH_BUFFER_ROW;
}

static inline bool o2n_push_buffer_packet(const uint8_t *rows, uint32_t size,
                                          O2nPushBufferContains contains, void *ctx)
{
    if (!size || size > O2N_PUSH_BUFFER_BLOCK || size % O2N_PUSH_BUFFER_ROW) {
        return false;
    }
    for (uint32_t i = 0; i < size; i += O2N_PUSH_BUFFER_ROW) {
        uint64_t addr, extent;
        memcpy(&addr, rows + i, sizeof(addr));
        memcpy(&extent, rows + i + sizeof(addr), sizeof(extent));
        if (!addr && !extent) {
            continue;
        }
        if (!addr || !extent || extent - 1 > UINT64_MAX - addr ||
            !contains(ctx, addr, extent)) {
            return false;
        }
    }
    return true;
}

/* A shader pack can declare the start of a bank 24 block as buffer rows
   {u64 address, u64 extent}. Leave every other push word opaque. */
static inline bool o2n_push_buffers(uint8_t *push, uint32_t size, uint8_t layout,
                                   O2nPushBufferResolve resolve, void *ctx)
{
    uint32_t bytes = o2n_push_buffer_length(layout);
    uint32_t offset = o2n_push_buffer_start(layout);
    if (!bytes || ((layout & O2N_PUSH_BUFFER_FULL) && (layout & 15u)) ||
        offset > size || bytes > size - offset) {
        return false;
    }
    for (uint32_t i = 0; i < bytes; i += O2N_PUSH_BUFFER_ROW) {
        uint8_t *row = push + offset + i;
        uint64_t addr, extent;
        memcpy(&addr, row, sizeof(addr));
        memcpy(&extent, row + sizeof(addr), sizeof(extent));
        if (!addr) {
            if (extent) {
                return false; /* declared buffer with a missing base */
            }
            continue;
        }
        if (!extent) {
            extent = 1;
        }
        if (extent - 1 > UINT64_MAX - addr) {
            return false;
        }
        uint64_t gpu = resolve(ctx, addr, extent);
        if (!gpu) {
            return false;
        }
        memcpy(row, &gpu, sizeof(gpu));
    }
    return true;
}
