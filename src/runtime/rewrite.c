#include "o2n/rewrite.h"

#include "o2n/spinsleep.h"
#include "o2n/util.h"

/* --- encodings ----------------------------------------------------------- */

#define A64_NOP 0xD503201Fu
#define A64_RET 0xD65F03C0u
#define A64_CLREX 0xD5033F5Fu
#define A64_UDF 0x00000000u

#define REG_ZR 31
#define REG_SP 31

#define COND_EQ 0x0
#define COND_NE 0x1
#define COND_LO 0x3
#define COND_HI 0x8
#define COND_LT 0xB
#define COND_GT 0xC

static uint32_t e_ldxr(unsigned sz, bool acq, unsigned rt, unsigned rn)
{
    return 0x085F7C00u | (sz << 30) | (acq ? 1u << 15 : 0) | (rn << 5) | rt;
}

static uint32_t e_stxr(unsigned sz, bool rel, unsigned ws, unsigned rt, unsigned rn)
{
    return 0x08007C00u | (sz << 30) | (rel ? 1u << 15 : 0) | (ws << 16) | (rn << 5) | rt;
}

/* LDXP/LDAXP and STXP/STLXP: a pair of W (x == false) or X registers. */
static uint32_t e_ldxp(bool x, bool acq, unsigned rt, unsigned rt2, unsigned rn)
{
    return 0x887F0000u | (x ? 1u << 30 : 0) | (acq ? 1u << 15 : 0) | (rt2 << 10) | (rn << 5) | rt;
}

static uint32_t e_stxp(bool x, bool rel, unsigned ws, unsigned rt, unsigned rt2, unsigned rn)
{
    return 0x88200000u | (x ? 1u << 30 : 0) | (rel ? 1u << 15 : 0) | (ws << 16) | (rt2 << 10) |
           (rn << 5) | rt;
}

static uint32_t e_alu(uint32_t op32, bool sf, unsigned rd, unsigned rn, unsigned rm)
{
    return op32 | (sf ? 0x80000000u : 0) | (rm << 16) | (rn << 5) | rd;
}

#define OP_ADD 0x0B000000u
#define OP_BIC 0x0A200000u
#define OP_EOR 0x4A000000u
#define OP_ORR 0x2A000000u
#define OP_SUB 0x4B000000u
#define OP_SUBS 0x6B000000u

static uint32_t e_mov(bool sf, unsigned rd, unsigned rm)
{
    return e_alu(OP_ORR, sf, rd, REG_ZR, rm);
}

static uint32_t e_cmp(bool sf, unsigned rn, unsigned rm)
{
    return e_alu(OP_SUBS, sf, REG_ZR, rn, rm);
}

/* CCMP (register): flags of rn - rm if cond holds, else nzcv. */
static uint32_t e_ccmp(bool sf, unsigned rn, unsigned rm, unsigned nzcv, unsigned cond)
{
    return (sf ? 0xFA400000u : 0x7A400000u) | (rm << 16) | (cond << 12) | (rn << 5) | nzcv;
}

static uint32_t e_csel(bool sf, unsigned rd, unsigned rn, unsigned rm, unsigned cond)
{
    return (sf ? 0x9A800000u : 0x1A800000u) | (rm << 16) | (cond << 12) | (rn << 5) | rd;
}

/* sxtb/sxth/uxtb/uxth on W registers. */
static uint32_t e_ext(bool sign, unsigned sz, unsigned rd, unsigned rn)
{
    uint32_t base = sign ? 0x13000000u : 0x53000000u;
    uint32_t imms = sz == 0 ? 7 : 15;
    return base | (imms << 10) | (rn << 5) | rd;
}

static uint32_t e_stp_pre(unsigned rt, unsigned rt2, int off)
{
    return 0xA9800000u | (((uint32_t)(off / 8) & 0x7F) << 15) | (rt2 << 10) | (REG_SP << 5) | rt;
}

static uint32_t e_stp_off(unsigned rt, unsigned rt2, int off)
{
    return 0xA9000000u | (((uint32_t)(off / 8) & 0x7F) << 15) | (rt2 << 10) | (REG_SP << 5) | rt;
}

static uint32_t e_ldp_post(unsigned rt, unsigned rt2, int off)
{
    return 0xA8C00000u | (((uint32_t)(off / 8) & 0x7F) << 15) | (rt2 << 10) | (REG_SP << 5) | rt;
}

static uint32_t e_ldp_off(unsigned rt, unsigned rt2, int off)
{
    return 0xA9400000u | (((uint32_t)(off / 8) & 0x7F) << 15) | (rt2 << 10) | (REG_SP << 5) | rt;
}

static uint32_t e_ldr_off(unsigned rt, int off)
{
    return 0xF9400000u | ((uint32_t)(off / 8) << 10) | (REG_SP << 5) | rt;
}

static uint32_t e_str_off(unsigned rt, int off)
{
    return 0xF9000000u | ((uint32_t)(off / 8) << 10) | (REG_SP << 5) | rt;
}

static uint32_t e_stur(unsigned rt, int off)
{
    return 0xF8000000u | (((uint32_t)off & 0x1FFu) << 12) | (REG_SP << 5) | rt;
}

static uint32_t e_ldur(unsigned rt, int off)
{
    return 0xF8400000u | (((uint32_t)off & 0x1FFu) << 12) | (REG_SP << 5) | rt;
}

static uint32_t e_ldr_post(unsigned rt, int off)
{
    return 0xF8400400u | (((uint32_t)off & 0x1FFu) << 12) | (REG_SP << 5) | rt;
}

static uint32_t e_add_imm(unsigned rd, unsigned rn, unsigned imm12)
{
    return 0x91000000u | (imm12 << 10) | (rn << 5) | rd;
}

static uint32_t e_sub_imm(unsigned rd, unsigned rn, unsigned imm12)
{
    return 0xD1000000u | (imm12 << 10) | (rn << 5) | rd;
}

