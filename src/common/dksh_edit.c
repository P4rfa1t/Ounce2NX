/* Changes to a DKSH shader module before the runtime loads it
   (o2n/dksh_edit.h). */

#include "o2n/dksh_edit.h"

#include <stdlib.h>
#include <string.h>

#include "o2n/nvn_pack.h"

bool o2n_dksh_graphics_may_store(const uint8_t *module, uint32_t size)
{
    O2nDkshHeader dh;
    if (!module || size < sizeof(dh)) {
        return true;
    }
    memcpy(&dh, module, sizeof(dh));
    uint32_t ph[5]; /* type, entrypoint, num_gprs, constbuf1 offset and size */
    if (dh.magic != O2N_DKSH_MAGIC || dh.header_size != sizeof(dh) || dh.program_count != 1 ||
        dh.programs_offset < sizeof(dh) ||
        (uint64_t)dh.programs_offset + sizeof(ph) > dh.control_size ||
        (uint64_t)dh.control_size + dh.code_size > size) {
        return true;
    }
    memcpy(ph, module + dh.programs_offset, sizeof(ph));
    /* UAM stores an 0x50-byte graphics header at entrypoint, followed by
       aligned Maxwell bundles. The optional constant data follows the code. */
    const uint32_t start = 0x80, bundle = 32;
    uint32_t end = ph[4] ? ph[3] : dh.code_size;
    if (ph[0] >= 5 || ph[1] != start - 0x50 || end < start + bundle || end % bundle ||
        (uint64_t)end + ph[4] > dh.code_size) {
        return true;
    }

    const uint8_t *code = module + dh.control_size;
    for (uint32_t at = start; at < end; at += bundle) {
        /* Slot zero is scheduling data. Inspect all three instructions,
           including subroutines after the main program's EXIT. */
        for (uint32_t slot = 8; slot < bundle; slot += 8) {
            uint32_t op;
            memcpy(&op, code + at + slot + 4, sizeof(op));
            if ((op & 0xe0000000) == 0xa0000000 || /* ST (generic address) */
                (op & 0xfff80000) == 0xeed80000 || /* STG */
                (op & 0xff000000) == 0xed000000 || /* ATOM */
                (op & 0xfff00000) == 0xeef00000 || /* ATOM.CAS */
                (op & 0xfff80000) == 0xebf80000) { /* RED */
                return true;
            }
            switch (op & 0xffe00000) {
            case 0xeb200000: /* SUST */
            case 0xeb400000: /* SURED */
            case 0xea600000: /* SUATOM */
            case 0xeac00000: /* SUATOM.CAS */
            case 0xea000000: /* SUATOM.D, bit 53 belongs to the handle */
            case 0xea200000:
            case 0xea800000: /* SUATOM.D.CAS */
            case 0xeaa00000:
                return true;
            }
        }
    }
    return false;
}

bool o2n_dksh_drop_depth(uint8_t *ctl, uint32_t ctl_size, uint8_t *code, uint32_t code_size)
{
    O2nDkshHeader dh;
    if (!ctl || !code || ctl_size < sizeof(dh)) {
        return false;
    }
    memcpy(&dh, ctl, sizeof(dh));
    if (dh.magic != O2N_DKSH_MAGIC || dh.program_count != 1 || dh.control_size > ctl_size ||
        dh.code_size > code_size || (uint64_t)dh.programs_offset + 64 > dh.control_size) {
        return false;
    }
    uint8_t *ph = ctl + dh.programs_offset;
    uint32_t type, entry, d8, sph[20];
    uint16_t zcull;
    memcpy(&type, ph, 4);
    memcpy(&entry, ph + 4, 4);
    memcpy(&d8, ph + 44, 4);
    memcpy(&zcull, ph + 48, 2);
    if (type != 1 || (uint64_t)entry + sizeof(sph) > dh.code_size) {
        return false;
    }
    memcpy(sph, code + entry, sizeof(sph));
    /* sph_type 2 (a pixel shader), the depth output bit, and the two
       parameters as uam sets them for a depth write. */
    if ((sph[0] & 31) != 2 || !(sph[19] & 2) || zcull != 0x11 || d8 != 0x087F6080u) {
        return false;
    }
    uint32_t targets = 0;
    for (uint32_t i = 0; i < 8; i++) {
        targets += (sph[18] >> (4 * i) & 15) != 0;
    }
    sph[19] &= ~2u;
    zcull = 0;
    d8 = targets >= 3 ? 0x20806080u : 0x087F6080u;
    memcpy(code + entry, sph, sizeof(sph));
    memcpy(ph + 44, &d8, 4);
    memcpy(ph + 48, &zcull, 2);
    return true;
}

