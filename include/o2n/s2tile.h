/* Switch 2 tiled texture data, as the CPU handles it.
 *
 * Every 128 bytes of a Switch 2 block-linear image hold the same four
 * 32-byte chunks as on the Switch 1, the two in the middle (+32 and +64) in
 * the other order. Exchanging them converts the data, either way.
 *
 * The storage is memory-pool memory, often uncached for the CPU: every
 * access goes to the bus by itself then, so all of it is read and written
 * 16 bytes at a time, the most one access carries.
 *
 * Portable: it builds on the PC as is.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

/* 16 bytes of a texture's storage. */
typedef uint64_t O2nTile16 __attribute__((vector_size(16), aligned(8), may_alias));

/* Exchanges the chunks at +32 and +64 of every whole 128 bytes of n;
   whether any pair differed. p: aligned to 8 or more. */
static inline bool o2n_s2tile_exchange(uint8_t *p, uint64_t n)
{
    O2nTile16 diff = {0, 0};
    for (uint64_t i = 0; i + 128 <= n; i += 128) {
        O2nTile16 *u = (O2nTile16 *)(p + i + 32);
        O2nTile16 a0 = u[0], a1 = u[1], b0 = u[2], b1 = u[3];
        u[0] = b0;
        u[1] = b1;
        u[2] = a0;
        u[3] = a1;
        diff |= (a0 ^ b0) | (a1 ^ b1);
    }
    return (diff[0] | diff[1]) != 0;
}

/* Whether the chunks at +32 and +64 of these 128 bytes are equal. */
static inline bool o2n_s2tile_equal(const uint8_t *p)
{
    const volatile O2nTile16 *u = (const volatile O2nTile16 *)(p + 32);
    O2nTile16 a0 = u[0], a1 = u[1], b0 = u[2], b1 = u[3];
    O2nTile16 diff = (a0 ^ b0) | (a1 ^ b1);
    return !(diff[0] | diff[1]);
}

/* A signature of n bytes of storage (whole 8-byte words); 0 only when all
   of them are zero (or practically never otherwise). */
static inline uint64_t o2n_s2tile_sig(const uint8_t *p, uint64_t n)
{
    uint64_t h = 0, any = 0, i = 0;
    for (; i + 16 <= n; i += 16) {
        uint64_t w[2];
        __builtin_memcpy(w, p + i, 16);
        any |= w[0] | w[1];
        h = ((h << 7 | h >> 57) ^ w[0]) * 0x9E3779B97F4A7C15ull;
        h = ((h << 7 | h >> 57) ^ w[1]) * 0x9E3779B97F4A7C15ull;
    }
    if (i + 8 <= n) {
        uint64_t w;
        __builtin_memcpy(&w, p + i, 8);
        any |= w;
        h = ((h << 7 | h >> 57) ^ w) * 0x9E3779B97F4A7C15ull;
    }
    return any ? (h ? h : 1) : 0;
}