/* LDAR, or a plain LDR. */
static uint32_t e_load(unsigned sz, bool acq, unsigned rt, unsigned rn)
{
    return (acq ? 0x08DFFC00u : 0x39400000u) | (sz << 30) | (rn << 5) | rt;
}

static uint32_t e_movz(bool sf, unsigned rd, unsigned imm16)
{
    return (sf ? 0xD2800000u : 0x52800000u) | (imm16 << 5) | rd;
}

static uint32_t e_mul(unsigned rd, unsigned rn, unsigned rm)
{
    return 0x9B007C00u | (rm << 16) | (rn << 5) | rd;
}

static uint32_t e_udiv(unsigned rd, unsigned rn, unsigned rm)
{
    return 0x9AC00800u | (rm << 16) | (rn << 5) | rd;
}

#define E_MRS_NZCV(rt) (0xD53B4200u | (rt))
#define E_MSR_NZCV(rt) (0xD51B4200u | (rt))

/* --- classification ------------------------------------------------------ */

static bool is_lse_amo(uint32_t i)
{
    return (i & 0x3F200C00u) == 0x38200000u;
}

/* LD<op> with a signed or unsigned MAX or MIN. */
static bool is_amo_minmax(uint32_t i)
{
    return is_lse_amo(i) && !(i & 0x8000u) && (i & 0x4000u);
}

static bool is_cas(uint32_t i)
{
    return (i & 0x3FA07C00u) == 0x08A07C00u;
}

/* A CAS of 32 or 64 bits that stores what it compares with, or 0. */
static bool is_cas_load(uint32_t i)
{
    unsigned rs = (i >> 16) & 31, rn = (i >> 5) & 31, rt = i & 31;
    return is_cas(i) && i >> 30 >= 2 && (rt == rs || rt == REG_ZR) && rs != REG_ZR &&
           rs != rn && rn != REG_SP;
}

static bool is_casp(uint32_t i)
{
    return (i & 0xBFA07C00u) == 0x08207C00u;
}

static bool is_tick_read(uint32_t i)
{
    uint32_t base = i & 0xFFFFFFE0u;
    return (base == 0xD53BE020u || base == 0xD53BE040u) && (i & 31) != REG_ZR;
}

/* UDOT/SDOT Vd.{2S,4S}, Vn.{8B,16B}, Vm.{8B,16B} (FEAT_DotProd). */
static bool is_dot_vector(uint32_t i)
{
    return (i & 0x9FE0FC00u) == 0x0E809400u;
}

/* UDOT/SDOT Vd.{2S,4S}, Vn.{8B,16B}, Vm.4B[index]. */
static bool is_dot_element(uint32_t i)
{
    return (i & 0x9FC0F400u) == 0x0F80E000u;
}

/* FNEG Vd.{4H,8H}, Vn.{4H,8H} (FEAT_FP16). */
static bool is_fneg_half(uint32_t i)
{
    return (i & 0xBFFFFC00u) == 0x2EF8F800u;
}

int o2n_rewrite_classify(uint32_t i, const O2nRewriteOptions *opt)
{
    /* Pointer authentication. */
    if ((i & 0xFFFFFBFFu) == 0xD65F0BFFu) { /* RETAA, RETAB */
        return O2N_SITE_RET_PAC;
    }
    if ((i & 0xFEDFF800u) == 0xD61F0800u) { /* BRAA(Z), BRAB(Z), BLRAA(Z), BLRAB(Z) */
        return O2N_SITE_RET_PAC;
    }
    if ((i & 0xFFFFC000u) == 0xDAC10000u) { /* PAC*, AUT* register forms */
        return O2N_SITE_NOP;
    }
    if ((i & 0xFFFFFBE0u) == 0xDAC143E0u) { /* XPACI, XPACD */
        return O2N_SITE_NOP;
    }
    if ((i & 0xFFE0FC00u) == 0x9AC03000u) { /* PACGA: becomes MOVZ Xd, #0 */
        return O2N_SITE_NOP;
    }
    if ((i & 0xFF200400u) == 0xF8200400u) { /* LDRAA, LDRAB */
        return O2N_SITE_UNSUPPORTED;
    }
    if ((i & 0xFFFFFBFFu) == 0xD69F0BFFu) { /* ERETAA/ERETAB: EL1 only */
        return O2N_SITE_UNSUPPORTED;
    }

    /* Memory tagging. Tags are always zero on the A57. */
    if ((i & 0xFFE00C00u) == 0xD9200800u) { /* STG, signed offset, no writeback */
        return O2N_SITE_NOP;
    }
    if ((i & 0xFF200000u) == 0xD9200000u) { /* other STG/STZG/ST2G/STZ2G/LDG forms */
        return O2N_SITE_UNSUPPORTED;
    }
    if ((i & 0xFFE0F800u) == 0x9AC01000u) { /* IRG, GMI */
        return O2N_SITE_UNSUPPORTED;
    }
    if ((i & 0x7FC0C000u) == 0x51800000u) { /* ADDG, SUBG */
        return O2N_SITE_UNSUPPORTED;
    }
    if (i == 0xD50330FFu) { /* SB: a speculation barrier, no architectural effect */
        return O2N_SITE_NOP;
    }

    /* Atomics and RCpc. */
    if (is_lse_amo(i)) {
        unsigned o3 = (i >> 15) & 1, opc = (i >> 12) & 7;
        unsigned a = (i >> 23) & 1, r = (i >> 22) & 1, rs = (i >> 16) & 31;
        if (!o3) {
            return O2N_SITE_LSE; /* LD<op> */
        }
        if (opc == 0) {
            return O2N_SITE_LSE; /* SWP */
        }
        if (opc == 4 && a && !r && rs == 31) {
            return O2N_SITE_RCPC; /* LDAPR */
        }
        return O2N_SITE_UNSUPPORTED;
    }
    if (is_cas(i)) {
        return O2N_SITE_LSE;
    }
    if (is_casp(i)) {
        /* An odd Rs or Rt is CONSTRAINED UNPREDICTABLE: refuse it. */
        return ((i >> 16) | i) & 1 ? O2N_SITE_UNSUPPORTED : O2N_SITE_LSE;
    }
    if ((i & 0x3F200C00u) == 0x19000000u) { /* LDAPUR*, STLUR* */
        return O2N_SITE_UNSUPPORTED;
    }

    if ((i & 0xFFE0001Fu) == 0xD4000001u) {
        return O2N_SITE_SVC;
    }
    if (opt && opt->scale_ticks && is_tick_read(i)) {
        return O2N_SITE_TICK;
    }

    /* Vector instructions from after ARMv8.0. */
    if (is_dot_vector(i) || is_dot_element(i) || is_fneg_half(i)) {
        return O2N_SITE_SIMD;
    }
    return O2N_SITE_NONE;
}

