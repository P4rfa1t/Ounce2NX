#include "o2n/rewrite.h"

#include <assert.h>
#include <string.h>

#define MOV(r) (0xd2800000u | (r))
#define ADD 0xf8200022u /* ldadd x0, x2, [x1] */

static size_t rewrite(uint32_t *words, size_t count, uint32_t *stub, bool fast,
                      const O2nRewriteOptions *opt)
{
    uint32_t original = words[0];
    O2nRewriteTarget t = {words, count, 0x1000, stub, 64, 0, 0x2000, NULL, 0};
    O2nRewriteStats st;
    char err[100];
    assert(!o2n_rewrite_apply(&t, opt, &st, err, sizeof(err)));
    assert(st.total_stubs == 1 && st.save_free_stubs == fast);
    assert(st.patch_words == o2n_rewrite_stub_words(original, opt) - 2 * fast);
    assert(words[0] == 0x14000400u);
    return t.patch_used;
}

/* Execute the emitted LDADD subset with a forced failed first store. Every
   unexpected word (including any access to the stack) fails the test. */
static void execute(const uint32_t *code, size_t n)
{
    uint64_t x[31], before[31], mem = 55;
    for (unsigned i = 0; i < 31; i++) {
        x[i] = 200 + i;
    }
    memcpy(before, x, sizeof(x));
    size_t pc = 0;
    unsigned tries = 0;
    for (unsigned step = 0; step < 12; step++) {
        assert(pc < n);
        uint32_t w = code[pc];
        unsigned d = w & 31, a = (w >> 5) & 31, b = (w >> 16) & 31;
        if ((w & 0xfffffc00u) == 0xc85f7c00u) {
            assert(a == 1 && d == 2);
            x[d] = mem;
        } else if ((w & 0xffe0fc00u) == 0x8b000000u) {
            assert(a == 2 && b == 0 && d == 9);
            x[d] = x[a] + x[b];
        } else if ((w & 0xffe0fc00u) == 0xc8007c00u) {
            assert(a == 1 && b == 10 && d == 9);
            x[b] = tries++ == 0;
            mem = x[b] ? 57 : x[d];
        } else if ((w >> 24) == 0x35) {
            assert(d == 10);
            if (x[d]) {
                pc += (int32_t)(w << 8) >> 13;
                continue;
            }
        } else {
            assert(w >> 26 == 5 && pc + 1 == n && tries == 2);
            assert(0x2000 + pc * 4 + ((int32_t)(w << 6) >> 4) == 0x1004);
            assert(mem == 57 + before[0] && x[2] == 57);
            for (unsigned i = 0; i < 31; i++) {
                assert(i == 2 || i == 9 || i == 10 || x[i] == before[i]);
            }
            return;
        }
        pc++;
    }
    assert(0);
}

static void dataflow(void)
{
    const uint32_t ret[] = {0xd65f03c0, 0xd65f0bff, 0xd65f0fff};
    for (unsigned i = 0; i < 3; ++i) {
        uint32_t code[] = {ret[i], MOV(0)};
        assert(o2n_rewrite_dead_regs(code, 2) == 0x3fe00u);
        uint32_t live[] = {0xf90003e9, ret[i]}; /* str x9,[sp] */
        assert(o2n_rewrite_dead_regs(live, 2) == 0x3fc00u);
    }
    const uint32_t stops[] = {
        0xd65f0120, 0xd61f0120, 0xd63f0120, 0x94000001, 0x14000001, 0x54000000,
        0x34000009, 0x37000009, 0xd503201f, 0xffffffff, 0x52c00009, 0x12400029,
        0x9240fc29, 0x53008029, 0x8bc10029, 0xb8408529, 0xa94027e9, 0xa8c12929,
        0xf86a6929, 0x3dc003e9, 0xad4003e9, 0xf98003e9,
    };
    for (unsigned i = 0; i < sizeof(stops) / sizeof(*stops); ++i) {
        uint32_t words[] = {stops[i], MOV(9), MOV(10)};
        assert(!o2n_rewrite_dead_regs(words, 3));
    }
    const uint32_t reads[] = {
        0xf9400129, /* ldr x9,[x9] */
        0xf900012a, /* str x10,[x9] */
        0xa9002be9, /* stp x9,x10,[sp] */
        0xeb09015f, /* cmp x10,x9 */
        0xea09015f, /* tst x10,x9 */
        0xf2800009, /* movk x9,#0 */
        0xb3401c29, /* bfm x9,x1,#0,#7 */
        0x9a890149, /* csel x9,x10,x9,eq */
        0x9a8a0129, /* csel x9,x9,x10,eq */
        0x9100053f, /* add sp,x9,#1 */
    };
    for (unsigned i = 0; i < sizeof(reads) / sizeof(*reads); ++i) {
        uint32_t words[] = {reads[i], MOV(9), MOV(12)};
        assert(o2n_rewrite_dead_regs(words, 3) == (1u << 12));
    }
    const uint32_t kills[] = {
        0xf94003e9, 0xf84087e9, 0xf8408fe9, 0xb94003e9, 0x394003e9,
        0xd3401c29, 0x93401c29, 0x92401c29, 0xb2401c29, 0xd2401c29,
        0x9a820029, 0x8b224029, 0xab020029, 0xf1000429, 0xaa1f03e9,
    };
    for (unsigned i = 0; i < sizeof(kills) / sizeof(*kills); ++i) {
        uint32_t words[] = {kills[i], MOV(10)};
        assert(o2n_rewrite_dead_regs(words, 2) == 0x600u);
    }
    uint32_t pair[] = {0xa8c12be9, 0xaa1f03ff}; /* ldp x9,x10,[sp],#16 */
    assert(o2n_rewrite_dead_regs(pair, 2) == 0x600u);
    uint32_t stub[64];
    for (unsigned i = 0; i < 2; ++i) {
        uint32_t site = i ? 0xc8a07c22 : ADD;
        uint32_t load[] = {site, 0x90000009, 0xf940012a, 0x9100054b, MOV(12)};
        rewrite(load, 5, stub, true, NULL);
        uint32_t epilogue[] = {site, 0xa8c17bfd, ret[0]};
        rewrite(epilogue, 3, stub, true, NULL);
        uint32_t store[] = {site, 0xa9002be9, MOV(9), MOV(10)};
        rewrite(store, 4, stub, false, NULL);
    }
}

