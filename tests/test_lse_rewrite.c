/* Link with runtime/rewrite.c and common/{spinlook,util}.c. */
#include "o2n/rewrite.h"
#include "o2n/spinsleep.h"

#include <assert.h>
#include <string.h>

static void check(unsigned op, unsigned size, unsigned order,
                  unsigned rs, unsigned rn, unsigned rt)
{
    const uint64_t site = 0x1000, stub = 0x2000;
    const uint32_t insn = 0x38200000u | size << 30 | order << 22 | rs << 16 |
                          op << 12 | rn << 5 | rt;
    const bool swp = op == 8, minmax = op >= 4 && !swp;
    const bool copy = rt != 31 && (rt == rn || rt == rs || minmax);
    const unsigned regs = (swp ? 1 + copy + (rt == 31) : minmax ? 4 + 2 * (size < 2) : 2 + copy)
                          + (rn == 31);
    const unsigned pairs = (regs + 1) / 2;
    const unsigned alu = swp ? 0 : minmax ? (size < 2 ? 4 : 2) : 1;
    const size_t words = 2 * pairs + (rn == 31) + 2 * minmax + alu + copy + 4;
    uint32_t code[32] = {0};
    size_t used = 0;

    assert(o2n_rewrite_classify(insn, NULL) == O2N_SITE_LSE);
    assert(o2n_rewrite_stub_words(insn, NULL) == words);
    assert(o2n_rewrite_emit(insn, site, stub, NULL, code, words - 1, &used) == -1);
    assert(used == words && code[words - 1] == 0);
    assert(o2n_rewrite_emit(insn, site, stub, NULL, code, words, &used) == 0);
    assert(used == words && code[words] == 0);
    assert((code[0] & 0xFFC003E0u) == 0xA98003E0u);
    assert(((code[0] >> 15) & 127) == 128 - 2 * pairs);
    for (unsigned p = 0; p < pairs; p++) {
        unsigned a = code[p] & 31, b = (code[p] >> 10) & 31;
        assert(a != 31 && a != rs && a != rn && a != rt);
        if (2 * p + 1 < regs) {
            assert(b != 31 && b != a && b != rs && b != rn && b != rt);
        } else {
            assert(b == 31);
        }
    }

    const size_t loop = pairs + (rn == 31) + minmax;
    const uint32_t load = code[loop], store = code[loop + 1 + alu];
    const unsigned old = load & 31, src = store & 31;
    const unsigned addr = (load >> 5) & 31, status = (store >> 16) & 31;
    const unsigned acq = (order & 2) != 0 && rt != 31, rel = order & 1;
    assert((load & 0xFFFFFC00u) == (0x085F7C00u | size << 30 | acq << 15));
    assert((store & 0xFFE0FC00u) == (0x08007C00u | size << 30 | rel << 15));
    assert(((store >> 5) & 31) == addr);
    if (rn == 31) {
        assert(addr != 31 && addr != rs && addr != rt);
        assert(code[pairs] == (0x910003E0u | (16 * pairs) << 10 | addr));
    } else {
        assert(addr == rn);
    }
    if (copy || rt == 31) {
        assert(old != 31 && old != addr && old != rs && old != rt);
    } else {
        assert(old == rt);
    }
    assert(status != 31 && status != src && status != addr && status != old &&
           status != rs && status != rt);
    if (swp) {
        assert(src == rs);
    } else if (!minmax) {
        const uint32_t ops[] = {0x0B000000u, 0x0A200000u, 0x4A000000u, 0x2A000000u};
        uint32_t sf = size == 3 ? 0x80000000u : 0;
        assert(code[loop + 1] == (ops[op] | sf | rs << 16 | old << 5 | src));
        assert(src != 31 && src != rs && src != addr && src != rt);
        assert((src == old) == (rt == 31));
    }
    size_t retry = loop + 2 + alu;
    uint32_t back = (0u - (uint32_t)(2 + alu)) & 0x7FFFFu;
    assert(code[retry] == (0x35000000u | back << 5 | status));
    if (copy) {
        uint32_t mov = size == 3 ? 0xAA0003E0u : 0x2A0003E0u;
        assert(code[retry + 1] == (mov | old << 16 | rt));
    }
    uint64_t branch_pc = stub + 4 * (words - 1);
    uint32_t ret = (uint32_t)((site + 4 - branch_pc) >> 2) & 0x03FFFFFFu;
    assert(code[words - 1] == (0x14000000u | ret));
}