uint32_t o2n_rewrite_inplace(uint32_t i)
{
    if ((i & 0xFFFFFBFFu) == 0xD65F0BFFu) {
        return A64_RET;
    }
    if ((i & 0xFEDFF800u) == 0xD61F0800u) {
        unsigned rn = (i >> 5) & 31;
        return ((i >> 21) & 1 ? 0xD63F0000u : 0xD61F0000u) | (rn << 5);
    }
    if ((i & 0xFFE0FC00u) == 0x9AC03000u) {
        /* PACGA's code is data the SDK stores beside saved registers
           (setjmp, fiber contexts) and compares with a code made again from
           the same registers later. Every code zero keeps each such pair
           equal. */
        return 0xD2800000u | (i & 31);
    }
    if (is_lse_amo(i)) { /* LDAPR{,B,H} -> LDAR{,B,H} */
        unsigned sz = i >> 30, rn = (i >> 5) & 31, rt = i & 31;
        return 0x08DFFC00u | (sz << 30) | (rn << 5) | rt;
    }
    return A64_NOP;
}

/* --- stub emission ------------------------------------------------------- */

typedef struct {
    uint32_t *out;
    size_t cap;
    size_t n;
    uint64_t base; /* runtime address of out[0] */
    bool overflow;
} Asm;

static void put(Asm *a, uint32_t w)
{
    if (a->n < a->cap) {
        a->out[a->n] = w;
    } else {
        a->overflow = true;
    }
    a->n++;
}

static uint64_t pc(const Asm *a)
{
    return a->base + a->n * 4;
}

/* `bits` is the immediate width minus one (25 for B): the reach is
 * +-2^bits instructions, +-2^(bits+2) bytes. */
static bool branch_ok(int64_t delta, unsigned bits)
{
    int64_t lim = (int64_t)1 << (bits + 2);
    return (delta & 3) == 0 && delta >= -lim && delta < lim;
}

static bool put_b(Asm *a, uint64_t target)
{
    int64_t d = (int64_t)(target - pc(a));
    if (!branch_ok(d, 25)) {
        return false;
    }
    put(a, 0x14000000u | ((uint32_t)(d >> 2) & 0x3FFFFFFu));
    return true;
}

static bool put_bl(Asm *a, uint64_t target)
{
    int64_t d = (int64_t)(target - pc(a));
    if (!branch_ok(d, 25)) {
        return false;
    }
    put(a, 0x94000000u | ((uint32_t)(d >> 2) & 0x3FFFFFFu));
    return true;
}

/* CBZ or CBNZ to a place not emitted yet: put_here sends it to the next word. */
static size_t put_cb(Asm *a, bool nz, bool sf, unsigned rt)
{
    size_t at = a->n;
    put(a, 0x34000000u | (sf ? 1u << 31 : 0) | (nz ? 1u << 24 : 0) | rt);
    return at;
}

static void put_here(Asm *a, size_t at)
{
    if (at < a->cap) {
        a->out[at] |= ((uint32_t)(a->n - at) & 0x7FFFFu) << 5;
    }
}

static void put_cbnz(Asm *a, bool sf, unsigned rt, uint64_t target)
{
    int64_t d = (int64_t)(target - pc(a));
    put(a, 0x35000000u | (sf ? 1u << 31 : 0) | (((uint32_t)(d >> 2) & 0x7FFFFu) << 5) | rt);
}

static void put_cbnz_w(Asm *a, unsigned rt, uint64_t target)
{
    put_cbnz(a, false, rt, target);
}

/* Scratch registers: caller-saved ones that are not the instruction's
 * operands. Every scratch is saved and restored by the stub. */
static int pick_scratch_mask(unsigned *out, int count, uint32_t avoid)
{
    static const unsigned pool[] = {9, 10, 11, 12, 13, 14, 15, 16, 17};
    int n = 0;
    for (size_t k = 0; k < O2N_ARRAY_SIZE(pool) && n < count; k++) {
        unsigned r = pool[k];
        if (avoid & (1u << r)) {
            continue;
        }
        out[n++] = r;
    }
    return n == count ? 0 : -1;
}

static int pick_scratch(unsigned *out, int count, unsigned avoid0, unsigned avoid1,
                        unsigned avoid2)
{
    return pick_scratch_mask(out, count, (1u << avoid0) | (1u << avoid1) | (1u << avoid2));
}

/* Saves `count` scratch registers in 16-byte pairs and returns the frame
 * size. An odd last register is stored next to XZR and reloaded with a single
 * LDR: LDP with Rt == Rt2 is CONSTRAINED UNPREDICTABLE, and the Cortex-A57
 * raises an undefined-instruction exception for it, while qemu and LLVM
 * accept it. */
static int save_scratch(Asm *a, const unsigned *regs, int count)
{
    int pairs = (count + 1) / 2;
    int frame = pairs * 16;
    for (int p = 0; p < pairs; p++) {
        unsigned r2 = p * 2 + 1 < count ? regs[p * 2 + 1] : REG_ZR;
        put(a, p == 0 ? e_stp_pre(regs[0], r2, -frame) : e_stp_off(regs[p * 2], r2, p * 16));
    }
    return frame;
}

