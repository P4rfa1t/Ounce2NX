#include "o2n/fastload.h"

static uint8_t xtime(uint8_t a)
{
    return (a << 1) ^ ((a >> 7) * 0x1b);
}

#ifdef __ARM_FEATURE_CRYPTO
#include <arm_neon.h>
#else
/* Portable reference path for host tests. */
static uint8_t mul(uint8_t a, uint8_t b)
{
    uint8_t p = 0;
    for (; b; b >>= 1, a = xtime(a)) {
        if (b & 1) {
            p ^= a;
        }
    }
    return p;
}

static uint8_t sub_byte(uint8_t x)
{
    uint8_t p = 1;
    for (unsigned n = 254; n; n >>= 1, x = mul(x, x)) {
        if (n & 1) {
            p = mul(p, x);
        }
    }
    uint8_t y = p ^ 0x63;
    for (int i = 0; i < 4; i++) {
        p = (p << 1) | (p >> 7);
        y ^= p;
    }
    return y;
}
#endif

static void expand(uint8_t k[240], const uint8_t *key)
{
    uint8_t rc = 1;
    for (int i = 0; i < 32; i++) {
        k[i] = key[i];
    }
    for (int i = 32; i < 240; i += 4) {
        uint8_t word[4];
        for (int j = 0; j < 4; j++) {
            word[j] = k[i - 4 + ((j + (i % 32 == 0)) & 3)];
        }
        if (i % 16 == 0) {
#ifdef __ARM_FEATURE_CRYPTO
            /* Identical columns make ShiftRows a no-op. */
            uint32_t w;
            __builtin_memcpy(&w, word, 4);
            uint8x16_t a = vaeseq_u8(vreinterpretq_u8_u32(vdupq_n_u32(w)), vdupq_n_u8(0));
            w = vgetq_lane_u32(vreinterpretq_u32_u8(a), 0);
            __builtin_memcpy(word, &w, 4);
#else
            for (int j = 0; j < 4; j++) {
                word[j] = sub_byte(word[j]);
            }
#endif
            if (i % 32 == 0) {
                word[0] ^= rc;
                rc = xtime(rc);
            }
        }
        for (int j = 0; j < 4; j++) {
            k[i + j] = k[i - 32 + j] ^ word[j];
        }
    }
}

bool o2n_aes256_decrypt(uint8_t *data, uint32_t size, const uint8_t *key, uint32_t key_size)
{
    if (!data || !key || (size & 15) || key_size != 32) {
        return false;
    }
    uint8_t k[240];
    expand(k, key);
#ifdef __ARM_FEATURE_CRYPTO
    uint8x16_t round[15];
    round[14] = vld1q_u8(k + 224);
    for (int r = 1; r < 14; r++) {
        round[r] = vaesimcq_u8(vld1q_u8(k + 16 * r));
    }
    round[0] = vld1q_u8(k);
    for (; size; size -= 16, data += 16) {
        uint8x16_t a = vld1q_u8(data);
        for (int r = 14; r > 1; r--) {
            a = vaesimcq_u8(vaesdq_u8(a, round[r]));
        }
        vst1q_u8(data, veorq_u8(vaesdq_u8(a, round[1]), round[0]));
    }
#else
    uint8_t inverse[256];
    for (int i = 0; i < 256; i++) {
        inverse[sub_byte(i)] = i;
    }
    for (; size; size -= 16, data += 16) {
        for (int r = 14; r >= 0; r--) {
            uint8_t t[16];
            for (int i = 0; i < 16; i++) {
                t[i] = data[i] ^ k[16 * r + i];
            }
            if (r && r < 14) {
                for (int i = 0; i < 16; i += 4) {
                    uint8_t *a = t + i, b[4];
                    for (int j = 0; j < 4; j++) {
                        b[j] = mul(a[j], 14) ^ mul(a[(j+1)&3], 11) ^
                               mul(a[(j+2)&3], 13) ^ mul(a[(j+3)&3], 9);
                    }
                    __builtin_memcpy(a, b, 4);
                }
            }
            for (int i = 0; i < 16; i++) {
                data[i] = r ? inverse[t[(i + 16 - 4 * (i & 3)) & 15]] : t[i];
            }
        }
    }
#endif
    return true;
}

/* Boot only. Check both key schedule and inverse rounds before hooking. */
bool o2n_aes256_selftest(void)
{
    const uint8_t zero[32] = {0};
    uint8_t block[16] = {0xdc, 0x95, 0xc0, 0x78, 0xa2, 0x40, 0x89, 0x89,
                         0xad, 0x48, 0xa2, 0x14, 0x92, 0x84, 0x20, 0x87};
#ifdef __ARM_FEATURE_CRYPTO
    uint8_t k[240];
    expand(k, zero);
    uint8x16_t a = vdupq_n_u8(0);
    for (int r = 0; r < 13; r++) {
        a = vaesmcq_u8(vaeseq_u8(a, vld1q_u8(k + r * 16)));
    }
    a = veorq_u8(vaeseq_u8(a, vld1q_u8(k + 208)), vld1q_u8(k + 224));
    if (vmaxvq_u8(veorq_u8(a, vld1q_u8(block)))) {
        return false;
    }
#endif
    return o2n_aes256_decrypt(block, 16, zero, 32) && !__builtin_memcmp(block, zero, 16);
}