static void check_cas(unsigned size, unsigned order, unsigned rs, unsigned rn, unsigned rt,
                      bool spin)
{
    uint32_t insn = 0x08a07c00u | size << 30 | (order >> 1) << 22 |
                    (order & 1) << 15 | rs << 16 | rn << 5 | rt;
    O2nRewriteOptions opt = {.spin_entry = spin ? 0x3000 : 0,
                             .spin_count = spin ? 0x3000 : 0};
    const bool fast = size >= 2 && (rt == rs || rt == 31) && rs != 31 && rs != rn && rn != 31;
    const size_t prefix = fast ? (spin ? 18 : 9) : 0;
    const unsigned pairs = rn == 31 ? 2 : 1;
    size_t words = prefix + 11 + (size < 2) + 3 * (rn == 31) - (rs == 31);
    if (spin) {
        words += 11 + (rs != 31) + pairs;
    }
    uint32_t buffer[64] = {0};
    uint32_t *code = buffer + prefix;
    size_t used;
    assert(o2n_rewrite_stub_words(insn, &opt) == words);
    assert(o2n_rewrite_emit(insn, 0x1000, 0x2000, &opt, buffer, words - 1, &used) < 0);
    assert(used == words && !buffer[words - 1]);
    assert(o2n_rewrite_emit(insn, 0x1000, 0x2000, &opt, buffer, words, &used) == 0);
    assert(used == words && !buffer[words]);
    if (fast) {
        assert(buffer[0] == (0x35000000u | (size == 3 ? 0x80000000u : 0) |
                             (uint32_t)prefix << 5 | rs));
    }
    unsigned old = code[0] & 31, tmp = (code[0] >> 10) & 31;
    assert(old != tmp && old != 31 && tmp != 31);
    assert(old != rs && old != rn && old != rt && tmp != rs && tmp != rn && tmp != rt);
    assert(code[0] == (0xa98003e0u | (rn == 31 ? 124u : 126u) << 15 | tmp << 10 | old));
    size_t loop = rn == 31 ? 3 : 1;
    unsigned addr = (code[loop] >> 5) & 31;
    if (rn == 31) {
        assert(addr != rs && addr != rt && addr != old && addr != tmp && addr != 31);
        assert(code[1] == (0xa9017fe0u | addr));
        assert(code[2] == (0x910083e0u | addr));
    } else {
        assert(addr == rn);
    }
    uint32_t sf = size == 3 ? 0x80000000u : 0;
    assert(code[loop] == (0x085f7c00u | size << 30 | (order >> 1) << 15 | addr << 5 | old));
    assert(code[loop + 1] == (0x4a000000u | sf | rs << 16 | old << 5 | tmp));
    size_t cmp = loop + 2;
    if (size < 2) {
        assert(code[cmp++] == (0x53000000u | (size == 0 ? 7u : 15u) << 10 | tmp << 5 | tmp));
    }
    assert(code[cmp] == (0x35000000u | sf | (5u + spin + pairs - (rs == 31)) << 5 | tmp));
    assert(code[cmp + 1] == (0x08007c00u | size << 30 | tmp << 16 |
                             (order & 1) << 15 | addr << 5 | rt));
    assert(code[cmp + 2] == (0x35000000u | ((0u - (uint32_t)(cmp + 2 - loop)) & 0x7ffffu) << 5 | tmp));
    assert(code[cmp + 5 + spin + pairs - (rs == 31)] == 0xd5033f5fu);
    for (size_t i = 0; i < words; i++) {
        assert((buffer[i] & 0xffffffe0u) != 0xd53b4200u);
        assert((buffer[i] & 0xffffffe0u) != 0xd51b4200u);
    }
}