static void restore_scratch(Asm *a, const unsigned *regs, int count, int frame)
{
    int pairs = (count + 1) / 2;
    for (int p = pairs - 1; p >= 0; p--) {
        bool single = p * 2 + 1 >= count;
        unsigned r1 = regs[p * 2];
        if (p == 0) {
            put(a, single ? e_ldr_post(r1, frame) : e_ldp_post(r1, regs[1], frame));
        } else {
            put(a, single ? e_ldr_off(r1, p * 16) : e_ldp_off(r1, regs[p * 2 + 1], p * 16));
        }
    }
}

/* ADD and EOR of 32 and 64 bits keep the new value only: the old one is got
 * back from it, so two scratch registers do. SWP needs no new value, and SET
 * and CLR load the old one straight into Rt when the loop does not need what
 * is there. */
static bool emit_lse_amo(Asm *a, uint32_t i, uint64_t ret)
{
    unsigned sz = i >> 30, acq = (i >> 23) & 1, rel = (i >> 22) & 1;
    unsigned rs = (i >> 16) & 31, o3 = (i >> 15) & 1, opc = (i >> 12) & 7;
    unsigned rn = (i >> 5) & 31, rt = i & 31;
    bool swp = o3 != 0;
    bool minmax = is_amo_minmax(i);
    bool sf = sz == 3;
    bool narrow = sz < 2;
    bool undo = !swp && !narrow && (opc == 0 || opc == 2);
    bool direct = !swp && !undo && !minmax && rt != REG_ZR && rt != rs && rt != rn;

    unsigned r[8];
    int count = (swp || undo || direct ? 2 : 3) + (rn == REG_SP) + (minmax ? 1 : 0) +
                (minmax && narrow ? 2 : 0);
    if (pick_scratch(r, count, rs, rt, rn) != 0) {
        return false;
    }
    int k = 0;
    unsigned t_st = r[k++];
    unsigned t_old = direct ? rt : r[k++];
    unsigned t_new = undo ? t_old : swp ? rs : r[k];
    k += !undo && !swp;
    unsigned t_addr = rn == REG_SP ? r[k++] : rn;
    unsigned t_flags = minmax ? r[k++] : 0;
    unsigned t_ca = minmax && narrow ? r[k++] : 0;
    unsigned t_cb = minmax && narrow ? r[k++] : 0;

    int frame = save_scratch(a, r, count);
    if (rn == REG_SP) {
        put(a, e_add_imm(t_addr, REG_SP, (unsigned)frame));
    }
    if (minmax) {
        put(a, E_MRS_NZCV(t_flags));
    }
    uint64_t loop = pc(a);
    put(a, e_ldxr(sz, acq, t_old, t_addr));
    if (!swp) {
        switch (opc) {
        case 0:
            put(a, e_alu(OP_ADD, sf, t_new, t_old, rs));
            break;
        case 1:
            put(a, e_alu(OP_BIC, sf, t_new, t_old, rs));
            break;
        case 2:
            put(a, e_alu(OP_EOR, sf, t_new, t_old, rs));
            break;
        case 3:
            put(a, e_alu(OP_ORR, sf, t_new, t_old, rs));
            break;
        default: {
            bool sign = opc == 4 || opc == 5;
            static const unsigned cond[4] = {COND_GT, COND_LT, COND_HI, COND_LO};
            if (narrow) {
                if (sign) {
                    put(a, e_ext(true, sz, t_ca, t_old));
                } else {
                    put(a, e_mov(false, t_ca, t_old)); /* already zero-extended */
                }
                put(a, e_ext(sign, sz, t_cb, rs));
                put(a, e_cmp(false, t_ca, t_cb));
            } else {
                put(a, e_cmp(sf, t_old, rs));
            }
            put(a, e_csel(sf, t_new, t_old, rs, cond[opc - 4]));
            break;
        }
        }
    }
    put(a, e_stxr(sz, rel, t_st, t_new, t_addr));
    put_cbnz_w(a, t_st, loop);
    if (undo && rt != REG_ZR) {
        put(a, e_alu(opc == 0 ? OP_SUB : OP_EOR, sf, rt, t_new, rs));
    } else if (!undo && !direct && rt != REG_ZR) {
        put(a, e_mov(sf, rt, t_old));
    }
    if (minmax) {
        put(a, E_MSR_NZCV(t_flags));
    }
    restore_scratch(a, r, count, frame);
    return put_b(a, ret);
}

/* The counter of a module's failed CAS tries (o2n/spinsleep.h). A stub calls
 * it after a try that failed, with its return address in x30 and, at the
 * stack pointer, the game's x30, the address and the value found. The
 * counter's state (O2nSpinState) lies below the stack pointer: nothing
 * there is the game's (AAPCS64 has no red zone), a call the game makes
 * between two tries overwrites it, and then the count starts again. */
