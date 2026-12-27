// Reads BC7 (BPTC, unsigned) and BC3 texture blocks: 16 bytes hold 4 x 4
// texels. Each function gives 16 RGBA texels, row by row.
#pragma once
#include <cstdint>
#include <cstring>

namespace bcn {

struct Mode {
    uint8_t subsets, partition, rotation, selector, colour, alpha, own_p, shared_p, index, index2;
};

constexpr Mode MODES[8] = {
    {3, 4, 0, 0, 4, 0, 1, 0, 3, 0}, {2, 6, 0, 0, 6, 0, 0, 1, 3, 0}, {3, 6, 0, 0, 5, 0, 0, 0, 2, 0},
    {2, 6, 0, 0, 7, 0, 1, 0, 2, 0}, {1, 0, 2, 1, 5, 6, 0, 0, 2, 3}, {1, 0, 2, 0, 7, 8, 0, 0, 2, 2},
    {1, 0, 0, 0, 7, 7, 1, 0, 4, 0}, {2, 6, 0, 0, 5, 5, 1, 0, 2, 0},
};

// The subset of each texel, the first texel in the lowest bits: 1 bit a texel
// for two subsets, 2 bits for three.
constexpr uint16_t TWO[64] = {
    0xcccc, 0x8888, 0xeeee, 0xecc8, 0xc880, 0xfeec, 0xfec8, 0xec80, 0xc800, 0xffec, 0xfe80,
    0xe800, 0xffe8, 0xff00, 0xfff0, 0xf000, 0xf710, 0x008e, 0x7100, 0x08ce, 0x008c, 0x7310,
    0x3100, 0x8cce, 0x088c, 0x3110, 0x6666, 0x366c, 0x17e8, 0x0ff0, 0x718e, 0x399c, 0xaaaa,
    0xf0f0, 0x5a5a, 0x33cc, 0x3c3c, 0x55aa, 0x9696, 0xa55a, 0x73ce, 0x13c8, 0x324c, 0x3bdc,
    0x6996, 0xc33c, 0x9966, 0x0660, 0x0272, 0x04e4, 0x4e40, 0x2720, 0xc936, 0x936c, 0x39c6,
    0x639c, 0x9336, 0x9cc6, 0x817e, 0xe718, 0xccf0, 0x0fcc, 0x7744, 0xee22,
};
constexpr uint32_t THREE[64] = {
    0xaa685050, 0x6a5a5040, 0x5a5a4200, 0x5450a0a8, 0xa5a50000, 0xa0a05050, 0x5555a0a0, 0x5a5a5050,
    0xaa550000, 0xaa555500, 0xaaaa5500, 0x90909090, 0x94949494, 0xa4a4a4a4, 0xa9a59450, 0x2a0a4250,
    0xa5945040, 0x0a425054, 0xa5a5a500, 0x55a0a0a0, 0xa8a85454, 0x6a6a4040, 0xa4a45000, 0x1a1a0500,
    0x0050a4a4, 0xaaa59090, 0x14696914, 0x69691400, 0xa08585a0, 0xaa821414, 0x50a4a450, 0x6a5a0200,
    0xa9a58000, 0x5090a0a8, 0xa8a09050, 0x24242424, 0x00aa5500, 0x24924924, 0x24499224, 0x50a50a50,
    0x500aa550, 0xaaaa4444, 0x66660000, 0xa5a0a5a0, 0x50a050a0, 0x69286928, 0x44aaaa44, 0x66666600,
    0xaa444444, 0x54a854a8, 0x95809580, 0x96969600, 0xa85454a8, 0x80959580, 0xaa141414, 0x96960000,
    0xaaaa1414, 0xa05050a0, 0xa0a5a5a0, 0x96000000, 0x40804080, 0xa9a8a9a8, 0xaaaaaa44, 0x2a4a5254,
};

// The texel whose index has one bit less: the first of each further subset.
constexpr uint8_t FIRST2[64] = {
    15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 2,  8,  2,  2,  8,
    8,  15, 2,  8,  2,  2,  8,  8,  2,  2,  15, 15, 6,  8,  2,  8,  15, 15, 2,  8,  2,  2,
    2,  15, 15, 6,  6,  2,  6,  8,  15, 15, 2,  2,  15, 15, 15, 15, 15, 2,  2,  15,
};
constexpr uint8_t FIRST3A[64] = {
    3,  3,  15, 15, 8,  3,  15, 15, 8,  8,  6,  6,  6,  5,  3,  3,  3,  3,  8,  15, 3,  3,
    6,  10, 5,  8,  8,  6,  8,  5,  15, 15, 8,  15, 3,  5,  6,  10, 8,  15, 15, 3,  15, 5,
    15, 15, 15, 15, 3,  15, 5,  5,  5,  8,  5,  10, 5,  10, 8,  13, 15, 12, 3,  3,
};
constexpr uint8_t FIRST3B[64] = {
    15, 8,  8,  3,  15, 15, 3,  8,  15, 15, 15, 15, 15, 15, 15, 8,  15, 8,  15, 3,  15, 8,
    15, 8,  3,  15, 6,  10, 15, 15, 10, 8,  15, 3,  15, 10, 10, 8,  9,  10, 6,  15, 8,  15,
    3,  6,  6,  8,  15, 3,  15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 3,  15, 15, 8,
};

constexpr uint8_t WEIGHTS[5][16] = {
    {}, {}, {0, 21, 43, 64}, {0, 9, 18, 27, 37, 46, 55, 64},
    {0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64},
};

struct Bits {
    uint64_t lo, hi;
    unsigned take(unsigned n)
    {
        if (!n) {
            return 0;
        }
        const unsigned v = unsigned(lo & ((1u << n) - 1));
        lo = lo >> n | hi << (64 - n);
        hi >>= n;
        return v;
    }
};

inline void bc7(const uint8_t *src, uint8_t *out)
{
    Bits b;
    std::memcpy(&b.lo, src, 8);
    std::memcpy(&b.hi, src + 8, 8);
    unsigned m = 0;
    while (m < 8 && !b.take(1)) {
        m++;
    }
    if (m == 8) {
        std::memset(out, 0, 64);
        return;
    }
    const Mode &t = MODES[m];
    const unsigned part = b.take(t.partition), rot = b.take(t.rotation), sel = b.take(t.selector);
    const unsigned ends = t.subsets * 2u;
    unsigned e[6][4];
    for (unsigned c = 0; c < 4; c++) {
        for (unsigned i = 0; i < ends; i++) {
            e[i][c] = c < 3 ? b.take(t.colour) : t.alpha ? b.take(t.alpha) : 255;
        }
    }
    unsigned p[6] = {};
    if (t.own_p) {
        for (unsigned i = 0; i < ends; i++) {
            p[i] = b.take(1);
        }
    } else if (t.shared_p) {
        for (unsigned i = 0; i < ends; i += 2) {
            p[i] = p[i + 1] = b.take(1);
        }
    }
    const unsigned low = t.own_p | t.shared_p;
    for (unsigned i = 0; i < ends; i++) {
        for (unsigned c = 0; c < 4; c++) {
            unsigned n = c < 3 ? t.colour : t.alpha;
            if (!n) {
                continue;
            }
            unsigned v = e[i][c];
            if (low) {
                v = v << 1 | p[i];
                n++;
            }
            v <<= 8 - n;
            e[i][c] = v | v >> n;
        }
    }
    unsigned set[16], idx[2][16];
    for (unsigned i = 0; i < 16; i++) {
        set[i] = t.subsets == 2 ? TWO[part] >> i & 1 : t.subsets == 3 ? THREE[part] >> 2 * i & 3 : 0;
    }
    for (unsigned k = 0; k < (t.index2 ? 2u : 1u); k++) {
        for (unsigned i = 0; i < 16; i++) {
            const bool first = i == 0 || (t.subsets == 2 && i == FIRST2[part]) ||
                               (t.subsets == 3 && (i == FIRST3A[part] || i == FIRST3B[part]));
            idx[k][i] = b.take((k ? t.index2 : t.index) - (first ? 1u : 0u));
        }
    }
    for (unsigned i = 0; i < 16; i++) {
        const unsigned *a = e[set[i] * 2], *z = e[set[i] * 2 + 1];
        unsigned cw = WEIGHTS[t.index][idx[0][i]], aw = cw;
        if (t.index2) {
            aw = WEIGHTS[t.index2][idx[1][i]];
            if (sel) {
                const unsigned x = cw;
                cw = aw;
                aw = x;
            }
        }
        uint8_t px[4];
        for (unsigned c = 0; c < 4; c++) {
            const unsigned w = c < 3 ? cw : aw;
            px[c] = uint8_t(((64 - w) * a[c] + w * z[c] + 32) >> 6);
        }
        if (rot) {
            const uint8_t x = px[3];
            px[3] = px[rot - 1];
            px[rot - 1] = x;
        }
        std::memcpy(out + 4 * i, px, 4);
    }
}

inline void bc3(const uint8_t *src, uint8_t *out)
{
    unsigned a[8] = {src[0], src[1]};
    for (unsigned i = 1; i < 7; i++) {
        a[i + 1] = a[0] > a[1] ? ((7 - i) * a[0] + i * a[1]) / 7
                   : i < 5     ? ((5 - i) * a[0] + i * a[1]) / 5
                   : i == 5    ? 0
                               : 255;
    }
    unsigned c[4][3];
    for (unsigned i = 0; i < 2; i++) {
        const unsigned v = src[8 + 2 * i] | unsigned(src[9 + 2 * i]) << 8;
        const unsigned r = v >> 11, g = v >> 5 & 63, b = v & 31;
        c[i][0] = r << 3 | r >> 2;
        c[i][1] = g << 2 | g >> 4;
        c[i][2] = b << 3 | b >> 2;
    }
    for (unsigned k = 0; k < 3; k++) {
        c[2][k] = (2 * c[0][k] + c[1][k]) / 3;
        c[3][k] = (c[0][k] + 2 * c[1][k]) / 3;
    }
    uint64_t alpha = 0;
    std::memcpy(&alpha, src + 2, 6);
    uint32_t colour;
    std::memcpy(&colour, src + 12, 4);
    for (unsigned i = 0; i < 16; i++) {
        for (unsigned k = 0; k < 3; k++) {
            out[4 * i + k] = uint8_t(c[colour >> 2 * i & 3][k]);
        }
        out[4 * i + 3] = uint8_t(a[alpha >> 3 * i & 7]);
    }
}

} // namespace bcn
