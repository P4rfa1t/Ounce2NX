// Writes BC7 (BPTC, unsigned) and BC3 texture blocks; bcn.h reads them back.
// BC7 in its modes 1, 5 and 6: opaque blocks with two kinds of texels, blocks
// whose alpha goes its own way, and everything else.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

#include "bcn.h"

namespace bcn {

struct BitsOut {
    uint8_t *to;
    uint32_t at = 0;
    void put(uint32_t v, uint32_t n)
    {
        for (uint32_t i = 0; i < n; i++, at++) {
            to[at >> 3] = uint8_t(to[at >> 3] | (v >> i & 1) << (at & 7));
        }
    }
};

// A line through some texels: two ends of up to four channels, and for each
// texel where on it the texel lies.
struct Line {
    int end[2][4] = {}; // as the block holds them, the shared low bit left out
    int low[2] = {};    // that bit of each end
    int index[16] = {};
    float error = 1e30f;
};

struct Shape7 {
    int from, to;    // the channels
    int bits;        // of an end, without the low bit
    int alpha_bits;  // the same for alpha
    int p;           // the low bit: 0 none, 1 one for each end, 2 one for both
    int index;       // bits of an index
};

inline int widen(int v, int bits)
{
    v <<= 8 - bits;
    return v | v >> bits;
}

inline void ends_of(const Shape7 &s, const Line &l, int out[2][4])
{
    for (int e = 0; e < 2; e++) {
        for (int c = s.from; c < s.to; c++) {
            const int n = c == 3 ? s.alpha_bits : s.bits;
            out[e][c] = s.p ? widen(l.end[e][c] << 1 | l.low[e], n + 1) : widen(l.end[e][c], n);
        }
    }
}

// The best index for each texel of mask, and the error that is left.
inline void place(const Shape7 &s, const float px[16][4], const float w[16][2], uint32_t mask,
                  Line &l)
{
    int e[2][4];
    ends_of(s, l, e);
    const int n = 1 << s.index;
    float at[16][4];
    for (int i = 0; i < n; i++) {
        const int k = WEIGHTS[s.index][i];
        for (int c = s.from; c < s.to; c++) {
            at[i][c] = float(((64 - k) * e[0][c] + k * e[1][c] + 32) >> 6);
        }
    }
    l.error = 0;
    for (int t = 0; t < 16; t++) {
        if (!(mask >> t & 1)) {
            continue;
        }
        float best = 1e30f;
        for (int i = 0; i < n; i++) {
            float d = 0;
            for (int c = s.from; c < s.to; c++) {
                const float x = px[t][c] - at[i][c];
                d += x * x * w[t][c == 3];
            }
            if (d < best) {
                best = d;
                l.index[t] = i;
            }
        }
        l.error += best;
    }
}

// Rounds two ends to what a block holds, tries every low bit, keeps the best.
inline void settle(const Shape7 &s, const float px[16][4], const float w[16][2], uint32_t mask,
                   const float ends[2][4], Line &best)
{
    const int tries = s.p == 1 ? 4 : s.p == 2 ? 2 : 1;
    for (int t = 0; t < tries; t++) {
        Line l;
        l.low[0] = t & 1;
        l.low[1] = s.p == 2 ? t & 1 : t >> 1;
        for (int e = 0; e < 2; e++) {
            for (int c = s.from; c < s.to; c++) {
                const int n = c == 3 ? s.alpha_bits : s.bits, top = (1 << n) - 1;
                const float full = float((1 << (n + (s.p ? 1 : 0))) - 1);
                const float v = ends[e][c] / 255 * full;
                l.end[e][c] = std::clamp(
                    int(std::floor((s.p ? (v - float(l.low[e])) / 2 : v) + 0.5f)), 0, top);
            }
        }
        place(s, px, w, mask, l);
        if (l.error < best.error) {
            best = l;
        }
    }
}

inline Line fit(const Shape7 &s, const float px[16][4], const float w[16][2], uint32_t mask)
{
    const int own = s.from == 3; // whose weights: the colour's or alpha's
    float mean[4] = {}, all = 1e-6f, lo[4], hi[4];
    std::fill(lo, lo + 4, 255.0f);
    std::fill(hi, hi + 4, 0.0f);
    for (int t = 0; t < 16; t++) {
        if (mask >> t & 1) {
            all += w[t][own];
            for (int c = s.from; c < s.to; c++) {
                mean[c] += px[t][c] * w[t][own];
                lo[c] = std::min(lo[c], px[t][c]);
                hi[c] = std::max(hi[c], px[t][c]);
            }
        }
    }
    for (float &m : mean) {
        m /= all;
    }
    // The direction in which the texels differ most.
    float m[4][4] = {}, axis[4];
    for (int t = 0; t < 16; t++) {
        if (mask >> t & 1) {
            for (int a = s.from; a < s.to; a++) {
                for (int b = s.from; b < s.to; b++) {
                    m[a][b] += (px[t][a] - mean[a]) * (px[t][b] - mean[b]) * w[t][own];
                }
            }
        }
    }
    int widest = s.from;
    for (int c = s.from; c < s.to; c++) {
        widest = m[c][c] > m[widest][widest] ? c : widest;
    }
    for (int c = 0; c < 4; c++) {
        axis[c] = c >= s.from && c < s.to ? m[widest][c] : 0;
    }
    for (int i = 0; i < 8; i++) {
        float next[4] = {}, len = 0;
        for (int a = s.from; a < s.to; a++) {
            for (int b = s.from; b < s.to; b++) {
                next[a] += m[a][b] * axis[b];
            }
            len += next[a] * next[a];
        }
        if (len < 1e-12f) {
            break;
        }
        len = 1 / std::sqrt(len);
        for (int c = 0; c < 4; c++) {
            axis[c] = next[c] * len;
        }
    }
    float len = 0, a = 1e30f, b = -1e30f, ends[2][4] = {};
    for (float x : axis) {
        len += x * x;
    }
    len = len > 1e-12f ? 1 / std::sqrt(len) : 0;
    for (int t = 0; t < 16; t++) {
        if (mask >> t & 1) {
            float d = 0;
            for (int c = s.from; c < s.to; c++) {
                d += (px[t][c] - mean[c]) * axis[c] * len;
            }
            a = std::min(a, d);
            b = std::max(b, d);
        }
    }
    for (int c = s.from; c < s.to; c++) {
        ends[0][c] = std::clamp(mean[c] + a * axis[c] * len, 0.0f, 255.0f);
        ends[1][c] = std::clamp(mean[c] + b * axis[c] * len, 0.0f, 255.0f);
    }
    Line best;
    settle(s, px, w, mask, ends, best);
    // The ends that suit the indices best, a few times.
    for (int i = 0; i < 4 && best.error > 0; i++) {
        const float was = best.error;
        float aa[2] = {}, ab[2] = {}, bb[2] = {}, ax[4] = {}, bx[4] = {};
        for (int t = 0; t < 16; t++) {
            if (mask >> t & 1) {
                const float k = float(WEIGHTS[s.index][best.index[t]]) / 64, j = 1 - k;
                for (int o = 0; o < 2; o++) {
                    aa[o] += j * j * w[t][o];
                    ab[o] += j * k * w[t][o];
                    bb[o] += k * k * w[t][o];
                }
                for (int c = s.from; c < s.to; c++) {
                    ax[c] += j * px[t][c] * w[t][c == 3];
                    bx[c] += k * px[t][c] * w[t][c == 3];
                }
            }
        }
        for (int c = s.from; c < s.to; c++) {
            const int o = c == 3;
            const float det = aa[o] * bb[o] - ab[o] * ab[o];
            if (det > 1e-6f) {
                ends[0][c] = std::clamp((ax[c] * bb[o] - bx[c] * ab[o]) / det, 0.0f, 255.0f);
                ends[1][c] = std::clamp((bx[c] * aa[o] - ax[c] * ab[o]) / det, 0.0f, 255.0f);
            }
        }
        settle(s, px, w, mask, ends, best);
        if (best.error >= was) {
            break;
        }
    }
    return best;
}

// The first texel of a subset has an index of one bit less: turn the line
// round where its index needs that bit.
inline void turn(const Shape7 &s, uint32_t mask, int first, Line &l)
{
    if (l.index[first] >> (s.index - 1)) {
        for (int c = 0; c < 4; c++) {
            std::swap(l.end[0][c], l.end[1][c]);
        }
        std::swap(l.low[0], l.low[1]);
        for (int t = 0; t < 16; t++) {
            if (mask >> t & 1) {
                l.index[t] = (1 << s.index) - 1 - l.index[t];
            }
        }
    }
}

inline void put_indices(BitsOut &b, int bits, const int index[16], uint32_t firsts)
{
    for (int t = 0; t < 16; t++) {
        b.put(uint32_t(index[t]), uint32_t(bits) - (firsts >> t & 1));
    }
}

// 16 RGBA texels, row by row, to a block. cover: alpha is coverage, so the
// colour of a texel counts as far as it shows.
inline void bc7_write(const uint8_t *rgba, bool cover, uint8_t *to)
{
    constexpr Shape7 M1{0, 3, 6, 0, 2, 3}, M6{0, 4, 7, 7, 1, 4}, C5{0, 3, 7, 0, 0, 2},
        A5{3, 4, 0, 8, 0, 2};
    float px[16][4], w[16][2];
    bool opaque = true;
    for (int t = 0; t < 16; t++) {
        for (int c = 0; c < 4; c++) {
            px[t][c] = rgba[4 * t + c];
        }
        opaque = opaque && rgba[4 * t + 3] == 255;
        const float a = px[t][3] / 255;
        w[t][0] = cover ? std::max(a * a, 1.0f / 256) : 1;
        w[t][1] = 1;
    }
    Line six = fit(M6, px, w, 0xffff);
    std::memset(to, 0, 16);
    BitsOut b{to};
    if (six.error > 0) {
        Line colour = fit(C5, px, w, 0xffff), alpha = fit(A5, px, w, 0xffff);
        // Two lines, one for each part of the block: only opaque ones.
        Line one[2];
        int part = -1;
        float least = std::min(six.error, colour.error + alpha.error);
        if (opaque) {
            // Which parts suit the texels: how far each part spreads from its mean.
            float score[64];
            int order[64];
            for (int i = 0; i < 64; i++) {
                float sum[2][3] = {}, sq[2] = {}, n[2] = {};
                for (int t = 0; t < 16; t++) {
                    const int k = TWO[i] >> t & 1;
                    n[k]++;
                    for (int c = 0; c < 3; c++) {
                        sum[k][c] += px[t][c];
                        sq[k] += px[t][c] * px[t][c];
                    }
                }
                score[i] = 0;
                for (int k = 0; k < 2; k++) {
                    float m = 0;
                    for (float x : sum[k]) {
                        m += x * x;
                    }
                    score[i] += sq[k] - m / n[k];
                }
                order[i] = i;
            }
            std::stable_sort(order, order + 64, [&](int x, int y) { return score[x] < score[y]; });
            for (int i = 0; i < 8; i++) {
                const uint32_t second = TWO[order[i]];
                Line l[2] = {fit(M1, px, w, ~second & 0xffff), fit(M1, px, w, second)};
                if (l[0].error + l[1].error < least) {
                    least = l[0].error + l[1].error;
                    part = order[i];
                    one[0] = l[0];
                    one[1] = l[1];
                }
            }
        }
        if (part >= 0) {
            const uint32_t second = TWO[part];
            const int first = FIRST2[part];
            turn(M1, ~second & 0xffff, 0, one[0]);
            turn(M1, second, first, one[1]);
            b.put(2, 2);
            b.put(uint32_t(part), 6);
            for (int c = 0; c < 3; c++) {
                for (const Line &l : one) {
                    b.put(uint32_t(l.end[0][c]), 6);
                    b.put(uint32_t(l.end[1][c]), 6);
                }
            }
            b.put(uint32_t(one[0].low[0]), 1);
            b.put(uint32_t(one[1].low[0]), 1);
            int index[16];
            for (int t = 0; t < 16; t++) {
                index[t] = one[second >> t & 1].index[t];
            }
            put_indices(b, 3, index, 1u | 1u << first);
            return;
        }
        if (colour.error + alpha.error < six.error) {
            turn(C5, 0xffff, 0, colour);
            turn(A5, 0xffff, 0, alpha);
            b.put(1u << 5, 6);
            b.put(0, 2);
            for (int c = 0; c < 3; c++) {
                b.put(uint32_t(colour.end[0][c]), 7);
                b.put(uint32_t(colour.end[1][c]), 7);
            }
            b.put(uint32_t(alpha.end[0][3]), 8);
            b.put(uint32_t(alpha.end[1][3]), 8);
            put_indices(b, 2, colour.index, 1);
            put_indices(b, 2, alpha.index, 1);
            return;
        }
    }
    turn(M6, 0xffff, 0, six);
    b.put(1u << 6, 7);
    for (int c = 0; c < 4; c++) {
        b.put(uint32_t(six.end[0][c]), 7);
        b.put(uint32_t(six.end[1][c]), 7);
    }
    b.put(uint32_t(six.low[0]), 1);
    b.put(uint32_t(six.low[1]), 1);
    put_indices(b, 4, six.index, 1);
}

// The error of 16 texels against a block's colours, and their indices.
inline float colours_of(const uint8_t *rgba, const float w[16][2], const int ends[2][3],
                        uint32_t &indices)
{
    int c[4][3];
    for (int k = 0; k < 3; k++) {
        for (int e = 0; e < 2; e++) {
            c[e][k] = widen(ends[e][k], k == 1 ? 6 : 5);
        }
        c[2][k] = (2 * c[0][k] + c[1][k]) / 3;
        c[3][k] = (c[0][k] + 2 * c[1][k]) / 3;
    }
    float error = 0;
    indices = 0;
    for (int t = 0; t < 16; t++) {
        int best = 1 << 30, at = 0;
        for (int i = 0; i < 4; i++) {
            int d = 0;
            for (int k = 0; k < 3; k++) {
                const int x = rgba[4 * t + k] - c[i][k];
                d += x * x;
            }
            if (d < best) {
                best = d;
                at = i;
            }
        }
        error += float(best) * w[t][0];
        indices |= uint32_t(at) << 2 * t;
    }
    return error;
}

// The error of 16 texels against a block's alpha steps, and their indices.
inline int alphas_of(const uint8_t *rgba, int a0, int a1, uint64_t &indices)
{
    int a[8] = {a0, a1}, error = 0;
    for (int i = 1; i < 7; i++) {
        a[i + 1] = a0 > a1 ? ((7 - i) * a0 + i * a1) / 7
                   : i < 5 ? ((5 - i) * a0 + i * a1) / 5
                   : i == 5 ? 0
                            : 255;
    }
    indices = 0;
    for (int t = 0; t < 16; t++) {
        int best = 1 << 30, at = 0;
        for (int i = 0; i < 8; i++) {
            const int x = rgba[4 * t + 3] - a[i];
            if (x * x < best) {
                best = x * x;
                at = i;
            }
        }
        error += best;
        indices |= uint64_t(at) << 3 * t;
    }
    return error;
}

inline void bc3_write(const uint8_t *rgba, bool cover, uint8_t *to)
{
    float px[16][4], w[16][2];
    int low = 255, high = 0, low_in = 255, high_in = 0; // _in: without 0 and 255
    for (int t = 0; t < 16; t++) {
        for (int c = 0; c < 4; c++) {
            px[t][c] = rgba[4 * t + c];
        }
        const int a = rgba[4 * t + 3];
        w[t][0] = cover ? std::max(px[t][3] * px[t][3] / 65025, 1.0f / 256) : 1;
        w[t][1] = 1;
        low = std::min(low, a);
        high = std::max(high, a);
        if (a > 0 && a < 255) {
            low_in = std::min(low_in, a);
            high_in = std::max(high_in, a);
        }
    }
    uint64_t alpha = 0, other = 0;
    int a0 = high, a1 = low;
    const int left = alphas_of(rgba, a0, a1, alpha);
    if (left && low_in <= high_in && alphas_of(rgba, low_in, high_in, other) < left) {
        a0 = low_in;
        a1 = high_in;
        alpha = other;
    }
    int ends[2][3] = {};
    uint32_t colour = 0;
    if (!cover || high) { // what never shows stays black
        const Line l = fit(Shape7{0, 3, 8, 0, 0, 2}, px, w, 0xffff);
        for (int e = 0; e < 2; e++) {
            for (int k = 0; k < 3; k++) {
                ends[e][k] = (l.end[e][k] * (k == 1 ? 63 : 31) + 127) / 255;
            }
        }
        float least = colours_of(rgba, w, ends, colour);
        for (bool better = true; better && least > 0;) {
            better = false;
            for (int i = 0; i < 12; i++) {
                int &v = ends[i / 6][i / 2 % 3], was = v;
                v = std::clamp(v + (i & 1 ? 1 : -1), 0, i / 2 % 3 == 1 ? 63 : 31);
                uint32_t indices;
                const float error = v == was ? least : colours_of(rgba, w, ends, indices);
                if (error < least) {
                    least = error;
                    colour = indices;
                    better = true;
                } else {
                    v = was;
                }
            }
        }
    }
    to[0] = uint8_t(a0);
    to[1] = uint8_t(a1);
    for (int i = 0; i < 6; i++) {
        to[2 + i] = uint8_t(alpha >> 8 * i);
    }
    for (int e = 0; e < 2; e++) {
        const int v = ends[e][0] << 11 | ends[e][1] << 5 | ends[e][2];
        to[8 + 2 * e] = uint8_t(v);
        to[9 + 2 * e] = uint8_t(v >> 8);
    }
    for (int i = 0; i < 4; i++) {
        to[12 + i] = uint8_t(colour >> 8 * i);
    }
}

} // namespace bcn