static const uint32_t k_spin_count[] = {
    0xA9BE07E0u, /*     stp   x0, x1, [sp, #-32]! */
    0xA9010FE2u, /*     stp   x2, x3, [sp, #16] */
    0xA94287E0u, /*     ldp   x0, x1, [sp, #40]    the address, the value found */
    0xA97E0FE2u, /*     ldp   x2, x3, [sp, #-32]   the last failed try's */
    0xEB02001Fu, /*     cmp   x0, x2 */
    0xFA430020u, /*     ccmp  x1, x3, #0, eq */
    0xF85F03E2u, /*     ldur  x2, [sp, #-16]       the tries before it */
    0x9A8217E2u, /*     csinc x2, xzr, x2, ne      one more, or none */
    0xA93E07E0u, /*     stp   x0, x1, [sp, #-32] */
    0xF81F03E2u, /*     stur  x2, [sp, #-16] */
    0xB40000A2u, /*     cbz   x2, 1f */
    0xF2401C5Fu, /*     tst   x2, #O2N_SPIN_TRIES - 1 */
    0x54000061u, /*     b.ne  1f */
    0x58FFFE23u, /*     ldr   x3, the literal before the counter */
    0xD61F0060u, /*     br    x3                   o2n_spin_entry */
    0xA9410FE2u, /* 1:  ldp   x2, x3, [sp, #16] */
    0xA8C207E0u, /*     ldp   x0, x1, [sp], #32 */
    0xD65F03C0u, /*     ret */
};
#define SPIN_LIT_WORDS 2u
_Static_assert(O2N_SPIN_TRIES == 256, "the tst above");
_Static_assert(O2N_ARRAY_SIZE(k_spin_count) + SPIN_LIT_WORDS + 1 == O2N_REWRITE_SPIN_WORDS,
               "the counter, its literal and the literal's alignment");

/* A stub's call of it: the 32 bytes pushed, and from a stack pointer `frame`
 * bytes above that push the place of O2nSpinState.addr, value, tries. */
#define SPIN_CALL 32
#define SPIN_STATE_AT(frame) (-(frame) - SPIN_CALL - 32 - (int)sizeof(O2nSpinState))
_Static_assert(offsetof(O2nSpinState, addr) == 0 && offsetof(O2nSpinState, value) == 8,
               "the stubs write both with one STP");
#define SPIN_TRIES_AT(frame) (SPIN_STATE_AT(frame) + (int)offsetof(O2nSpinState, tries))

uint64_t o2n_rewrite_spin_count(uint64_t addr, const O2nRewriteOptions *opt, uint32_t *out,
                                size_t cap, size_t *used)
{
    Asm a = {out, cap, 0, addr, false};
    if (pc(&a) & 7) {
        put(&a, A64_UDF);
    }
    put(&a, (uint32_t)opt->spin_entry);
    put(&a, (uint32_t)(opt->spin_entry >> 32));
    uint64_t at = pc(&a);
    for (size_t k = 0; k < O2N_ARRAY_SIZE(k_spin_count); k++) {
        put(&a, k_spin_count[k]);
    }
    *used = a.n;
    return a.overflow ? 0 : at;
}

/* A CAS that stores what it compares with (Rt is Rs, or XZR while Rs holds 0)
 * leaves memory as it was: engines read an atomic that way. Rs is the only
 * register this needs while it holds 0.
 * A value other than 0: the try fails, and a failed CAS is a load, so one
 * load answers it. The value 0: the CAS works and stores 0. The store orders
 * the thread's writes before it with what other threads write there next, so
 * it stays; Rs, 0 again, takes the store's status.
 * The rest goes on to the whole stub, with Rs as it came: Rs not 0, and the
 * third try in a row at one address, which may be a wait and has to be
 * counted. The state's address says so: Rn + 1 after the first try, Rn after
 * the second; its tries are 0 after both. */
static void put_cas_load(Asm *a, uint32_t i, uint64_t ret, bool spin, int frame, size_t to_full[2])
{
    unsigned sz = i >> 30, rs = (i >> 16) & 31, rn = (i >> 5) & 31;
    bool sf = sz == 3, acq = (i >> 22) & 1, rel = (i >> 15) & 1;
    size_t second = 0;

    to_full[0] = put_cb(a, true, sf, rs);
    if (spin) {
        put(a, e_ldur(rs, SPIN_STATE_AT(frame)));
        put(a, e_alu(OP_SUB, true, rs, rs, rn));
        to_full[1] = put_cb(a, false, true, rs);
        put(a, e_sub_imm(rs, rs, 1));
        second = put_cb(a, false, true, rs);
        put(a, e_add_imm(rs, rn, 1));
        put(a, e_stp_off(rs, REG_ZR, SPIN_STATE_AT(frame)));
    }
    uint64_t load = pc(a);
    put(a, e_load(sz, acq, rs, rn));
    size_t zero = put_cb(a, false, sf, rs);
    (void)put_b(a, ret);
    if (spin) {
        put_here(a, second);
        put(a, e_stp_off(rn, REG_ZR, SPIN_STATE_AT(frame)));
        (void)put_b(a, load);
    }
    put_here(a, zero);
    uint64_t loop = pc(a);
    put(a, e_ldxr(sz, acq, rs, rn));
    put_cbnz(a, sf, rs, load); /* another thread's value since the load */
    put(a, e_stxr(sz, rel, rs, REG_ZR, rn));
    put_cbnz(a, false, rs, loop);
    (void)put_b(a, ret);
}

/* spin: the module's counter of failed tries (0: none). A try that works
 * clears the count, so the tries counted are of one wait. A try that fails at
 * another address than the one before starts the count here, as the counter
 * would. */