#define OP12(w) ((uint32_t)((w) >> 52))
#define OP8(w) ((uint32_t)((w) >> 56))
#define OP_JCAL 0xE22u
#define OP_BRA 0xE24u
#define OP_CAL 0xE26u
#define OP_PRET 0xE27u
#define OP_RET 0xE32u
#define MAXWELL_NOP 0x50b0000000070f00ull

static int64_t branch_target(uint64_t at, uint64_t w)
{
    int64_t d = (int64_t)(w >> 20 & 0xFFFFFF);
    if (d & 0x800000) {
        d -= 0x1000000;
    }
    return (int64_t)at + 8 + d;
}

/* The instructions of a module of one program: [*start, *end) of its code,
   from the entrypoint (past the 0x50-byte header of a graphics program) to
   constant buffer 1 or the code's end, in 32-byte bundles whose first word
   is the control word. False if it is not such a module. */
static bool program_range(const uint8_t *ctl, uint32_t ctl_size, uint32_t code_size,
                          uint64_t *start, uint64_t *end)
{
    O2nDkshHeader dh;
    if (ctl_size < sizeof(dh)) {
        return false;
    }
    memcpy(&dh, ctl, sizeof(dh));
    if (dh.magic != O2N_DKSH_MAGIC || dh.program_count != 1 || dh.control_size > ctl_size ||
        dh.code_size > code_size || (uint64_t)dh.programs_offset + 20 > dh.control_size) {
        return false;
    }
    uint32_t ph[5];
    memcpy(ph, ctl + dh.programs_offset, sizeof(ph));
    *start = (uint64_t)ph[1] + (ph[0] == 5 ? 0 : 0x50);
    *end = (ph[4] && ph[3] < dh.code_size ? ph[3] : dh.code_size) & ~(uint64_t)7;
    return !(*start & 31) && *start < *end;
}

uint32_t o2n_dksh_branch_returns(const uint8_t *ctl, uint32_t ctl_size, uint8_t *code,
                                 uint32_t code_size)
{
    uint64_t start, end;
    if (!program_range(ctl, ctl_size, code_size, &start, &end)) {
        return 0;
    }
    uint64_t pret = 0, rets = 0;
    unsigned prets = 0;
    for (uint64_t at = start; at < end; at += 8) {
        if (!((at - start) & 31)) {
            continue; /* control word */
        }
        uint64_t w;
        memcpy(&w, code + at, 8);
        uint32_t op = OP12(w);
        if (op == OP_CAL || op == OP_JCAL) {
            return 0;
        }
        if (op == OP_PRET) {
            prets++;
            pret = at;
        } else if (op == OP_RET) {
            rets++;
        }
    }
    if (prets != 1) {
        return 0;
    }
    uint64_t w;
    memcpy(&w, code + pret, 8);
    int64_t target = branch_target(pret, w);
    /* A target at a control word names the instruction after it. */
    if (target < (int64_t)start || target >= (int64_t)end || (target & 7)) {
        return 0;
    }
    uint32_t changed = 0;
    for (uint64_t at = start; rets && at < end; at += 8) {
        if (!((at - start) & 31)) {
            continue;
        }
        memcpy(&w, code + at, 8);
        if (OP12(w) != OP_RET) {
            continue;
        }
        uint64_t d = (uint64_t)(target - (int64_t)(at + 8)) & 0xFFFFFF;
        uint64_t bra = (uint64_t)OP_BRA << 52 | d << 20 | (w & 0xF001F);
        memcpy(code + at, &bra, 8);
        changed++;
    }
    uint64_t nop = MAXWELL_NOP;
    memcpy(code + pret, &nop, 8);
    return changed + 1;
}

/* SULD / SUST: the top 11 bits; the cache hint at bits 24-25. */
#define OP11(w) ((uint32_t)((w) >> 53))
#define OP_SULD 0x758
#define OP_SUST 0x759
#define CACHE_SHIFT 24
#define CACHE_CG 1u