int main(void)
{
    dataflow();
    uint32_t code[64];
    uint32_t good[] = {ADD, MOV(0), MOV(1), MOV(2), MOV(9), 0x5280000au};
    execute(code, rewrite(good, 6, code, true, NULL));
    uint32_t live[] = {ADD, 0x91000529, MOV(9), MOV(10)}; /* add x9,x9,#1 */
    rewrite(live, 4, code, false, NULL);
    assert(code[0] == 0xa9bf2be9u && code[5] == 0xa8c12be9u);
    uint32_t stops[] = {0x14000010, 0x94000010, 0xd65f0120, 0xd63f0000, 0xd5033bbf,
                        0x54000200, 0x35000200, 0x36000200, 0xffffffff, 0xf280000a};
    for (unsigned i = 0; i < sizeof(stops) / sizeof(*stops); i++) {
        uint32_t block[] = {ADD, MOV(9), stops[i], MOV(10)};
        rewrite(block, 4, code, false, NULL);
    }
    uint32_t targets[] = {0x17fffffd, 0x97fffffe, 0x54ffffe0, 0x35ffffe0, 0x3607ffe0};
    for (unsigned i = 0; i < sizeof(targets) / sizeof(*targets); i++) {
        uint32_t block[] = {ADD, MOV(9), MOV(10), targets[i]};
        rewrite(block, 4, code, false, NULL);
    }
    uint32_t late = 2, block[] = {ADD, MOV(9), MOV(10)};
    O2nRewriteOptions opt = {.boundaries = &late, .boundary_count = 1};
    rewrite(block, 3, code, false, &opt);
    uint32_t tick[] = {0xd53be029, MOV(9), MOV(10), MOV(11)};
    opt = (O2nRewriteOptions){.scale_ticks = true};
    size_t n = rewrite(tick, 4, code, true, &opt);
    assert(code[0] == 0xd53be029 && (code[1] & 31) == 10 && (code[n - 2] & 31) == 9);
    uint32_t swp[] = {0xf8208022, MOV(17)};
    rewrite(swp, 2, code, true, NULL);
    assert(((code[1] >> 16) & 31) == 17);
    uint32_t cas[] = {0xc8a07c22, MOV(3), MOV(4)};
    rewrite(cas, 3, code, true, NULL);
    uint32_t window[33];
    for (unsigned i = 0; i < 32; i++) {
        window[i] = MOV(18 + i % 14);
    }
    window[32] = MOV(7);
    assert(!o2n_rewrite_dead_regs(window, 33));
    window[31] = MOV(7);
    assert(o2n_rewrite_dead_regs(window, 33) == (1u << 7));
    uint32_t reads[] = {0xaa0903e8, MOV(9), 0x9000000a, 0x1280000b};
    assert(o2n_rewrite_dead_regs(reads, 4) == 0xd00);
    assert(!o2n_rewrite_dead_regs(NULL, 0));
}