static bool emit_cas(Asm *a, uint32_t i, uint64_t ret, uint64_t spin)
{
    unsigned sz = i >> 30, acq = (i >> 22) & 1, rel = (i >> 15) & 1;
    unsigned rs = (i >> 16) & 31, rn = (i >> 5) & 31, rt = i & 31;
    bool sf = sz == 3;
    bool narrow = sz < 2;

    unsigned r[8];
    int count = 2 + (rn == REG_SP) + (narrow ? 1 : 0);
    if (pick_scratch(r, count, rs, rt, rn) != 0) {
        return false;
    }
    unsigned t_old = r[0], t_st = r[1];
    int k = 2;
    unsigned t_addr = rn == REG_SP ? r[k++] : rn;
    unsigned t_cmp = narrow ? r[k++] : rs;
    const int frame = (count + 1) / 2 * 16;

    if (is_cas_load(i)) {
        size_t to_full[2] = {SIZE_MAX, SIZE_MAX};
        put_cas_load(a, i, ret, spin != 0, frame, to_full);
        for (int n = 0; n < 2; n++) {
            put_here(a, to_full[n]);
        }
    }
    (void)save_scratch(a, r, count);
    if (rn == REG_SP) {
        put(a, e_add_imm(t_addr, REG_SP, (unsigned)frame));
    }
    if (narrow) {
        put(a, e_ext(false, sz, t_cmp, rs));
    }
    uint64_t loop = pc(a);
    put(a, e_ldxr(sz, acq, t_old, t_addr));
    put(a, e_alu(OP_EOR, sf, t_st, t_old, t_cmp));
    size_t fail = put_cb(a, true, sf, t_st);
    put(a, e_stxr(sz, rel, t_st, rt, t_addr));
    put_cbnz_w(a, t_st, loop);
    if (spin) {
        put(a, e_stur(REG_ZR, SPIN_TRIES_AT(0)));
    }
    uint64_t done = pc(a);
    if (rs != REG_ZR) {
        put(a, e_mov(sf, rs, t_old));
    }
    restore_scratch(a, r, count, frame);
    bool ok = put_b(a, ret);

    put_here(a, fail);
    put(a, A64_CLREX);
    if (!spin) {
        return put_b(a, done) && ok;
    }
    put(a, e_ldur(t_st, SPIN_STATE_AT(0)));
    put(a, e_alu(OP_SUB, true, t_st, t_st, t_addr));
    size_t again = put_cb(a, false, true, t_st);
    put(a, e_stp_off(t_addr, t_old, SPIN_STATE_AT(0)));
    put(a, e_stur(REG_ZR, SPIN_TRIES_AT(0)));
    ok = put_b(a, done) && ok;
    put_here(a, again);
    put(a, E_MRS_NZCV(t_st)); /* the counter compares */
    put(a, e_stp_pre(30, t_addr, -SPIN_CALL));
    put(a, e_str_off(t_old, 16));
    ok = put_bl(a, spin) && ok;
    put(a, e_ldr_post(30, SPIN_CALL));
    put(a, E_MSR_NZCV(t_st));
    /* The stub's end once more: o2n_spin_waits takes the first B after the
       call for the way back to the game. */
    if (rs != REG_ZR) {
        put(a, e_mov(sf, rs, t_old));
    }
    restore_scratch(a, r, count, frame);
    return put_b(a, ret) && ok;
}

/* CASP{,A,L,AL} Rs, Rs+1, Rt, Rt+1, [Rn]: compares the pair in memory with
 * Rs:Rs+1 and stores Rt:Rt+1 when they are equal; Rs:Rs+1 always gets the old
 * pair. An LDXP is single-copy atomic only together with a successful STXP,
 * so a failed compare stores the pair it read back (what libatomic does for
 * 128-bit loads on ARMv8.0). CASP needs write access either way. Register 31
 * in a pair (Rs or Rt = 30) is XZR. */
static bool emit_casp(Asm *a, uint32_t i, uint64_t ret)
{
    bool x = (i >> 30) & 1;
    unsigned acq = (i >> 22) & 1, rel = (i >> 15) & 1;
    unsigned rs = (i >> 16) & 31, rn = (i >> 5) & 31, rt = i & 31;
    unsigned rs2 = rs + 1, rt2 = rt + 1;
    if ((rs | rt) & 1) {
        return false;
    }

    unsigned r[8];
    int count = 4 + (rn == REG_SP);
    uint32_t avoid = (1u << rs) | (1u << rs2) | (1u << rt) | (1u << rt2) | (1u << rn);
    if (pick_scratch_mask(r, count, avoid) != 0) {
        return false;
    }
    unsigned t_lo = r[0], t_hi = r[1], t_st = r[2], t_flags = r[3];
    unsigned t_addr = rn == REG_SP ? r[4] : rn;

    int frame = save_scratch(a, r, count);
    if (rn == REG_SP) {
        put(a, e_add_imm(t_addr, REG_SP, (unsigned)frame));
    }
    put(a, E_MRS_NZCV(t_flags));
    uint64_t loop = pc(a);
    put(a, e_ldxp(x, acq, t_lo, t_hi, t_addr));
    put(a, e_cmp(x, t_lo, rs));
    put(a, e_ccmp(x, t_hi, rs2, 0, COND_EQ));
    uint64_t bne_at = pc(a);
    put(a, 0); /* b.ne fail, patched below */
    put(a, e_stxp(x, rel, t_st, rt, rt2, t_addr));
    put_cbnz_w(a, t_st, loop);
    uint64_t b_done_at = pc(a);
    put(a, 0); /* b done */
    uint64_t fail = pc(a);
    put(a, e_stxp(x, rel, t_st, t_lo, t_hi, t_addr));
    put_cbnz_w(a, t_st, loop);
    uint64_t done = pc(a);
    put(a, e_mov(x, rs, t_lo));
    put(a, e_mov(x, rs2, t_hi));
    put(a, E_MSR_NZCV(t_flags));
    restore_scratch(a, r, count, frame);
    bool ok = put_b(a, ret);

    size_t bne_idx = (size_t)((bne_at - a->base) / 4);
    size_t bd_idx = (size_t)((b_done_at - a->base) / 4);
    if (bne_idx < a->cap) {
        a->out[bne_idx] = 0x54000000u | ((((uint32_t)((fail - bne_at) >> 2)) & 0x7FFFFu) << 5) |
                          COND_NE;
    }
    if (bd_idx < a->cap) {
        a->out[bd_idx] = 0x14000000u | ((uint32_t)((done - b_done_at) >> 2) & 0x3FFFFFFu);
    }
    return ok;
}

static bool emit_tick(Asm *a, uint32_t i, uint64_t ret)
{
    unsigned rd = i & 31;
    unsigned r[2];
    if (pick_scratch(r, 2, rd, rd, rd) != 0) {
        return false;
    }
    put(a, i); /* the original counter read */
    put(a, e_stp_pre(r[0], r[1], -16));
    put(a, e_movz(true, r[0], 625));
    put(a, e_mul(rd, rd, r[0]));
    put(a, e_movz(true, r[0], 384));
    put(a, e_udiv(rd, rd, r[0]));
    put(a, e_ldp_post(r[0], r[1], 16));
    return put_b(a, ret);
}