uint32_t o2n_dksh_cache_hints(const uint8_t *ctl, uint32_t ctl_size, uint8_t *code,
                              uint32_t code_size)
{
    uint64_t start, end;
    if (!program_range(ctl, ctl_size, code_size, &start, &end)) {
        return 0;
    }
    uint32_t changed = 0;
    for (uint64_t at = start; at < end; at += 8) {
        if (!((at - start) & 31)) {
            continue; /* control word */
        }
        uint64_t w;
        memcpy(&w, code + at, 8);
        uint32_t op = OP11(w), cache = (uint32_t)(w >> CACHE_SHIFT) & 3;
        /* SULD .CA / .CG and SUST .WB / .CG (0 and 1) are taken as they are. */
        if ((op != OP_SULD && op != OP_SUST) || cache < 2) {
            continue;
        }
        w = (w & ~(3ull << CACHE_SHIFT)) | (uint64_t)CACHE_CG << CACHE_SHIFT;
        memcpy(code + at, &w, 8);
        changed++;
    }
    return changed;
}

/* BAR: the top 13 bits. A (barrier ID) is register bits 8-15 or, with bit
   43, an immediate there; B (thread count) is register bits 20-27 or, with
   bit 44, a 12-bit immediate at 20-31. */
#define OP13(w) ((uint32_t)((w) >> 51))
#define OP_BAR 0x1e15
#define RZ 0xffu
#define BAR_A_IMM (1ull << 43)
#define BAR_B_IMM (1ull << 44)

uint32_t o2n_dksh_barrier_zero(const uint8_t *ctl, uint32_t ctl_size, uint8_t *code,
                               uint32_t code_size)
{
    uint64_t start, end;
    if (!program_range(ctl, ctl_size, code_size, &start, &end)) {
        return 0;
    }
    uint32_t changed = 0;
    for (uint64_t at = start; at < end; at += 8) {
        if (!((at - start) & 31)) {
            continue; /* control word */
        }
        uint64_t w;
        memcpy(&w, code + at, 8);
        if (OP13(w) != OP_BAR) {
            continue;
        }
        uint64_t was = w;
        if (!(w & BAR_A_IMM) && ((w >> 8) & 0xff) == RZ) {
            w = (w & ~(0xffull << 8)) | BAR_A_IMM;
        }
        if (!(w & BAR_B_IMM) && ((w >> 20) & 0xff) == RZ) {
            w = (w & ~(0xfffull << 20)) | BAR_B_IMM;
        }
        if (w != was) {
            memcpy(code + at, &w, 8);
            changed++;
        }
    }
    return changed;
}

/* Control flow: the top 12 bits. The relative ones name a target (+8 + their
   signed 24 bits at 20); the absolute and indirect ones are not followed. */
#define OP_JMX 0xE20u
#define OP_JMP 0xE21u
#define OP_PEXIT 0xE23u
#define OP_BRX 0xE25u
#define OP_PLONGJMP 0xE28u
#define OP_SSY 0xE29u
#define OP_PBK 0xE2Au
#define OP_PCNT 0xE2Bu
#define OP_SYNC13 0x1E1Fu /* SYNC: the top 13 bits */
#define BRA_CA (1ull << 5) /* BRA through a constant bank */
/* LDC / LDG / MOV (constant bank): the top 13 bits. */
#define OP_LDC 0x1DF2u
#define OP_LDG 0x1DDAu
#define MOV_CBUF 0x4c98000000000000ull
#define LS_B32 4u
#define LS_B64 5u
#define PRED_MASK 0xF0000ull /* the guard predicate and its negation */
#define PRED_PT 0x70000ull

static bool relative_branch(uint32_t op)
{
    return op == OP_BRA || op == OP_CAL || op == OP_PRET || op == OP_SSY || op == OP_PBK ||
           op == OP_PCNT || op == OP_PEXIT || op == OP_PLONGJMP;
}

/* Registers holding the descriptor's address: bit r for the pair r, r + 1. */
typedef struct {
    uint64_t lo[4];
} RegSet;

static void base_drop(RegSet *s, uint32_t r, uint32_t n)
{
    for (uint32_t i = r; i < r + n && i < 255; i++) {
        s->lo[i >> 6] &= ~(1ull << (i & 63));
        if (i) {
            s->lo[(i - 1) >> 6] &= ~(1ull << ((i - 1) & 63));
        }
    }
}

