/* Unpacks the entries of a compressed shader pack (o2n/packz.h). */

#include "o2n/packz.h"

#include <string.h>

#include "o2n/nvn_pack.h"

/* A table entry: bits 0..7 the code bits it takes, 8..12 the extra bits after
   them, 13..15 what it is, 16..31 its value. An all-zero entry is no code. */
enum { K_NONE = 0, K_LITERAL, K_BASE, K_END, K_SUB };
#define ENTRY(kind, value, extra) ((uint32_t)(value) << 16 | (kind) << 13 | (uint32_t)(extra) << 8)
#define E_BITS(e) ((e) & 0xFFu)
#define E_EXTRA(e) ((e) >> 8 & 31u)
#define E_KIND(e) ((e) >> 13 & 7u)
#define E_VALUE(e) ((e) >> 16)

static const uint16_t k_len_base[29] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,
                                        15, 17, 19, 23, 27, 31, 35, 43, 51,  59,
                                        67, 83, 99, 115, 131, 163, 195, 227, 258};
static const uint8_t k_len_extra[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
                                        2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
static const uint16_t k_dist_base[30] = {1,   2,   3,   4,   5,   7,    9,    13,   17,   25,
                                         33,  49,  65,  97,  129, 193,  257,  385,  513,  769,
                                         1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};

typedef enum { T_LENGTHS, T_LITERALS, T_DISTANCES } TableKind;

static uint32_t symbol_entry(TableKind t, uint32_t s)
{
    switch (t) {
    case T_LENGTHS:
        return ENTRY(K_LITERAL, s, 0);
    case T_LITERALS:
        return s < 256   ? ENTRY(K_LITERAL, s, 0)
               : s == 256 ? ENTRY(K_END, 0, 0)
               : s < 286 ? ENTRY(K_BASE, k_len_base[s - 257], k_len_extra[s - 257])
                         : 0;
    default:
        return s < 30 ? ENTRY(K_BASE, k_dist_base[s], s < 4 ? 0 : s / 2 - 1) : 0;
    }
}

/* The decoding table for n symbols' code lengths: root bits looked up at
   once, longer codes through a second table behind it. False for lengths
   that make no prefix code, or leave codes unused (but for a single code,
   which deflate allows for distances). */
static bool build(uint32_t *tab, uint32_t ents, uint32_t root, const uint8_t *lens, uint32_t n,
                  TableKind t)
{
    uint16_t count[16] = {0}, at[16], sorted[288];
    for (uint32_t s = 0; s < n; s++) {
        count[lens[s]]++;
    }
    int32_t left = 1;
    at[0] = 0;
    for (uint32_t b = 1; b < 16; b++) {
        left = left * 2 - count[b];
        if (left < 0) {
            return false;
        }
        at[b] = b > 1 ? (uint16_t)(at[b - 1] + count[b - 1]) : 0;
    }
    const uint32_t used = n - count[0], size = 1u << root;
    if (left > 0) {
        if (t == T_LENGTHS || used > 1) {
            return false;
        }
        memset(tab, 0, size * sizeof(*tab)); /* else every place gets a code */
    }
    /* The symbols by length, then by value: the order of their codes. */
    for (uint32_t s = 0; s < n; s++) {
        if (lens[s]) {
            sorted[at[lens[s]]++] = (uint16_t)s;
        }
    }
    uint32_t code = 0; /* its bits reversed, as the stream has them */
    uint32_t end = size, head = size, sub = 0, sub_bits = 0;
    const uint16_t *next = sorted;
    for (uint32_t b = 1; b < 16; b++) {
        for (uint32_t more = count[b]; more; more--) {
            const uint32_t e = symbol_entry(t, *next++);
            if (b <= root) {
                const uint32_t v = e ? e | b : 0;
                for (uint32_t i = code; i < size; i += 1u << b) {
                    tab[i] = v;
                }
            } else {
                if ((code & (size - 1)) != head) {
                    /* A second table as wide as the codes with this start
                       need: shorter codes come first, so what is left tells. */
                    head = code & (size - 1);
                    sub_bits = b - root;
                    int32_t room = (1 << sub_bits) - (int32_t)more;
                    while (room > 0 && root + sub_bits < 15) {
                        sub_bits++;
                        room = room * 2 - count[root + sub_bits];
                    }
                    if (end + (1u << sub_bits) > ents) {
                        return false;
                    }
                    sub = end;
                    end += 1u << sub_bits;
                    tab[head] = ENTRY(K_SUB, sub, sub_bits) | root;
                }
                const uint32_t v = e ? e | (b - root) : 0;
                for (uint32_t i = code >> root; i < 1u << sub_bits; i += 1u << (b - root)) {
                    tab[sub + i] = v;
                }
            }
            /* The next code of this length: one more, from the top bit down. */
            uint32_t bit = 1u << (b - 1);
            while (code & bit) {
                bit >>= 1;
            }
            code = (code & (bit - 1)) | bit;
        }
    }
    return true;
}

typedef struct {
    const uint8_t *in, *end;
    uint64_t buf;
    uint32_t n;    /* bits in buf */
    uint32_t over; /* zero bytes taken after the end */
} Bits;

/* At least 56 bits in buf; zeros follow the end of the input. */
static inline void fill(Bits *b)
{
    if (b->end - b->in >= 8) {
        uint64_t v;
        memcpy(&v, b->in, 8);
        b->buf |= v << b->n;
        b->in += (63 - b->n) >> 3;
        b->n |= 56;
        return;
    }
    while (b->n < 56) {
        if (b->in < b->end) {
            b->buf |= (uint64_t)*b->in++ << b->n;
        } else {
            b->over++;
        }
        b->n += 8;
    }
}

static inline uint32_t take(Bits *b, uint32_t n)
{
    const uint32_t v = (uint32_t)(b->buf & ((1ull << n) - 1));
    b->buf >>= n;
    b->n -= n;
    return v;
}

static inline uint32_t decode(Bits *b, const uint32_t *tab, uint32_t root)
{
    uint32_t e = tab[b->buf & ((1u << root) - 1)];
    if (E_KIND(e) == K_SUB) {
        take(b, root);
        e = tab[E_VALUE(e) + (b->buf & ((1u << E_EXTRA(e)) - 1))];
    }
    take(b, E_BITS(e));
    return e;
}

static bool dynamic_tables(O2nInflate *w, Bits *b)
{
    static const uint8_t order[19] = {16, 17, 18, 0, 8,  7, 9,  6, 10, 5,
                                      11, 4,  12, 3, 13, 2, 14, 1, 15};
    fill(b);
    const uint32_t nlit = take(b, 5) + 257, ndist = take(b, 5) + 1, nlen = take(b, 4) + 4;
    uint8_t lens[288 + 32] = {0}, first[19] = {0};
    if (nlit > 286) {
        return false;
    }
    for (uint32_t i = 0; i < nlen; i++) {
        fill(b);
        first[order[i]] = (uint8_t)take(b, 3);
    }
    if (!build(w->dist, O2N_INFLATE_DIST_ENTS, 7, first, 19, T_LENGTHS)) {
        return false;
    }
    for (uint32_t i = 0; i < nlit + ndist;) {
        fill(b);
        const uint32_t e = decode(b, w->dist, 7), s = E_VALUE(e);
        if (!e) {
            return false;
        }
        if (s < 16) {
            lens[i++] = (uint8_t)s;
            continue;
        }
        uint8_t v = 0;
        if (s == 16) {
            if (!i) {
                return false;
            }
            v = lens[i - 1];
        }
        uint32_t times = s == 16 ? 3 + take(b, 2) : s == 17 ? 3 + take(b, 3) : 11 + take(b, 7);
        if (i + times > nlit + ndist) {
            return false;
        }
        while (times--) {
            lens[i++] = v;
        }
    }
    return lens[256] &&
           build(w->lit, O2N_INFLATE_LIT_ENTS, O2N_INFLATE_LIT_BITS, lens, nlit, T_LITERALS) &&
           build(w->dist, O2N_INFLATE_DIST_ENTS, O2N_INFLATE_DIST_BITS, lens + nlit, ndist,
                 T_DISTANCES);
}

static bool fixed_tables(O2nInflate *w)
{
    uint8_t lens[288];
    for (uint32_t i = 0; i < 288; i++) {
        lens[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
    }
    if (!build(w->lit, O2N_INFLATE_LIT_ENTS, O2N_INFLATE_LIT_BITS, lens, 288, T_LITERALS)) {
        return false;
    }
    memset(lens, 5, 32);
    return build(w->dist, O2N_INFLATE_DIST_ENTS, O2N_INFLATE_DIST_BITS, lens, 32, T_DISTANCES);
}

bool o2n_inflate(O2nInflate *w, const uint8_t *in, size_t nin, uint8_t *out, size_t nout)
{
    Bits b = {.in = in, .end = in + nin};
    uint8_t *o = out, *const oend = out + nout;
    for (bool last = false; !last;) {
        fill(&b);
        last = take(&b, 1);
        const uint32_t type = take(&b, 2);
        if (type == 0) {
            take(&b, b.n & 7);
            const uint32_t len = take(&b, 16), inv = take(&b, 16);
            /* Whole bytes only from here: those still in buf go back. */
            const uint32_t back = b.n / 8;
            if ((len ^ inv) != 0xFFFF || b.over > back) {
                return false;
            }
            b.in -= back - b.over;
            b.buf = 0;
            b.n = b.over = 0;
            if (len > (size_t)(b.end - b.in) || len > (size_t)(oend - o)) {
                return false;
            }
            memcpy(o, b.in, len);
            o += len;
            b.in += len;
            continue;
        }
        if (type == 3 || !(type == 1 ? fixed_tables(w) : dynamic_tables(w, &b))) {
            return false;
        }
        /* A copy no other function sees: the compiler keeps it in registers. */
        Bits c = b;
        for (;;) {
            /* A length and its distance take up to 48 bits. */
            if (c.n < 48) {
                fill(&c);
            }
            uint32_t e = decode(&c, w->lit, O2N_INFLATE_LIT_BITS);
            const uint32_t kind = E_KIND(e);
            if (kind == K_LITERAL) {
                if (o == oend) {
                    return false;
                }
                *o++ = (uint8_t)E_VALUE(e);
                continue;
            }
            if (kind != K_BASE) {
                if (kind != K_END || c.over * 8 > c.n) {
                    return false;
                }
                break;
            }
            uint32_t len = E_VALUE(e) + take(&c, E_EXTRA(e));
            e = decode(&c, w->dist, O2N_INFLATE_DIST_BITS);
            const uint32_t dist = E_VALUE(e) + take(&c, E_EXTRA(e));
            if (!e || dist > (size_t)(o - out) || len > (size_t)(oend - o)) {
                return false;
            }
            const uint8_t *s = o - dist;
            if (dist >= 8 && (size_t)(oend - o) >= (size_t)len + 8) {
                uint8_t *const stop = o + len;
                do {
                    memcpy(o, s, 8);
                    o += 8;
                    s += 8;
                } while (o < stop);
                o = stop;
            } else {
                while (len--) {
                    *o++ = *s++;
                }
            }
        }
        b = c;
    }
    return o == oend;
}

bool o2n_pack_unpack(O2nInflate *w, const uint8_t *in, size_t nin, uint8_t *tmp, uint8_t *out,
                     uint32_t size)
{
    if (size < sizeof(O2nPackEntry) || !o2n_inflate(w, in, nin, tmp, size)) {
        return false;
    }
    const uint32_t head = o2n_pack_entry_header((const O2nPackEntry *)tmp);
    O2nDkshHeader dh;
    if (head + sizeof(dh) > size) {
        return false;
    }
    memcpy(&dh, tmp + head, sizeof(dh));
    if (dh.control_size > size - head) {
        return false;
    }
    const uint32_t code = head + dh.control_size, groups = (size - code) / O2N_PACK_Z_GROUP;
    memcpy(out, tmp, code);
    const uint8_t *sched = tmp + code, *rest = sched + (size_t)groups * 8;
    uint8_t *o = out + code;
    for (uint32_t i = 0; i < groups; i++, sched += 8, rest += 24, o += 32) {
        memcpy(o, sched, 8);
        memcpy(o + 8, rest, 24);
    }
    memcpy(o, rest, size - code - groups * O2N_PACK_Z_GROUP);
    return true;
}
