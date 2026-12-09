#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "o2n/pacga.h"
#include "o2n/rewrite.h"
#include "o2n/util.h"

static void test_vectors(void)
{
    /* Avanzi, Appendix A.1, QARMA64_5 with sigma2, and supplemental
     * vectors from QEMU's pauth_computepac_architected (QARMA5 mode). */
    static const struct {
        uint64_t value, modifier;
        O2nPacgaKey key;
        uint64_t block;
    } vectors[] = {
        {0xfb623599da6e8127, 0x477d469dec0b8762, {0x84be85ce9804e94b, 0xec2802d4e0a488e9},
         0xc003b93999b33765},
        {0, 0, {0, 0}, 0x76243b953592993d},
        {UINT64_MAX, UINT64_MAX, {UINT64_MAX, UINT64_MAX}, 0x56b6776df0bf2ec3},
        {0, UINT64_MAX, {0x0123456789abcdef, 0xfedcba9876543210}, 0x96d763efe1ba558e},
        {0xdeadbeef12345678, 0x9abbcdef01234567, {0x0123456789abcdef, 0xfedcba9876543210},
         0x7d540367157021fc},
    };
    for (size_t i = 0; i < O2N_ARRAY_SIZE(vectors); i++) {
        uint64_t tag = o2n_pacga_compute(vectors[i].value, vectors[i].modifier, &vectors[i].key);
        assert(tag == (vectors[i].block & UINT64_C(0xffffffff00000000)));
    }
    uint64_t value = vectors[0].value, modifier = vectors[0].modifier;
    O2nPacgaKey key = vectors[0].key;
    assert(o2n_pacga_compute(value ^ 1, modifier, &key) == UINT64_C(0x85d7986f00000000));
    assert(o2n_pacga_compute(value, modifier ^ 1, &key) == UINT64_C(0xeed2b0e200000000));
    key.hi ^= 1;
    assert(o2n_pacga_compute(value, modifier, &key) == UINT64_C(0x8f76978500000000));
    key.hi ^= 1;
    key.lo ^= 1;
    assert(o2n_pacga_compute(value, modifier, &key) == UINT64_C(0xefe6ef7400000000));
}

static uint32_t pacga(unsigned rd, unsigned rn, unsigned rm)
{
    return 0x9ac03000u | (rm << 16) | (rn << 5) | rd;
}

static const O2nRewriteOptions k_options = {.pacga_entry = UINT64_C(0x2143246878)};
static const uint64_t k_site = 0x10000000;

static void test_scan(void)
{
    const uint32_t words[] = {
        0x9ac02c00, 0x1ac03000, pacga(2, 2, 17), pacga(17, 17, 17),
        pacga(30, 31, 31), pacga(31, 30, 31), 0x9ac01000, 0xf8200400,
    };
    O2nRewriteStats st;
    assert(o2n_rewrite_classify(words[0], NULL) == O2N_SITE_NONE);
    assert(o2n_rewrite_classify(words[1], NULL) == O2N_SITE_NONE);
    assert(o2n_rewrite_classify(words[6], NULL) == O2N_SITE_UNSUPPORTED);
    assert(o2n_rewrite_classify(words[7], NULL) == O2N_SITE_UNSUPPORTED);
    assert(!strcmp(o2n_site_kind_name(O2N_SITE_PACGA), "pacga"));
    o2n_rewrite_scan(words, O2N_ARRAY_SIZE(words), &k_options, &st);
    assert(st.sites[O2N_SITE_PACGA] == 4 && st.patch_words == 35);
    assert(st.unsupported == 2 && st.first_unsupported_off == 24);
    assert(st.first_unsupported_insn == words[6]);
}

static uint32_t branch(uint64_t from, uint64_t to)
{
    int64_t delta = (int64_t)to - (int64_t)from;
    return 0x14000000u | ((uint32_t)(delta / 4) & 0x03ffffff);
}

/* Match the exact A64 words for every operand combination. There are no
 * flag-setting instructions in the stub and the only SP updates are -32
 * and +32. The trampoline is exercised separately by the runtime self-test. */