uint32_t o2n_dksh_ubo_loads(const uint8_t *ctl, uint32_t ctl_size, uint8_t *code,
                            uint32_t code_size, uint32_t desc, uint32_t bank)
{
    uint64_t start, end;
    uint32_t ph0;
    O2nDkshHeader dh;
    if (!program_range(ctl, ctl_size, code_size, &start, &end) || bank > 17) {
        return 0;
    }
    memcpy(&dh, ctl, sizeof(dh));
    memcpy(&ph0, ctl + dh.programs_offset, sizeof(ph0));
    if (ph0 != 5) {
        return 0; /* compute only */
    }
    /* Branch targets (instruction words), each a bit. */
    uint64_t words = (end - start) / 8;
    uint64_t *target = calloc((size_t)(words + 63) / 64, sizeof(uint64_t));
    if (!target) {
        return 0;
    }
    for (uint64_t at = start; at < end; at += 8) {
        if (!((at - start) & 31)) {
            continue; /* control word */
        }
        uint64_t w;
        memcpy(&w, code + at, 8);
        uint32_t op = OP12(w);
        if (op == OP_JMX || op == OP_JMP || op == OP_JCAL || op == OP_BRX ||
            (op == OP_BRA && (w & BRA_CA))) {
            free(target);
            return 0;
        }
        if (relative_branch(op)) {
            int64_t t = branch_target(at, w);
            if (t >= (int64_t)start && t < (int64_t)end) {
                uint64_t i = ((uint64_t)t - start) / 8;
                target[i >> 6] |= 1ull << (i & 63);
            }
        }
    }
    RegSet base = {{0}};
    uint32_t changed = 0;
    for (uint64_t at = start; at < end; at += 8) {
        uint64_t i = (at - start) / 8;
        if (target[i >> 6] >> (i & 63) & 1) {
            memset(&base, 0, sizeof(base)); /* reached from elsewhere too */
        }
        if (!((at - start) & 31)) {
            continue;
        }
        uint64_t w;
        memcpy(&w, code + at, 8);
        uint32_t op13 = (uint32_t)(w >> 51), d = (uint32_t)(w & 0xFF), a = (uint32_t)(w >> 8) & 0xFF;
        if (OP8(w) == 0xE2u || OP8(w) == 0xE3u || op13 == OP_SYNC13) {
            memset(&base, 0, sizeof(base)); /* past a branch: another path */
            continue;
        }
        if (op13 == OP_LDC && a == RZ && (w & PRED_MASK) == PRED_PT && !(d & 1) && d < 254 &&
            (w >> 20 & 0xFFFF) == desc && !(w >> 36 & 0x1F) && !(w >> 44 & 3) &&
            (w >> 48 & 7) == LS_B64) {
            base_drop(&base, d, 2);
            base.lo[d >> 6] |= 1ull << (d & 63);
            continue;
        }
        if (op13 == OP_LDG) {
            uint32_t imm = (uint32_t)(w >> 20) & 0xFFFFFF;
            bool from = a < 255 && (base.lo[a >> 6] >> (a & 63) & 1);
            if (from && (w >> 45 & 1) && (w >> 48 & 7) == LS_B32 && imm <= 0xFFFC && !(imm & 3) &&
                d != RZ) {
                uint64_t mov = MOV_CBUF | (w & (PRED_MASK | 0xFF)) | (uint64_t)(imm / 4) << 20 |
                               (uint64_t)bank << 34 | 0xFull << 39;
                memcpy(code + at, &mov, 8);
                uint64_t ca = start + ((at - start) & ~31ull), c;
                unsigned slot = (unsigned)(((at - start) & 31) / 8 - 1);
                memcpy(&c, code + ca, 8);
                uint64_t f = c >> (21 * slot) & 0x1FFFFF;
                f = (f & (0x3Full << 11 | 1u << 4)) | 0xF | 7u << 5 | 7u << 8;
                c = (c & ~(0x1FFFFFull << (21 * slot))) | f << (21 * slot);
                memcpy(code + ca, &c, 8);
                changed++;
                base_drop(&base, d, 1);
                continue;
            }
        }
        /* Any other instruction: its destination and the three after it (a
           vector), and a texture instruction's second destination. */
        if (d != RZ) {
            base_drop(&base, d, 4);
        }
        if ((w >> 60) == 0xD) {
            uint32_t d2 = (uint32_t)(w >> 28) & 0xFF;
            if (d2 != RZ) {
                base_drop(&base, d2, 2);
            }
        }
    }
    free(target);
    return changed;
}

