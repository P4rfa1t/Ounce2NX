#include "o2n/pacga.h"

/* QARMA5-64 with M = Q = M4,2 and S-box sigma2, from Avanzi,
 * The QARMA Block Cipher Family, sections 2 and 3 (eprint 2016/444).
 * Cell 0 is the most significant nibble. */
static const uint64_t k_shuffle = UINT64_C(0x0b6da1c75e38f492);
static const uint64_t k_unshuffle = UINT64_C(0x05fad827be41639c);
static const uint64_t k_tweak_shuffle = UINT64_C(0x65ef01237cd489ab);

/* Lookup in a register, with the output for input 0 in the low nibble. */
static const uint64_t k_sbox = UINT64_C(0xa12d5473e90cf86b);
static const uint64_t k_inverse_sbox = UINT64_C(0x37c40f6291ba8de5);

static uint64_t shuffle_cells(uint64_t state, uint64_t order)
{
    uint64_t result = 0;
    for (unsigned shift = 0; shift < 64; shift += 4) {
        unsigned source = (order >> shift) & 15;
        result |= ((state >> (60 - 4 * source)) & 15) << shift;
    }
    return result;
}

static uint64_t substitute_cells(uint64_t state, uint64_t box)
{
    uint64_t result = 0;
    for (unsigned shift = 0; shift < 64; shift += 4) {
        unsigned cell = (state >> shift) & 15;
        result |= ((box >> (4 * cell)) & 15) << shift;
    }
    return result;
}

/* The circulant row [0, R, R^2, R], with R a one-bit cell rotation.
 * Rotate each nibble in parallel and move rows in 16-bit units. M4,2
 * is its own inverse. */
static uint64_t mix_columns(uint64_t state)
{
    uint64_t r1 = ((state & UINT64_C(0x7777777777777777)) << 1) |
                  ((state & UINT64_C(0x8888888888888888)) >> 3);
    uint64_t r2 = ((state & UINT64_C(0x3333333333333333)) << 2) |
                  ((state & UINT64_C(0xcccccccccccccccc)) >> 2);
    return ((r1 >> 16) | (r1 << 48)) ^ ((r2 >> 32) | (r2 << 32)) ^
           ((r1 >> 48) | (r1 << 16));
}

static uint64_t next_tweak(uint64_t tweak)
{
    const uint64_t mask = UINT64_C(0xff0ff000f00f0f00); /* cells 0, 1, 3, 4, 8, 11, 13 */
    uint64_t shuffled = shuffle_cells(tweak, k_tweak_shuffle);
    uint64_t cells = shuffled & mask;
    /* (b3,b2,b1,b0) -> (b0 ^ b1,b3,b2,b1) in the selected cells. */
    uint64_t shifted = (cells & UINT64_C(0xeeeeeeeeeeeeeeee)) >> 1;
    uint64_t feedback = ((cells ^ (cells >> 1)) & UINT64_C(0x1111111111111111)) << 3;
    return (shuffled & ~mask) | shifted | feedback;
}

uint64_t o2n_pacga_compute(uint64_t value, uint64_t modifier, const O2nPacgaKey *key)
{
    enum { ROUNDS = 5 };
    static const uint64_t rc[ROUNDS] = {
        UINT64_C(0x0000000000000000), UINT64_C(0x13198a2e03707344),
        UINT64_C(0xa4093822299f31d0), UINT64_C(0x082efa98ec4e6c89),
        UINT64_C(0x452821e638d01377),
    };
    const uint64_t alpha = UINT64_C(0xc0ac29b7c97c50dd);
    uint64_t w0 = key->hi, k0 = key->lo;
    uint64_t w1 = ((w0 >> 1) | (w0 << 63)) ^ (w0 >> 63);

    uint64_t tweaks[ROUNDS + 1];
    tweaks[0] = modifier;
    uint64_t state = value ^ w0;
    for (unsigned round = 0; round < ROUNDS; round++) {
        state ^= k0 ^ tweaks[round] ^ rc[round];
        if (round != 0) { /* The first forward round is short. */
            state = mix_columns(shuffle_cells(state, k_shuffle));
        }
        state = substitute_cells(state, k_sbox);
        tweaks[round + 1] = next_tweak(tweaks[round]);
    }

    /* Full forward and reverse rounds bracket the pseudo-reflector. */
    state = substitute_cells(mix_columns(shuffle_cells(state ^ w1 ^ tweaks[ROUNDS], k_shuffle)),
                             k_sbox);
    state = shuffle_cells(mix_columns(shuffle_cells(state, k_shuffle)) ^ k0, k_unshuffle);
    state = mix_columns(substitute_cells(state, k_inverse_sbox));
    state = shuffle_cells(state, k_unshuffle) ^ w0 ^ tweaks[ROUNDS];

    for (int round = ROUNDS - 1; round >= 0; round--) {
        state = substitute_cells(state, k_inverse_sbox);
        if (round != 0) { /* The last reverse round is short. */
            state = shuffle_cells(mix_columns(state), k_unshuffle);
        }
        state ^= k0 ^ tweaks[round] ^ rc[round] ^ alpha;
    }
    return (state ^ w1) & UINT64_C(0xffffffff00000000);
}