static void check_spin(unsigned rs, unsigned rn, unsigned rt, unsigned size, bool waits)
{
    uint32_t code[64] = {0};
    _Alignas(16) uint64_t stack[8] = {0};
    uint64_t site = (uint64_t)(uintptr_t)code;
    uint64_t stub = site + 8 * 4;
    O2nRewriteOptions opt = {.spin_entry = site + 256, .spin_count = site + 256};
    uint32_t insn = 0x08e0fc00u | size << 30 | rs << 16 | rn << 5 | rt;
    size_t used;
    assert(o2n_rewrite_emit(insn, site, stub, &opt, code + 8, 56, &used) == 0);
    /* B.NE takes the exit if the detector loses the incoming Z flag.
       Restore the original expected value, then return to the CAS site. */
    code[1] = 0x54000061u;
    code[2] = rs == 31 ? 0xd503201fu : 0xaa0603e0u | rs;
    code[3] = 0x17fffffdu;
    code[4] = 0xd65f03c0u;
    if (!waits) {
        code[2] = 0x910004a5u; /* add x5, x5, #1 */
    }
    O2nSpinRegs r = {.sp = (uint64_t)(uintptr_t)stack, .nzcv = 0x60000000};
    for (unsigned i = 0; i < 31; i++) {
        r.x[i] = i + 0x1234567800000000ull;
    }
    if (rs != 31) {
        r.x[6] = r.x[rs];
    }
    unsigned old = code[8] & 31, tmp = (code[8] >> 10) & 31;
    stack[0] = r.x[30];
    stack[4] = r.x[old];
    stack[5] = r.x[tmp];
    if (rn == 31) {
        unsigned addr = code[9] & 31;
        stack[6] = r.x[addr];
        r.x[addr] = r.sp + 64;
    }
    r.x[old] = 1;
    r.x[tmp] = 3;
    for (size_t i = 8; i < 8 + used; i++) {
        if ((code[i] & 0xfc000000u) == 0x94000000u) {
            r.pc = site + (i + 1) * 4;
        }
    }
    assert(r.pc);
    r.x[30] = r.pc;
    uint64_t found;
    assert(o2n_spin_waits(&r, &found) == waits && found == site);
    r.nzcv = 0;
    assert(!o2n_spin_waits(&r, &found));
    r.nzcv = 0x60000000;
    code[2] = 0xf9000020u; /* str x0, [x1]: cannot be a pure wait */
    assert(!o2n_spin_waits(&r, &found));
    assert(!o2n_spin_waits(NULL, &found) && !found);
    assert(!o2n_spin_waits(&r, NULL));
    assert(o2n_spin_ns(256) == 20000 && o2n_spin_ns(512) == 40000 &&
           o2n_spin_ns(8192) == 640000);
}

int main(void)
{
    const uint32_t load = 0xf9400020; /* ldr x0, [x1] */
    O2nSpinRegs invalid = {.pc = (uintptr_t)&load};
    assert(!o2n_spin_step(&invalid));
    assert(invalid.pc == (uintptr_t)&load);
    assert(!o2n_spin_step(NULL));
    size_t used = 1;
    assert(o2n_rewrite_emit(0xc8a07c22u, 4, 8, NULL, NULL, 1, &used) < 0 && !used);
    assert(o2n_rewrite_emit(0xc8a07c22u, 4, 8, NULL, NULL, 0, NULL) < 0);
    assert(!o2n_rewrite_spin_count(8, NULL, NULL, 0, &used) && !used);
    assert(!o2n_rewrite_spin_count(8, NULL, NULL, 0, NULL));
    O2nRewriteStats stats = {.cas = 1};
    o2n_rewrite_scan(NULL, 1, NULL, &stats);
    assert(!stats.cas);
    o2n_rewrite_spin_budget(NULL, NULL);
    const unsigned regs[] = {0, 1, 2, 16, 30, 31};
    for (unsigned op = 0; op <= 8; op++) {
        for (unsigned size = 0; size < 4; size++) {
            for (unsigned order = 0; order < 4; order++) {
                for (size_t s = 0; s < sizeof(regs) / sizeof(regs[0]); s++) {
                    for (size_t n = 0; n < sizeof(regs) / sizeof(regs[0]); n++) {
                        for (size_t t = 0; t < sizeof(regs) / sizeof(regs[0]); t++) {
                            check(op, size, order, regs[s], regs[n], regs[t]);
                        }
                    }
                }
            }
        }
    }
    for (unsigned size = 0; size < 4; size++) {
        for (unsigned order = 0; order < 4; order++) {
            for (unsigned rs = 0; rs < 32; rs++) {
                for (unsigned rn = 0; rn < 32; rn++) {
                    for (unsigned rt = 0; rt < 32; rt++) {
                        check_cas(size, order, rs, rn, rt, false);
                        check_cas(size, order, rs, rn, rt, true);
                    }
                }
            }
        }
        check_spin(0, 1, 2, size, true);
        check_spin(0, 31, 0, size, true);
        check_spin(0, 0, 2, size, true);
        check_spin(31, 1, 31, size, true);
        check_spin(31, 31, 31, size, true);
        check_spin(0, 1, 1, size, true);
        check_spin(9, 10, 11, size, true);
        check_spin(30, 1, 2, size, true);
        check_spin(0, 1, 2, size, false);
    }
    return 0;
}