uint32_t o2n_compute_cbuf_binding(const uint8_t *pairs, uint32_t n, uint32_t bank, bool *add)
{
    uint32_t used = 1u;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t b = pairs[2 * i];
        if (b < O2N_DK_COMPUTE_CBUF_BINDINGS && pairs[2 * i + 1] == bank) {
            *add = false;
            return b;
        }
        used |= b < 32 ? 1u << b : 0;
    }
    for (uint32_t b = 1; b < O2N_DK_COMPUTE_CBUF_BINDINGS; b++) {
        if (!(used >> b & 1)) {
            *add = true;
            return b;
        }
    }
    *add = false;
    return 0;
}

#define OP_STG 0x1DDBu
#define OP_RED 0x1D7Fu
#define OP8_ATOM 0xEDu
#define OP8_ATOM_CAS 0xECu

static bool reg_bit(const uint64_t *s, uint32_t r)
{
    return r < 255 && (s[r >> 6] >> (r & 63) & 1);
}

static void reg_set(uint64_t *s, uint32_t r, bool v)
{
    if (r < 255) {
        s[r >> 6] = v ? s[r >> 6] | 1ull << (r & 63) : s[r >> 6] & ~(1ull << (r & 63));
    }
}

uint32_t o2n_dksh_ubo_pointer_uses(const uint8_t *ctl, uint32_t ctl_size, const uint8_t *code,
                                   uint32_t code_size, uint32_t desc)
{
    uint64_t start, end;
    uint32_t ph0;
    O2nDkshHeader dh;
    if (!program_range(ctl, ctl_size, code_size, &start, &end)) {
        return 0;
    }
    memcpy(&dh, ctl, sizeof(dh));
    memcpy(&ph0, ctl + dh.programs_offset, sizeof(ph0));
    if (ph0 != 5) {
        return 0;
    }
    uint64_t base[4] = {0}, word[4] = {0};
    uint32_t uses = 0;
    for (uint64_t at = start; at < end; at += 8) {
        if (!((at - start) & 31)) {
            continue;
        }
        uint64_t w;
        memcpy(&w, code + at, 8);
        uint32_t op13 = (uint32_t)(w >> 51), d = (uint32_t)(w & 0xFF), a = (uint32_t)(w >> 8) & 0xFF;
        uint32_t b = (uint32_t)(w >> 20) & 0xFF;
        if (op13 == OP_LDC && a == RZ && (w & PRED_MASK) == PRED_PT && !(d & 1) && d < 254 &&
            (w >> 20 & 0xFFFF) == desc && !(w >> 36 & 0x1F) && !(w >> 44 & 3) &&
            (w >> 48 & 7) == LS_B64) {
            reg_set(base, d, true);
            reg_set(base, d + 1, false);
            reg_set(word, d, false);
            reg_set(word, d + 1, false);
            continue;
        }
        bool global = op13 == OP_LDG || op13 == OP_STG || op13 == OP_RED || OP8(w) == OP8_ATOM ||
                      OP8(w) == OP8_ATOM_CAS;
        if (global && a < 254 && reg_bit(word, a + 1)) {
            uses++;
        }
        if (op13 == OP_LDG) {
            uint32_t imm = (uint32_t)(w >> 20) & 0xFFFFFF, n = 1u << ((w >> 48 & 7) > 4 ? (w >> 48 & 7) - 4 : 0);
            bool from = reg_bit(base, a) && (w >> 45 & 1) && (w >> 48 & 7) == LS_B32 &&
                        imm <= 0xFFFC && !(imm & 3);
            for (uint32_t r = d; r < d + n && r < 255; r++) {
                reg_set(base, r, false);
                if (r) {
                    reg_set(base, r - 1, false);
                }
                reg_set(word, r, from);
            }
            continue;
        }
        if (global || OP8(w) == 0xE2u || OP8(w) == 0xE3u || d == RZ) {
            continue;
        }
        /* Any other instruction that writes d from a loaded word (its first
           or second operand; the third of a register form) passes it on: a
           move, an add, a shift, a select. Rough: some are no addresses. */
        uint32_t top8 = OP8(w), c = (uint32_t)(w >> 39) & 0xFF;
        bool reg_form = top8 == 0x5Bu || top8 == 0x5Cu || top8 == 0x5Du;
        bool from = reg_bit(word, a) || reg_bit(word, b) || (reg_form && reg_bit(word, c));
        reg_set(base, d, false);
        if (d) {
            reg_set(base, d - 1, false);
        }
        reg_set(word, d, from);
    }
    return uses;
}
