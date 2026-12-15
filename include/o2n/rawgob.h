/* rawgob.h: Switch 2 tiled data the CPU writes into a texture and never
 * flushes, put in the X1's order a GOB (512 bytes) at a time.
 *
 * Every 128 bytes the two consoles' GOBs hold the 32-byte chunks at +32 and
 * +64 in each other's place. The exchange undoes itself, so each GOB must be
 * exchanged exactly once for each time the game writes it, also when the game
 * fills a texture in parts, or writes over some of it later. So a hash of
 * each GOB is kept as the runtime left it: a GOB whose bytes still give that
 * hash is done, any other was written since and is exchanged. A GOB of zeros
 * has hash 0, the same as one never looked at: the exchange changes nothing
 * there. The hashes have 32 bits: with 16, the test's model met two GOBs with
 * the same one.
 *
 * No allocation and no locks here: the caller keeps the hashes and serializes.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define O2N_RAWGOB 512u
#define O2N_RAWGOB_RUN 64u /* hashes are handed out in runs of this many */

static inline uint32_t o2n_rawgob_hash(const uint8_t *p, uint32_t n)
{
    uint64_t h = 0, any = 0;
    for (uint32_t i = 0; i < n; i += 8) {
        uint64_t w = *(const volatile uint64_t *)(p + i);
        any |= w;
        h = (h << 9 | h >> 55) ^ w;
        h *= 0x9E3779B97F4A7C15ull;
    }
    uint32_t r = (uint32_t)(h >> 32);
    return any ? (r ? r : 1) : 0;
}

/* Exchanges the chunks of n bytes (a multiple of 128). */
static inline void o2n_rawgob_swap(uint8_t *p, uint32_t n)
{
    for (uint32_t i = 0; i < n; i += 128) {
        uint64_t *a = (uint64_t *)(p + i + 32), *b = (uint64_t *)(p + i + 64);
        for (int k = 0; k < 4; k++) {
            uint64_t x = a[k], y = b[k];
            a[k] = y;
            b[k] = x;
        }
    }
}

/* Remember the post-swap hash. The first scan may overlap a range
   already converted by a CPU flush, in 128-byte units. */
static inline bool o2n_rawgob_convert(uint8_t *p, uint32_t len, uint32_t *last,
                                      uint32_t lo, uint32_t hi,
                                      void (*swap)(uint8_t *, uint32_t))
{
    uint32_t hash = o2n_rawgob_hash(p, len);
    if (hash == *last) {
        return false;
    }
    if (!hash || (!lo && hi == len)) {
        *last = hash;
        return false;
    }
    if (lo) {
        swap(p, lo);
    }
    if (hi < len) {
        swap(p + hi, len - hi);
    }
    *last = o2n_rawgob_hash(p, len);
    return true;
}

/* How far the texels at the two sides of a chunk's right edge lie apart, in
   a GOB of 4-byte texels: the texel at +12 is followed on its row by the one
   at +32 in the X1's order, which in the Switch 2's lies at +64. Sums of the
   bytes' distances as the GOB is (*now) and as it would be exchanged
   (*then): the right order is the smoother one in most pictures. */
static inline void o2n_rawgob_edge(const uint8_t *p, uint32_t n, uint64_t *now, uint64_t *then)
{
    for (uint32_t i = 0; i + 128 <= n; i += 128) {
        for (uint32_t k = 0; k < 4; k++) {
            int c = p[i + 12 + k], a = p[i + 32 + k], b = p[i + 64 + k];
            *now += (uint64_t)(a > c ? a - c : c - a);
            *then += (uint64_t)(b > c ? b - c : c - b);
        }
    }
}

/* A run of hashes for n GOBs in used[words] (a bit a run): the first hash's
   index, or -1 with no room. Free with the same n. */
static inline int32_t o2n_rawgob_take(uint64_t *used, uint32_t words, uint32_t n)
{
    uint32_t want = (n + O2N_RAWGOB_RUN - 1) / O2N_RAWGOB_RUN, have = 0;
    for (uint32_t i = 0; want && i < words * 64u; i++) {
        have = used[i >> 6] >> (i & 63) & 1 ? 0 : have + 1;
        if (have == want) {
            uint32_t first = i + 1 - want;
            for (uint32_t k = first; k <= i; k++) {
                used[k >> 6] |= 1ull << (k & 63);
            }
            return (int32_t)(first * O2N_RAWGOB_RUN);
        }
    }
    return -1;
}

static inline void o2n_rawgob_free(uint64_t *used, int32_t at, uint32_t n)
{
    uint32_t want = (n + O2N_RAWGOB_RUN - 1) / O2N_RAWGOB_RUN;
    for (uint32_t k = (uint32_t)at / O2N_RAWGOB_RUN, e = k + want; k < e; k++) {
        used[k >> 6] &= ~(1ull << (k & 63));
    }
}