/* Two vector registers, v16 up, that are none of the instruction's. */
static void pick_vscratch(unsigned *t, unsigned a, unsigned b, unsigned c)
{
    int n = 0;
    for (unsigned r = 16; n < 2; r++) {
        if (r != a && r != b && r != c) {
            t[n++] = r;
        }
    }
}

#define E_STP_Q_PRE32(t0, t1) (0xADBF03E0u | ((t1) << 10) | (t0))  /* stp q,q,[sp,#-32]! */
#define E_LDP_Q_POST32(t0, t1) (0xACC103E0u | ((t1) << 10) | (t0)) /* ldp q,q,[sp],#32 */
#define E_STR_Q_PRE16(t) (0x3C9F0FE0u | (t))                       /* str q,[sp,#-16]! */
#define E_LDR_Q_POST16(t) (0x3CC107E0u | (t))                      /* ldr q,[sp],#16 */

/* UDOT/SDOT: each 32-bit lane of Vd gains the sum of four byte products.
 * xMULL/xMULL2 make the sixteen 16-bit products (255 * 255 and -128 * -128
 * fit), xADDLP adds neighbours into 32 bits, ADDP the next neighbours: lane
 * k then holds bytes 4k..4k+3. FNEG on half precision flips bit 15 of each
 * lane. Scratch vector registers are saved below SP and restored. */
static bool emit_simd(Asm *a, uint32_t i, uint64_t ret)
{
    unsigned q = (i >> 30) & 1, rn = (i >> 5) & 31, rd = i & 31;
    unsigned t[2];
    if (is_fneg_half(i)) {
        pick_vscratch(t, rd, rn, rn);
        put(a, E_STR_Q_PRE16(t[0]));
        put(a, 0x4F04A400u | t[0]); /* movi t0.8h, #0x80, lsl #8 */
        put(a, 0x2E201C00u | (q << 30) | (t[0] << 16) | (rn << 5) | rd); /* eor */
        put(a, E_LDR_Q_POST16(t[0]));
        return put_b(a, ret);
    }
    const bool element = is_dot_element(i);
    const unsigned u = (i >> 29) & 1;
    const unsigned rm = (i >> 16) & 31; /* by element: M:Rm */
    pick_vscratch(t, rd, rn, rm);
    put(a, E_STP_Q_PRE32(t[0], t[1]));
    unsigned m = rm;
    if (element) {
        const unsigned index = (((i >> 11) & 1) << 1) | ((i >> 21) & 1);
        put(a, 0x4E040400u | (index << 19) | (rm << 5) | t[1]); /* dup t1.4s, vm.s[index] */
        m = t[1];
    }
    const uint32_t mull = u ? 0x2E20C000u : 0x0E20C000u;
    const uint32_t addlp = u ? 0x6E602800u : 0x4E602800u;
    put(a, mull | (m << 16) | (rn << 5) | t[0]); /* xmull t0.8h, vn.8b, m.8b */
    if (q) {
        put(a, mull | (1u << 30) | (m << 16) | (rn << 5) | t[1]); /* xmull2 t1.8h */
        put(a, addlp | (t[0] << 5) | t[0]);                         /* xaddlp t0.4s */
        put(a, addlp | (t[1] << 5) | t[1]);                         /* xaddlp t1.4s */
        put(a, 0x4EA0BC00u | (t[1] << 16) | (t[0] << 5) | t[0]);    /* addp t0, t0, t1 */
    } else {
        put(a, addlp | (t[0] << 5) | t[0]);                         /* xaddlp t0.4s */
        put(a, 0x4EA0BC00u | (t[0] << 16) | (t[0] << 5) | t[0]);    /* addp t0, t0, t0 */
    }
    put(a, 0x0EA08400u | (q << 30) | (t[0] << 16) | (rd << 5) | rd); /* add vd, vd, t0 */
    put(a, E_LDP_Q_POST32(t[0], t[1]));
    return put_b(a, ret);
}

static bool emit_svc(Asm *a, uint32_t i, uint64_t ret, uint64_t gate)
{
    unsigned imm = (i >> 5) & 0xFFFF;
    /* Literal first (8-byte aligned by the caller), code after it. */
    put(a, (uint32_t)gate);
    put(a, (uint32_t)(gate >> 32));
    put(a, e_stp_pre(29, 30, -16));
    put(a, e_movz(false, 16, imm));
    put(a, 0x58000000u | ((((uint32_t)-4) & 0x7FFFFu) << 5) | 17); /* ldr x17, lit */
    put(a, 0xD63F0000u | (17u << 5));                            /* blr x17 */
    put(a, e_ldp_post(29, 30, 16));
    return put_b(a, ret);
}

size_t o2n_rewrite_stub_words(uint32_t insn, const O2nRewriteOptions *opt)
{
    switch (o2n_rewrite_classify(insn, opt)) {
    case O2N_SITE_LSE:
        if (is_cas(insn)) {
            return is_cas_load(insn) ? 44 : 31;
        }
        return is_casp(insn) || is_amo_minmax(insn) ? 24 : 11;
    case O2N_SITE_SVC:
        return 9 + 1; /* + alignment pad */
    case O2N_SITE_TICK:
        return 8;
    case O2N_SITE_SIMD:
        return 10;
    default:
        return 0;
    }
}

