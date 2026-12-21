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

static uint32_t e_alu(uint32_t op32, bool sf, unsigned rd, unsigned rn, unsigned rm)
{
    return op32 | (sf ? 0x80000000u : 0) | (rm << 16) | (rn << 5) | rd;
}

#define OP_ADD 0x0B000000u
#define OP_BIC 0x0A200000u
#define OP_EOR 0x4A000000u
#define OP_ORR 0x2A000000u
#define OP_SUBS 0x6B000000u

static uint32_t e_mov(bool sf, unsigned rd, unsigned rm)
{
    return e_alu(OP_ORR, sf, rd, REG_ZR, rm);
}

static uint32_t e_cmp(bool sf, unsigned rn, unsigned rm)
{
    return e_alu(OP_SUBS, sf, REG_ZR, rn, rm);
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

static uint32_t e_ldr_post(unsigned rt, int off)
{
    return 0xF8400400u | (((uint32_t)off & 0x1FFu) << 12) | (REG_SP << 5) | rt;
}

static uint32_t e_add_imm(unsigned rd, unsigned rn, unsigned imm12)
{
    return 0x91000000u | (imm12 << 10) | (rn << 5) | rd;
}

static uint32_t e_movz(bool sf, unsigned rd, unsigned imm16)
{
    return (sf ? 0xD2800000u : 0x52800000u) | (imm16 << 5) | rd;
}

static uint32_t e_mul(unsigned rd, unsigned rn, unsigned rm)
{
    return 0x9B007C00u | (rm << 16) | (rn << 5) | rd;
}

static uint32_t e_umulh(unsigned rd, unsigned rn, unsigned rm)
{
    return 0x9BC07C00u | (rm << 16) | (rn << 5) | rd;
}

static uint32_t e_lsr(unsigned rd, unsigned rn, unsigned shift)
{
    return 0xD340FC00u | (shift << 16) | (rn << 5) | rd;
}

static uint32_t e_madd(unsigned rd, unsigned rn, unsigned rm, unsigned ra, bool sub)
{
    return 0x9B000000u | (sub ? 0x8000u : 0) | (rm << 16) | (ra << 10) | (rn << 5) | rd;
}

#define E_MRS_NZCV(rt) (0xD53B4200u | (rt))
#define E_MSR_NZCV(rt) (0xD51B4200u | (rt))

/* --- classification ------------------------------------------------------ */

static bool is_lse_amo(uint32_t i)
{
    return (i & 0x3F200C00u) == 0x38200000u;
}

static bool is_cas(uint32_t i)
{
    return (i & 0x3FA07C00u) == 0x08A07C00u;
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
    if ((i & 0xFFE0FC00u) == 0x9AC03000u) { /* PACGA */
        return O2N_SITE_PACGA;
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
        /* Both register pairs must start at an even register. */
        return (i & 0x10001u) ? O2N_SITE_UNSUPPORTED : O2N_SITE_LSE;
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
        /* XZR discards the result and PACGA has no flag effects. Live
           destinations require the authenticated trampoline in apply. */
        return (i & 31) == REG_ZR ? A64_NOP : i;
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

/* The absolute trampoline address is a nearby, aligned literal. */
static void put_call_literal(Asm *a, unsigned rt, uint64_t literal)
{
    int64_t d = (int64_t)(literal - pc(a));
    put(a, 0x58000000u | (((uint32_t)(d / 4) & 0x7FFFFu) << 5) | rt);
    put(a, 0xD63F0000u | (rt << 5));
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

static void put_cbnz_w(Asm *a, unsigned rt, uint64_t target)
{
    int64_t d = (int64_t)(target - pc(a));
    put(a, 0x35000000u | (((uint32_t)(d >> 2) & 0x7FFFFu) << 5) | rt);
}

/* Scratch registers: caller-saved ones that are not the instruction's
 * operands. Every scratch is saved and restored by the stub. */
static int pick_scratch(unsigned *out, int count, uint32_t avoid)
{
    static const unsigned pool[] = {9, 10, 11, 12, 13, 14, 15, 16, 17, 8, 7, 6};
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

/* Saves `count` scratch registers in 16-byte pairs and returns the frame
 * size. An odd last register is stored next to XZR and reloaded with a single
 * LDR: LDP with Rt == Rt2 is CONSTRAINED UNPREDICTABLE, and the Cortex-A57
 * raises an undefined-instruction exception for it (seen on hardware), while
 * qemu and LLVM accept it. */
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

static bool emit_lse_amo(Asm *a, uint32_t i, uint64_t ret)
{
    unsigned sz = i >> 30, acq = (i >> 23) & 1, rel = (i >> 22) & 1;
    unsigned rs = (i >> 16) & 31, o3 = (i >> 15) & 1, opc = (i >> 12) & 7;
    unsigned rn = (i >> 5) & 31, rt = i & 31;
    bool swp = o3 != 0;
    bool minmax = !swp && opc >= 4;
    bool sf = sz == 3;
    bool narrow = sz < 2;

    /* Keep the address and source intact until STXR succeeds. LDXR already
       zero-extends B/H/W loads, and the narrow stores truncate the ALU result. */
    bool copy_old = rt != REG_ZR && (minmax || rt == rn || rt == rs);
    bool save_old = copy_old || (rt == REG_ZR && !swp);
    bool separate_new = !swp && (minmax || rt != REG_ZR);
    unsigned r[8];
    int count = 1 + save_old + separate_new + (rn == REG_SP) + minmax +
                (minmax && narrow ? 2 : 0);
    if (pick_scratch(r, count, (1u << rs) | (1u << rt) | (1u << rn)) != 0) {
        return false;
    }
    int k = 0;
    unsigned t_old = save_old ? r[k++] : rt;
    unsigned t_new = separate_new ? r[k++] : t_old;
    unsigned t_st = r[k++];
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
    /* An LSE load to ZR has no acquire semantics, even with A set. */
    put(a, e_ldxr(sz, acq && rt != REG_ZR, t_old, t_addr));
    unsigned src = t_new;
    if (swp) {
        src = rs;
    } else {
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
    put(a, e_stxr(sz, rel, t_st, src, t_addr));
    put_cbnz_w(a, t_st, loop);
    if (copy_old) {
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
 * between two tries overwrites it, and then the count starts again.
 * Like the CAS stub, this counter leaves NZCV alone. Only spin_asm.s,
 * invoked once per O2N_SPIN_TRIES, saves the flags across its C call. */
static const uint32_t k_spin_count[] = {
    0xA9BE07E0u, /*     stp   x0, x1, [sp, #-32]! */
    0xA9010FE2u, /*     stp   x2, x3, [sp, #16] */
    0xA94287E0u, /*     ldp   x0, x1, [sp, #40]    the address, the value found */
    0xA97E0FE2u, /*     ldp   x2, x3, [sp, #-32]   the last failed try's */
    0xCA020002u, /*     eor   x2, x0, x2 */
    0xCA030023u, /*     eor   x3, x1, x3 */
    0xAA030043u, /*     orr   x3, x2, x3 */
    0xB5000083u, /*     cbnz  x3, reset */
    0xF85F03E2u, /*     ldur  x2, [sp, #-16]       the tries before it */
    0x91000442u, /*     add   x2, x2, #1 */
    0x14000002u, /*     b     record */
    0xAA1F03E2u, /* reset: mov x2, xzr */
    0xA93E07E0u, /* record: stp x0, x1, [sp, #-32] */
    0xF81F03E2u, /*     stur  x2, [sp, #-16] */
    0xB40000A2u, /*     cbz   x2, 1f */
    0x92401C43u, /*     and   x3, x2, #O2N_SPIN_TRIES - 1 */
    0xB5000063u, /*     cbnz  x3, 1f */
    0x58FFFDA3u, /*     ldr   x3, the literal before the counter */
    0xD61F0060u, /*     br    x3                   o2n_spin_entry */
    0xA9410FE2u, /* 1:  ldp   x2, x3, [sp, #16] */
    0xA8C207E0u, /*     ldp   x0, x1, [sp], #32 */
    0xD65F03C0u, /*     ret */
};
#define SPIN_LIT_WORDS 2u
_Static_assert(O2N_SPIN_TRIES == 256, "the and above");
_Static_assert(O2N_ARRAY_SIZE(k_spin_count) + SPIN_LIT_WORDS + 1 == O2N_REWRITE_SPIN_WORDS,
               "the counter, its literal and the literal's alignment");

/* A stub's call of it: the 32 bytes pushed, and from the stub's stack pointer
 * the place of O2nSpinState.tries. */
#define SPIN_CALL 32
#define SPIN_TRIES_AT (-SPIN_CALL - 32 - (int)sizeof(O2nSpinState) +                             \
                       (int)offsetof(O2nSpinState, tries))

uint64_t o2n_rewrite_spin_count(uint64_t addr, const O2nRewriteOptions *opt, uint32_t *out,
                                size_t cap, size_t *used)
{
    if (!used) {
        return 0;
    }
    if (!opt || !opt->spin_entry || (!out && cap)) {
        *used = 0;
        return 0;
    }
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

/* spin: the module's counter of failed tries (0: none). A try that works
 * clears the count, so the tries counted are of one wait. */
static bool emit_cas(Asm *a, uint32_t i, uint64_t ret, uint64_t spin)
{
    unsigned sz = i >> 30, acq = (i >> 22) & 1, rel = (i >> 15) & 1;
    unsigned rs = (i >> 16) & 31, rn = (i >> 5) & 31, rt = i & 31;
    bool sf = sz == 3;
    bool narrow = sz < 2;

    /* Keep all operands live until the last exclusive store. The loaded
       value is separate even when Rs aliases Rt or Rn. The comparison
       result and the store status can share a register. */
    unsigned r[3];
    int count = 2 + (rn == REG_SP);
    if (pick_scratch(r, count, (1u << rs) | (1u << rt) | (1u << rn)) != 0) {
        return false;
    }
    unsigned t_old = r[0], t_st = r[1];
    unsigned t_addr = rn == REG_SP ? r[2] : rn;

    int frame = save_scratch(a, r, count);
    if (rn == REG_SP) {
        put(a, e_add_imm(t_addr, REG_SP, (unsigned)frame));
    }
    uint64_t loop = pc(a);
    /* Retain the existing conservative acquire semantics for Rs == ZR. */
    put(a, e_ldxr(sz, acq, t_old, t_addr));
    put(a, e_alu(OP_EOR, sf, t_st, t_old, rs));
    if (narrow) {
        /* Only the low byte/halfword of Rs participates in CASB/CASH. */
        put(a, e_ext(false, sz, t_st, t_st));
    }
    uint64_t bne_at = pc(a);
    put(a, 0); /* cbnz tmp, fail, patched below */
    put(a, e_stxr(sz, rel, t_st, rt, t_addr));
    put_cbnz_w(a, t_st, loop);
    if (spin) {
        put(a, e_stur(REG_ZR, SPIN_TRIES_AT));
    }
    uint64_t b_done_at = pc(a);
    put(a, 0); /* b done */
    uint64_t fail = pc(a);
    put(a, A64_CLREX);
    if (spin) {
        put(a, e_stp_pre(30, t_addr, -SPIN_CALL));
        put(a, e_str_off(t_old, 16));
        if (!put_bl(a, spin)) {
            return false;
        }
        put(a, e_ldr_post(30, SPIN_CALL));
    }
    uint64_t done = pc(a);
    if (rs != REG_ZR) {
        put(a, e_mov(sf, rs, t_old));
    }
    restore_scratch(a, r, count, frame);
    bool ok = put_b(a, ret);

    /* Back-patch the forward branches. */
    size_t bne_idx = (size_t)((bne_at - a->base) / 4);
    size_t bd_idx = (size_t)((b_done_at - a->base) / 4);
    if (bne_idx < a->cap) {
        a->out[bne_idx] = (sf ? 0xB5000000u : 0x35000000u) |
                          (((uint32_t)((fail - bne_at) >> 2) & 0x7FFFFu) << 5) | t_st;
    }
    if (bd_idx < a->cap) {
        a->out[bd_idx] = 0x14000000u | ((uint32_t)((done - b_done_at) >> 2) & 0x3FFFFFFu);
    }
    return ok;
}

static bool emit_casp(Asm *a, uint32_t i, uint64_t ret)
{
    unsigned rs = (i >> 16) & 31, rn = (i >> 5) & 31, rt = i & 31;
    bool sf = (i >> 30) & 1;
    unsigned r[7];
    int count = 6 + (rn == REG_SP);
    if (pick_scratch(r, count, (3u << rs) | (3u << rt) | (1u << rn)) != 0) {
        return false;
    }
    unsigned lo = r[0], hi = r[1], new_lo = r[2], new_hi = r[3], status = r[4], flags = r[5];
    unsigned addr = rn == REG_SP ? r[6] : rn;
    int frame = save_scratch(a, r, count);
    if (rn == REG_SP) {
        put(a, e_add_imm(addr, REG_SP, (unsigned)frame));
    }
    put(a, E_MRS_NZCV(flags));
    uint64_t loop = pc(a);
    uint32_t pair = (i & (1u << 30)) | (addr << 5);
    put(a, 0x887F0000u | pair | (((i >> 22) & 1) << 15) | (hi << 10) | lo); /* LD[A]XP */
    put(a, e_cmp(sf, lo, rs));
    put(a, (sf ? 0xFA400000u : 0x7A400000u) | ((rs + 1) << 16) | (hi << 5)); /* CCMP EQ */
    /* A 128-bit LDXP alone can tear. Validate even a mismatch by storing
       the original pair back and retrying if the reservation was lost. */
    put(a, e_csel(sf, new_lo, rt, lo, COND_EQ));
    put(a, e_csel(sf, new_hi, rt + 1, hi, COND_EQ));
    put(a, 0x88200000u | pair | (i & 0x8000u) | (status << 16) | (new_hi << 10) | new_lo);
    put_cbnz_w(a, status, loop);
    put(a, e_mov(sf, rs, lo));
    if (rs + 1 != REG_ZR) {
        put(a, e_mov(sf, rs + 1, hi));
    }
    put(a, E_MSR_NZCV(flags));
    restore_scratch(a, r, count, frame);
    return put_b(a, ret);
}

static bool emit_lse(Asm *a, uint32_t i, uint64_t ret, uint64_t spin)
{
    if (is_casp(i)) {
        return emit_casp(a, i, ret);
    }
    return is_cas(i) ? emit_cas(a, i, ret, spin) : emit_lse_amo(a, i, ret);
}

/* floor(n / 384) = UMULH(n, 0xAAAAAAAAAAAAAAAB) >> 8.
 * The multiplier is (2^65 + 1) / 3. Its high product is
 * floor(2*n/3 + n/(3*2^64)). For any uint64_t n the added term is
 * less than 1/3, so it cannot change floor(2*n/3). Dividing that
 * integer by 256 gives floor(n/384). */
static void put_div384(Asm *a, unsigned rd, unsigned rn, unsigned tmp)
{
    put(a, 0xB201F3E0u | tmp); /* mov tmp, #0xaaaaaaaaaaaaaaaa */
    put(a, e_add_imm(tmp, tmp, 1));
    put(a, e_umulh(rd, rn, tmp));
    put(a, e_lsr(rd, rd, 8));
}

static bool emit_tick(Asm *a, uint32_t i, uint64_t ret)
{
    unsigned rd = i & 31;
    unsigned r[2];
    if (pick_scratch(r, 2, 1u << rd) != 0) {
        return false;
    }
    put(a, i); /* the original counter read */
    put(a, e_stp_pre(r[0], r[1], -16));
    /* As in gate.c, form q*625 + floor(r*625/384), where r < 384.
       For r < 384, 106667/65536 = 625/384 + 1/196608.
       The error r/196608 is less than 1/384, the smallest nonzero
       distance of r*625/384 to the next integer. Hence the short
       reciprocal gives the exact remainder term. Its product fits in
       26 bits. Only the final scaled tick can wrap, as in the gate. */
    put_div384(a, r[1], rd, r[0]);
    put(a, e_movz(true, r[0], 384));
    put(a, e_madd(rd, r[1], r[0], rd, true));
    put(a, e_movz(true, r[0], 0xA0AB));
    put(a, 0xF2A00000u | (1u << 5) | r[0]); /* movk tmp, #1, lsl #16 */
    put(a, e_mul(rd, rd, r[0]));
    put(a, e_lsr(rd, rd, 16));
    put(a, e_movz(true, r[0], 625));
    put(a, e_madd(rd, r[1], r[0], rd, false));
    put(a, e_ldp_post(r[0], r[1], 16));
    return put_b(a, ret);
}

static bool emit_svc(Asm *a, uint32_t i, uint64_t ret, uint64_t gate)
{
    unsigned imm = (i >> 5) & 0xFFFF;
    /* Literal first (8-byte aligned by the caller), code after it. */
    uint64_t literal = pc(a);
    put(a, (uint32_t)gate);
    put(a, (uint32_t)(gate >> 32));
    put(a, e_stp_pre(29, 30, -16));
    put(a, e_movz(false, 16, imm));
    put_call_literal(a, 17, literal);
    put(a, e_ldp_post(29, 30, 16));
    return put_b(a, ret);
}

static bool emit_pacga(Asm *a, uint32_t i, uint64_t ret, uint64_t trampoline)
{
    unsigned rd = i & 31, rn = (i >> 5) & 31, rm = (i >> 16) & 31;
    uint64_t literal = pc(a);
    put(a, (uint32_t)trampoline);
    put(a, (uint32_t)(trampoline >> 32));

    /* pacga_asm.s reads the operands at SP+16/+24 and returns the result
     * at SP+16. Save IP0 and LR before using either, including as operands. */
    put(a, e_stp_pre(16, 30, -32));
    if (rm == REG_SP) {
        put(a, e_str_off(rn, 16));
        put(a, e_add_imm(16, REG_SP, 32));
        put(a, e_str_off(16, 24));
    } else {
        put(a, e_stp_off(rn, rm, 16));
    }
    put_call_literal(a, 16, literal);
    put(a, e_ldp_off(16, 30, 0));
    put(a, e_ldr_off(rd, 16));
    put(a, e_add_imm(REG_SP, REG_SP, 32));
    return put_b(a, ret);
}

static size_t stub_words(uint32_t insn, int kind, bool spin)
{
    switch (kind) {
    case O2N_SITE_LSE: {
        /* put counts past capacity, and zero capacity suppresses all writes
           including CAS fixups. Keep the synthetic return in branch range. */
        Asm count = {0};
        emit_lse(&count, insn, 4, spin ? 4 : 0);
        return count.n;
    }
    case O2N_SITE_SVC:
        return 9 + 1; /* + alignment pad */
    case O2N_SITE_TICK: {
        Asm count = {0};
        emit_tick(&count, insn, 4);
        return count.n;
    }
    case O2N_SITE_PACGA:
        if ((insn & 31) == REG_ZR) {
            return 0;
        }
        return (((insn >> 16) & 31) == REG_SP ? 12 : 10) + 1; /* + alignment pad */
    default:
        return 0;
    }
}

size_t o2n_rewrite_stub_words(uint32_t insn, const O2nRewriteOptions *opt)
{
    return stub_words(insn, o2n_rewrite_classify(insn, opt), opt && (opt->spin_entry || opt->spin_count));
}

void o2n_rewrite_account(O2nRewriteStats *st, uint32_t i, int kind)
{
    if (!st || kind < 0 || (unsigned)kind >= O2N_ARRAY_SIZE(st->sites)) {
        return;
    }
    st->sites[kind]++;
    st->cas += kind == O2N_SITE_LSE && is_cas(i);
    st->patch_words += stub_words(i, kind, false);
    if (kind == O2N_SITE_SVC) {
        unsigned imm = (i >> 5) & 0xFF;
        st->svc_seen[imm / 8] |= (uint8_t)(1u << (imm % 8));
    }
}

long o2n_rewrite_emit(uint32_t insn, uint64_t site_addr, uint64_t stub_addr,
                      const O2nRewriteOptions *opt, uint32_t *out, size_t cap, size_t *used)
{
    if (!used) {
        return -1;
    }
    if (!out && cap) {
        *used = 0;
        return -1;
    }
    Asm a = {out, cap, 0, stub_addr, false};
    uint64_t ret = site_addr + 4;
    long entry = 0;
    bool ok;
    switch (o2n_rewrite_classify(insn, opt)) {
    case O2N_SITE_LSE:
        ok = emit_lse(&a, insn, ret, opt ? opt->spin_count : 0);
        break;
    case O2N_SITE_TICK:
        ok = emit_tick(&a, insn, ret);
        break;
    case O2N_SITE_PACGA:
        if ((insn & 31) == REG_ZR || !opt || !opt->pacga_entry) {
            ok = false;
            break;
        }
        if (pc(&a) & 7) {
            put(&a, A64_UDF);
        }
        entry = (long)a.n + 2;
        ok = emit_pacga(&a, insn, ret, opt->pacga_entry);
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
    o2n_rewrite_collect(text, words, opt, st, NULL, NULL);
}

void o2n_rewrite_collect(const uint32_t *text, size_t words, const O2nRewriteOptions *opt,
                         O2nRewriteStats *st, O2nCollectSite collect, void *ctx)
{
    if (!st) {
        return;
    }
    o2n_memset(st, 0, sizeof(*st));
    if (!text) {
        return;
    }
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
        if (collect && !collect(ctx, k, kind)) {
            collect = NULL;
        }
        o2n_rewrite_account(st, i, kind);
    }
    o2n_rewrite_spin_budget(st, opt);
}

void o2n_rewrite_spin_budget(O2nRewriteStats *st, const O2nRewriteOptions *opt)
{
    if (st && st->cas && opt && opt->spin_entry) {
        /* Count the additional instructions from the same emitter used
           for a real CAS. There is one shared counter per module. Keep it
           reachable from every CAS: a bounded scan near a site cannot
           rule out indirect or multi-block wait loops. The slow path
           checks the actual execution before allowing a sleep. */
        const uint32_t cas = 0xc8a07c22u;
        size_t extra = stub_words(cas, O2N_SITE_LSE, true) - stub_words(cas, O2N_SITE_LSE, false);
        st->patch_words += O2N_REWRITE_SPIN_WORDS + st->cas * extra;
    }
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
    return o2n_rewrite_planned(t, opt, st, NULL, t->text_words, err, errsz);
}

static int emit_group(O2nRewriteTarget *t, const O2nRewriteOptions *opt, bool lse,
                      const uint32_t *sites, size_t first, size_t count, char *err, size_t errsz)
{
    for (size_t n = first; n < count; n++) {
        size_t k = sites ? sites[n] & O2N_SITE_MASK : n;
        uint32_t i = t->text[k];
        int kind = sites ? (int)(sites[n] >> O2N_SITE_SHIFT) : o2n_rewrite_classify(i, opt);
        if (kind < 0 || (kind == O2N_SITE_LSE) != lse) {
            continue;
        }
        if (kind == O2N_SITE_RET_PAC || kind == O2N_SITE_NOP || kind == O2N_SITE_RCPC ||
            (kind == O2N_SITE_PACGA && (i & 31) == REG_ZR)) {
            t->text[k] = o2n_rewrite_inplace(i);
            continue;
        }
        unsigned long long off = (unsigned long long)k * 4;
        if (kind == O2N_SITE_PACGA && (!opt || !opt->pacga_entry)) {
            o2n_snprintf(err, errsz, "PACGA trampoline unavailable at text+0x%llx", off);
            return -1;
        }
        uint64_t site = t->text_addr + off;
        uint64_t stub = t->patch_addr + t->patch_used * 4;
        size_t used = 0;
        long entry = o2n_rewrite_emit(i, site, stub, opt, t->patch + t->patch_used,
                                      t->patch_cap - t->patch_used, &used);
        if (entry < 0) {
            o2n_snprintf(err, errsz, "cannot emit stub for %08x at text+0x%llx (%s)", i, off,
                         t->patch_used + used > t->patch_cap ? "patch area full"
                                                             : "out of branch range");
            return -1;
        }
        int64_t d = (int64_t)(stub + (uint64_t)entry * 4 - site);
        if (!branch_ok(d, 25)) {
            o2n_snprintf(err, errsz, "stub at 0x%llx for text+0x%llx is out of branch range",
                         (unsigned long long)stub, off);
            return -1;
        }
        t->text[k] = 0x14000000u | ((uint32_t)(d >> 2) & 0x3FFFFFFu);
        t->patch_used += used;
    }
    return 0;
}

int o2n_rewrite_planned(O2nRewriteTarget *t, const O2nRewriteOptions *opt, O2nRewriteStats *st,
                         const uint32_t *sites, size_t count, char *err, size_t errsz)
{
    /* Dense PC-ordered LSE cluster at the module's patch head. No padding:
       both directions stay inside the original layout's reach envelope.
       In linear mode the second pass sees ordinary B at converted sites. */
    size_t start_used = t->patch_used;
    O2nRewriteOptions with;
    if (opt) {
        with = *opt;
        with.spin_count = 0;
        if (st->cas && opt->spin_entry) {
            size_t used = 0;
            with.spin_count = o2n_rewrite_spin_count(t->patch_addr + t->patch_used * 4, opt,
                                                     t->patch + t->patch_used,
                                                     t->patch_cap - t->patch_used, &used);
            if (!with.spin_count) {
                o2n_snprintf(err, errsz, "patch area full at the counter of failed tries");
                return -1;
            }
            t->patch_used += used;
        }
        opt = &with;
    }
    if ((st->sites[O2N_SITE_LSE] && emit_group(t, opt, true, sites, 0, count, err, errsz)) ||
        emit_group(t, opt, false, sites, 0, count, err, errsz)) {
        return -1;
    }
    st->patch_words = t->patch_used - start_used;
    return 0;
}

/* A private prefix grows towards the module. Take the longest run whose
 * last return PC can reach the current stub head. The next run starts
 * further into the prefix. Empty stretches need no executable storage.
 * Keep original word indices in both cached and linear passes. */
int o2n_rewrite_partitioned(O2nRewriteTarget *t, const O2nRewriteOptions *opt,
                            O2nRewriteStats *st, const uint32_t *sites, size_t count,
                            char *err, size_t errsz)
{
    const uint64_t reach = 1ull << 27;
    size_t start = t->patch_used;
    O2nRewriteOptions with;
    if (opt) {
        with = *opt;
        with.spin_count = 0;
        if (st->cas && opt->spin_entry) {
            size_t used = 0;
            with.spin_count = o2n_rewrite_spin_count(t->patch_addr + t->patch_used * 4, opt,
                                                     t->patch + t->patch_used,
                                                     t->patch_cap - t->patch_used, &used);
            if (!with.spin_count) {
                o2n_snprintf(err, errsz, "patch area full at the counter of failed tries");
                return -1;
            }
            t->patch_used += used;
        }
        opt = &with;
    }
    for (size_t first = 0; first < count;) {
        uint64_t head = t->patch_addr + t->patch_used * 4;
        size_t end = first, words = 0;
        bool lse = false;
        for (; end < count; end++) {
            size_t k = sites ? sites[end] & O2N_SITE_MASK : end;
            uint32_t insn = t->text[k];
            int kind = sites ? (int)(sites[end] >> O2N_SITE_SHIFT)
                             : o2n_rewrite_classify(insn, opt);
            size_t n = stub_words(insn, kind, opt && opt->spin_count);
            if (!n) {
                continue;
            }
            uint64_t pc = t->text_addr + k * 4;
            /* The two extreme distances bound every branch within this
             * run, even when LSE emission moves ahead of SVC literals. */
            uint64_t tail = head + (words + n) * 4;
            size_t begin = sites ? sites[first] & O2N_SITE_MASK : first;
            if (pc + 4 >= head + reach || tail >= t->text_addr + begin * 4 + reach) {
                if (words) {
                    break;
                }
                uint64_t span = pc + 4 > head ? pc + 4 - head : tail - pc;
                o2n_snprintf(err, errsz, "text+0x%llx needs span 0x%llx at patch+0x%llx "
                             "(limit 0x8000000)", (unsigned long long)k * 4,
                             (unsigned long long)span, (unsigned long long)t->patch_used * 4);
                return -1;
            }
            words += n;
            lse |= kind == O2N_SITE_LSE;
        }
        if (words > t->patch_cap - t->patch_used) {
            o2n_snprintf(err, errsz, "partition exceeds patch capacity");
            return -1;
        }
        O2nRewriteTarget run = *t;
        run.patch_cap = run.patch_used + words;
        if ((lse && emit_group(&run, opt, true, sites, first, end, err, errsz)) ||
            emit_group(&run, opt, false, sites, first, end, err, errsz)) {
            return -1;
        }
        t->patch_used = run.patch_used;
        first = end;
    }
    st->patch_words = t->patch_used - start;
    return 0;
}

const char *o2n_site_kind_name(int kind)
{
    static const char *const names[O2N_SITE_KINDS] = {"ret_pac", "nop", "rcpc", "lse",
                                                      "svc", "tick", "pacga"};
    if (kind >= 0 && kind < O2N_SITE_KINDS) {
        return names[kind];
    }
    return kind == O2N_SITE_UNSUPPORTED ? "unsupported" : "none";
}