static void test_stub(unsigned rd, unsigned rn, unsigned rm, unsigned pad)
{
    uint32_t patch[13] = {0};
    uint32_t text = pacga(rd, rn, rm);
    O2nRewriteTarget target = {
        .text = &text, .text_words = 1, .text_addr = k_site,
        .patch = patch, .patch_cap = O2N_ARRAY_SIZE(patch),
        .patch_addr = k_site + 0x1000 + 4 * pad,
    };
    O2nRewriteStats st;
    char err[120] = "";
    assert(o2n_rewrite_classify(text, NULL) == O2N_SITE_PACGA);
    assert(!o2n_rewrite_apply(&target, &k_options, &st, err, sizeof(err)));
    assert(!st.unsupported && st.sites[O2N_SITE_PACGA] == 1);
    assert(st.patch_words == target.patch_used);
    if (rd == 31) {
        assert(text == 0xd503201f && target.patch_used == 0);
        return;
    }

    uint64_t literal = target.patch_addr + 4 * pad;
    assert(text == branch(k_site, literal + 8));
    if (pad) {
        assert(patch[0] == 0); /* unreachable alignment UDF */
    }
    const uint32_t *p = patch + pad;
    assert(o2n_rd64(p) == k_options.pacga_entry);
    assert(p[2] == 0xa9be7bf0); /* stp x16, x30, [sp, #-32]! */
    size_t i;
    if (rm == 31) {
        assert(p[3] == (0xf9000be0u | rn)); /* str Xn, [sp, #16] */
        assert(p[4] == 0x910083f0);         /* add x16, sp, #32 */
        assert(p[5] == 0xf9000ff0);         /* str x16, [sp, #24] */
        assert(p[6] == 0x58ffff50);         /* ldr x16, literal (-24) */
        i = 7;
    } else {
        assert(p[3] == (0xa90103e0u | (rm << 10) | rn)); /* stp Xn, Xm, [sp, #16] */
        assert(p[4] == 0x58ffff90);                     /* ldr x16, literal (-16) */
        i = 5;
    }
    assert(p[i++] == 0xd63f0200);         /* blr x16, absolute address */
    assert(p[i++] == 0xa9407bf0);         /* ldp x16, x30, [sp] */
    assert(p[i++] == (0xf9400be0u | rd)); /* ldr Xd, [sp, #16] */
    assert(p[i++] == 0x910083ff);         /* add sp, sp, #32 */
    assert(p[i] == branch(literal + 4 * i, k_site + 4));
    assert(target.patch_used == pad + i + 1);
    assert(target.patch_used <= o2n_rewrite_stub_words(pacga(rd, rn, rm), &k_options));
}

static void test_limits(void)
{
    const uint32_t insn = pacga(30, 30, 30);
    uint32_t patch[13], text = insn;
    O2nRewriteTarget target = {
        .text = &text, .text_words = 1, .text_addr = k_site,
        .patch = patch, .patch_cap = O2N_ARRAY_SIZE(patch),
    };
    const uint64_t reach = UINT64_C(128) << 20;
    O2nRewriteStats st;
    char err[120] = "";
    target.patch_addr = k_site + reach - 32;
    assert(!o2n_rewrite_apply(&target, &k_options, &st, err, sizeof(err)));
    assert(target.patch_used == 10);

    text = insn;
    target.patch_used = 0;
    target.patch_addr += 8;
    assert(o2n_rewrite_apply(&target, &k_options, &st, err, sizeof(err)) < 0);
    assert(text == insn && !target.patch_used && strstr(err, "out of branch range"));

    target.patch_addr = k_site - reach - 16;
    assert(o2n_rewrite_apply(&target, &k_options, &st, err, sizeof(err)) < 0);
    assert(text == insn && !target.patch_used && strstr(err, "out of branch range"));
    target.patch_addr += 8;
    assert(!o2n_rewrite_apply(&target, &k_options, &st, err, sizeof(err)));
    assert(target.patch_used == 10);

    text = insn;
    target.patch_used = 0;
    target.patch_addr = k_site + 0x1000;
    target.patch_cap = 9;
    patch[9] = 0xaaaaaaaa;
    assert(o2n_rewrite_apply(&target, &k_options, &st, err, sizeof(err)) < 0);
    assert(text == insn && !target.patch_used && strstr(err, "patch area full"));
    assert(patch[9] == 0xaaaaaaaa);
    assert(o2n_rewrite_apply(&target, NULL, &st, err, sizeof(err)) < 0);
    assert(text == insn && !target.patch_used && strstr(err, "PACGA trampoline unavailable"));

    text = pacga(31, 31, 31);
    target.patch = NULL;
    target.patch_cap = 0;
    assert(!o2n_rewrite_apply(&target, NULL, &st, err, sizeof(err)));
    assert(text == 0xd503201f && !target.patch_used && st.sites[O2N_SITE_PACGA] == 1);
}

int main(void)
{
    test_vectors();
    test_scan();
    for (unsigned rd = 0; rd < 32; rd++) {
        for (unsigned rn = 0; rn < 32; rn++) {
            for (unsigned rm = 0; rm < 32; rm++) {
                test_stub(rd, rn, rm, 0);
                test_stub(rd, rn, rm, 1);
            }
        }
    }
    test_limits();
    puts("PACGA: 9 vectors, 65536 stub cases, scan and limits passed");
    return 0;
}