long o2n_rewrite_emit(uint32_t insn, uint64_t site_addr, uint64_t stub_addr,
                      const O2nRewriteOptions *opt, uint32_t *out, size_t cap, size_t *used)
{
    Asm a = {out, cap, 0, stub_addr, false};
    uint64_t ret = site_addr + 4;
    long entry = 0;
    bool ok;
    switch (o2n_rewrite_classify(insn, opt)) {
    case O2N_SITE_LSE:
        ok = is_casp(insn)  ? emit_casp(&a, insn, ret)
             : is_cas(insn) ? emit_cas(&a, insn, ret, opt ? opt->spin_count : 0)
                            : emit_lse_amo(&a, insn, ret);
        break;
    case O2N_SITE_TICK:
        ok = emit_tick(&a, insn, ret);
        break;
    case O2N_SITE_SIMD:
        ok = emit_simd(&a, insn, ret);
        break;
    case O2N_SITE_SVC:
        if (pc(&a) & 7) {
            put(&a, A64_UDF);
        }
        entry = (long)a.n + 2;
        ok = emit_svc(&a, insn, ret, opt ? opt->gate_entry : 0);
        break;
    default:
        ok = false;
        break;
    }
    *used = a.n;
    if (!ok || a.overflow) {
        return -1;
    }
    return entry;
}

void o2n_rewrite_scan(const uint32_t *text, size_t words, const O2nRewriteOptions *opt,
                      O2nRewriteStats *st)
{
    o2n_memset(st, 0, sizeof(*st));
    for (size_t k = 0; k < words; k++) {
        uint32_t i = text[k];
        int kind = o2n_rewrite_classify(i, opt);
        if (kind == O2N_SITE_NONE) {
            continue;
        }
        if (kind == O2N_SITE_UNSUPPORTED) {
            if (!st->unsupported) {
                st->first_unsupported_off = (uint32_t)(k * 4);
                st->first_unsupported_insn = i;
            }
            st->unsupported++;
            continue;
        }
        st->sites[kind]++;
        st->cas += is_cas(i);
        st->patch_words += o2n_rewrite_stub_words(i, opt);
        if (kind == O2N_SITE_SVC) {
            unsigned imm = (i >> 5) & 0xFF;
            st->svc_seen[imm / 8] |= (uint8_t)(1u << (imm % 8));
        }
    }
    if (st->cas && opt && opt->spin_entry) {
        st->patch_words += O2N_REWRITE_SPIN_WORDS;
    }
}

/* Puts the module's counter of failed tries into area a (a->spin_count).
   Its CAS stubs there call it, so each area they are in has its own. */
static bool spin_counter(O2nRewriteTarget *a, const O2nRewriteOptions *opt)
{
    size_t used = 0;
    a->spin_count = o2n_rewrite_spin_count(a->patch_addr + a->patch_used * 4, opt,
                                           a->patch + a->patch_used, a->patch_cap - a->patch_used,
                                           &used);
    a->patch_used += a->spin_count ? used : 0;
    return a->spin_count != 0;
}

int o2n_rewrite_apply(O2nRewriteTarget *t, const O2nRewriteOptions *opt, O2nRewriteStats *st,
                      char *err, size_t errsz)
{
    o2n_rewrite_scan(t->text, t->text_words, opt, st);
    if (st->unsupported) {
        o2n_snprintf(err, errsz,
                     "%u unsupported instruction(s); first %08x at text+0x%x",
                     st->unsupported, st->first_unsupported_insn, st->first_unsupported_off);
        return -1;
    }
    size_t used_before = 0, used_after = 0;
    for (O2nRewriteTarget *a = t; a; a = a->next) {
        used_before += a->patch_used;
        a->spin_count = 0;
    }
    O2nRewriteOptions with = {0};
    if (opt) {
        with = *opt;
    }
    const bool spin = opt && st->cas && opt->spin_entry;
    if (spin && !t->next && !spin_counter(t, opt)) {
        o2n_snprintf(err, errsz, "patch area full at the counter of failed tries");
        return -1;
    }
    for (size_t k = 0; k < t->text_words; k++) {
        uint32_t i = t->text[k];
        int kind = o2n_rewrite_classify(i, opt);
        if (kind < 0) {
            continue;
        }
        if (kind == O2N_SITE_RET_PAC || kind == O2N_SITE_NOP || kind == O2N_SITE_RCPC) {
            t->text[k] = o2n_rewrite_inplace(i);
            continue;
        }
        uint64_t site = t->text_addr + k * 4;
        O2nRewriteTarget *a = o2n_rewrite_area(t, site);
        if (spin && is_cas(i) && !a->spin_count && !spin_counter(a, opt)) {
            o2n_snprintf(err, errsz, "patch area full at the counter of failed tries");
            return -1;
        }
        with.spin_count = a->spin_count;
        uint64_t stub = a->patch_addr + a->patch_used * 4;
        size_t used = 0;
        long entry = o2n_rewrite_emit(i, site, stub, &with, a->patch + a->patch_used,
                                      a->patch_cap - a->patch_used, &used);
        if (entry < 0) {
            o2n_snprintf(err, errsz, "cannot emit stub for %08x at text+0x%zx (%s)", i, k * 4,
                         a->patch_used + used > a->patch_cap ? "patch area full"
                                                             : "out of branch range");
            return -1;
        }
        int64_t d = (int64_t)(stub + (uint64_t)entry * 4 - site);
        if (!branch_ok(d, 25)) {
            o2n_snprintf(err, errsz, "stub for text+0x%zx is out of branch range", k * 4);
            return -1;
        }
        t->text[k] = 0x14000000u | ((uint32_t)(d >> 2) & 0x3FFFFFFu);
        a->patch_used += used;
    }
    for (const O2nRewriteTarget *a = t; a; a = a->next) {
        used_after += a->patch_used;
    }
    st->patch_words = used_after - used_before;
    return 0;
}

const char *o2n_site_kind_name(int kind)
{
    static const char *const names[O2N_SITE_KINDS] = {"ret_pac", "nop",  "rcpc", "lse",
                                                      "svc",     "tick", "simd"};
    if (kind >= 0 && kind < O2N_SITE_KINDS) {
        return names[kind];
    }
    return kind == O2N_SITE_UNSUPPORTED ? "unsupported" : "none";
}
