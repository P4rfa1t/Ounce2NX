/* Whether a thread whose compare-and-swap fails only waits for it to work
   (o2n/spinsleep.h): a small A64 interpreter for the code of a wait loop. */

#include "o2n/spinsleep.h"
#include "o2n/util.h"

_Static_assert((O2N_SPIN_TRIES & (O2N_SPIN_TRIES - 1)) == 0, "a power of two");

#define LOOP_STEPS 48u /* one round of a wait loop */
#define N_BIT (1u << 31)
#define Z_BIT (1u << 30)
#define C_BIT (1u << 29)
#define V_BIT (1u << 28)

/* Register 31 is XZR here, */
static uint64_t get(const O2nSpinRegs *r, uint32_t n)
{
    return n == 31 ? 0 : r->x[n];
}

static void set(O2nSpinRegs *r, uint32_t n, uint64_t v, bool sf)
{
    if (n != 31) {
        r->x[n] = sf ? v : (uint32_t)v;
    }
}

/* and the stack pointer here. */
static uint64_t get_sp(const O2nSpinRegs *r, uint32_t n)
{
    return n == 31 ? r->sp : r->x[n];
}

static void set_sp(O2nSpinRegs *r, uint32_t n, uint64_t v, bool sf)
{
    v = sf ? v : (uint32_t)v;
    if (n == 31) {
        r->sp = v;
    } else {
        r->x[n] = v;
    }
}

static bool cond_holds(uint32_t nzcv, uint32_t cond)
{
    const bool n = nzcv & N_BIT, z = nzcv & Z_BIT, c = nzcv & C_BIT, v = nzcv & V_BIT;
    bool t;
    switch (cond >> 1) {
    case 0: t = z; break;
    case 1: t = c; break;
    case 2: t = n; break;
    case 3: t = v; break;
    case 4: t = c && !z; break;
    case 5: t = n == v; break;
    case 6: t = n == v && !z; break;
    default: return true; /* AL, and NV which is the same */
    }
    return (cond & 1) ? !t : t;
}

static uint32_t nz_of(uint64_t v, bool sf)
{
    v = sf ? v : (uint32_t)v;
    return ((v >> (sf ? 63 : 31)) & 1 ? N_BIT : 0) | (v == 0 ? Z_BIT : 0);
}

/* a + b, or a - b; *nzcv gets the flags. */
static uint64_t add_sub(uint64_t a, uint64_t b, bool sub, bool sf, uint32_t *nzcv)
{
    if (!sf) {
        a = (uint32_t)a;
        b = (uint32_t)b;
    }
    uint64_t v = sub ? a - b : a + b;
    uint64_t sv = sf ? v : (uint32_t)v;
    bool c = sub ? a >= b : sv < a;
    uint64_t over = sub ? (a ^ b) & (a ^ sv) : (a ^ sv) & (b ^ sv);
    *nzcv = nz_of(sv, sf) | (c ? C_BIT : 0) | ((over >> (sf ? 63 : 31)) & 1 ? V_BIT : 0);
    return sv;
}

static uint64_t shifted(uint64_t v, uint32_t type, uint32_t by, bool sf)
{
    const uint32_t bits = sf ? 64 : 32;
    if (!sf) {
        v = (uint32_t)v;
    }
    if (!by) {
        return v;
    }
    switch (type) {
    case 0: v <<= by; break;
    case 1: v >>= by; break;
    case 2: v = sf ? (uint64_t)((int64_t)v >> by) : (uint32_t)((int32_t)(uint32_t)v >> by); break;
    default: v = (v >> by) | (v << (bits - by)); break;
    }
    return sf ? v : (uint32_t)v;
}

/* The mask a logical instruction's immediate stands for. */
static bool bit_mask(uint32_t n, uint32_t immr, uint32_t imms, bool sf, uint64_t *out)
{
    uint32_t len = 6, all = (n << 6) | (~imms & 0x3F);
    if ((n && !sf) || !all) {
        return false;
    }
    while (!(all & (1u << len))) {
        len--;
    }
    const uint32_t size = 1u << len, s = imms & (size - 1), r = immr & (size - 1);
    if (!len || s == size - 1) {
        return false;
    }
    uint64_t e = (1ull << (s + 1)) - 1;
    if (r) {
        e = (e >> r) | (e << (size - r));
    }
    if (size < 64) {
        e &= (1ull << size) - 1;
    }
    for (uint32_t k = size; k < 64; k *= 2) {
        e |= e << k;
    }
    *out = sf ? e : (uint32_t)e;
    return true;
}

static uint64_t load(uint64_t addr, uint32_t size)
{
    const volatile void *p = (const volatile void *)(uintptr_t)addr;
    switch (size) {
    case 0: return *(const volatile uint8_t *)p;
    case 1: return *(const volatile uint16_t *)p;
    case 2: return *(const volatile uint32_t *)p;
    default: return *(const volatile uint64_t *)p;
    }
}

static bool load_range(uint64_t addr, uint32_t bytes)
{
    return addr && addr <= UINTPTR_MAX - (bytes - 1);
}

static int64_t sext(uint32_t v, uint32_t bits)
{
    return (int64_t)((uint64_t)v << (64 - bits)) >> (64 - bits);
}

/* Data processing with an immediate; add, subtract, logic, compare and
   select between registers. */
static bool compute(O2nSpinRegs *r, uint32_t i)
{
    const bool sf = i >> 31;
    const uint32_t rd = i & 31, rn = (i >> 5) & 31, rm = (i >> 16) & 31;
    uint32_t f = 0;
    uint64_t v;
    if ((i & 0x1F800000) == 0x11000000) { /* ADD, SUB (immediate) */
        const uint64_t imm = (uint64_t)((i >> 10) & 0xFFF) << ((i >> 22) & 1 ? 12 : 0);
        v = add_sub(get_sp(r, rn), imm, (i >> 30) & 1, sf, &f);
        if ((i >> 29) & 1) {
            r->nzcv = f;
            set(r, rd, v, sf);
        } else {
            set_sp(r, rd, v, sf);
        }
        return true;
    }
    if ((i & 0x1F800000) == 0x12000000) { /* AND, ORR, EOR, ANDS (immediate) */
        uint64_t m;
        if (!bit_mask((i >> 22) & 1, rm | ((i >> 16) & 0x20), (i >> 10) & 0x3F, sf, &m)) {
            return false;
        }
        const uint32_t op = (i >> 29) & 3;
        const uint64_t a = get(r, rn);
        v = op == 1 ? a | m : op == 2 ? a ^ m : a & m;
        if (op == 3) {
            r->nzcv = nz_of(v, sf);
            set(r, rd, v, sf);
        } else {
            set_sp(r, rd, v, sf);
        }
        return true;
    }
    if ((i & 0x1F800000) == 0x12800000) { /* MOVN, MOVZ, MOVK */
        const uint32_t op = (i >> 29) & 3, sh = ((i >> 21) & 3) * 16;
        const uint64_t imm = (uint64_t)((i >> 5) & 0xFFFF) << sh;
        if (op == 1 || (!sf && sh > 16)) {
            return false;
        }
        v = op == 0 ? ~imm : op == 2 ? imm : (get(r, rd) & ~(0xFFFFull << sh)) | imm;
        set(r, rd, v, sf);
        return true;
    }
    const uint32_t by = (i >> 10) & 0x3F, type = (i >> 22) & 3;
    if ((i & 0x1F000000) == 0x0A000000) { /* AND, ORR, EOR, ANDS and their NOT forms */
        if (!sf && by > 31) {
            return false;
        }
        uint64_t b = shifted(get(r, rm), type, by, sf);
        b = (i >> 21) & 1 ? ~b : b;
        const uint32_t op = (i >> 29) & 3;
        const uint64_t a = get(r, rn);
        v = op == 1 ? a | b : op == 2 ? a ^ b : a & b;
        if (op == 3) {
            r->nzcv = nz_of(v, sf);
        }
        set(r, rd, v, sf);
        return true;
    }
    if ((i & 0x1F200000) == 0x0B000000) { /* ADD, SUB (shifted register) */
        if (type == 3 || (!sf && by > 31)) {
            return false;
        }
        v = add_sub(get(r, rn), shifted(get(r, rm), type, by, sf), (i >> 30) & 1, sf, &f);
        if ((i >> 29) & 1) {
            r->nzcv = f;
        }
        set(r, rd, v, sf);
        return true;
    }
    const uint32_t cond = (i >> 12) & 15;
    if ((i & 0x3FE00410) == 0x3A400000) { /* CCMN, CCMP */
        if (cond_holds(r->nzcv, cond)) {
            (void)add_sub(get(r, rn), (i >> 11) & 1 ? rm : get(r, rm), (i >> 30) & 1, sf, &f);
            r->nzcv = f;
        } else {
            r->nzcv = (i & 15) << 28;
        }
        return true;
    }
    if ((i & 0x3FE00800) == 0x1A800000) { /* CSEL, CSINC, CSINV, CSNEG */
        v = get(r, rm);
        if ((i >> 30) & 1) {
            v = ~v;
        }
        v += (i >> 10) & 1;
        set(r, rd, cond_holds(r->nzcv, cond) ? get(r, rn) : v, sf);
        return true;
    }
    return false;
}

/* Loads of general registers. A wait loop reads its lock's address from the
   stack, say, and the stub's end gives back the registers it saved. */
static bool load_regs(O2nSpinRegs *r, uint32_t i)
{
    const uint32_t rt = i & 31, rn = (i >> 5) & 31, size = i >> 30;
    uint64_t base = get_sp(r, rn);
    if ((i & 0x3FC00000) == 0x39400000) { /* LDR, LDRB, LDRH (unsigned offset) */
        uint64_t off = ((uint64_t)(i >> 10) & 0xFFF) << size;
        if (!base || base > UINT64_MAX - off || !load_range(base + off, 1u << size)) {
            return false;
        }
        set(r, rt, load(base + off, size), true);
        return true;
    }
    if ((i & 0x3FFFFC00) == 0x08DFFC00) { /* LDAR, LDARB, LDARH */
        if (!load_range(base, 1u << size)) {
            return false;
        }
        set(r, rt, load(base, size), true);
        return true;
    }
    if ((i & 0x3FE00000) == 0x38400000) { /* LDUR and LDR with a new base */
        const uint32_t how = (i >> 10) & 3;
        const uint64_t off = (uint64_t)sext((i >> 12) & 0x1FF, 9);
        if (how == 2 || (how && rn == rt && rn != 31)) {
            return false;
        }
        const uint64_t at = how == 1 ? base : base + off;
        if (!base || !load_range(at, 1u << size)) {
            return false;
        }
        set(r, rt, load(at, size), true);
        if (how) {
            set_sp(r, rn, base + off, true);
        }
        return true;
    }
    if ((i & 0xFE400000) == 0xA8400000) { /* LDP of two X registers */
        const uint32_t how = (i >> 23) & 3, rt2 = (i >> 10) & 31;
        const uint64_t off = (uint64_t)sext((i >> 15) & 0x7F, 7) * 8;
        if (rt == rt2 || ((how & 1) && rn != 31 && (rn == rt || rn == rt2))) {
            return false;
        }
        const uint64_t at = how == 1 ? base : base + off;
        if (!base || !load_range(at, 16)) {
            return false;
        }
        const uint64_t a = load(at, 3), b = load(at + 8, 3);
        set(r, rt, a, true);
        set(r, rt2, b, true);
        if (how & 1) {
            set_sp(r, rn, base + off, true);
        }
        return true;
    }
    return false;
}

bool o2n_spin_step(O2nSpinRegs *r)
{
    if (!r || !load_range(r->pc, 4) || (r->pc & 3)) {
        return false;
    }
    const uint32_t i = (uint32_t)load(r->pc, 2), rt = i & 31;
    uint64_t next = r->pc + 4;
    if ((i & 0xFFFFF01F) == 0xD503201F || (i & 0xFFFFF01F) == 0xD503301F) {
        /* hints (NOP, YIELD, BTI), barriers, CLREX */
    } else if ((i & 0xFFFFFFE0) == 0xD51B4200) { /* MSR NZCV */
        r->nzcv = (uint32_t)get(r, rt) & 0xF0000000;
    } else if ((i & 0xFC000000) == 0x14000000) { /* B */
        next = r->pc + (uint64_t)(sext(i & 0x3FFFFFF, 26) * 4);
    } else if ((i & 0xFF000010) == 0x54000000) { /* B.cond */
        if (cond_holds(r->nzcv, i & 15)) {
            next = r->pc + (uint64_t)(sext((i >> 5) & 0x7FFFF, 19) * 4);
        }
    } else if ((i & 0x7E000000) == 0x34000000) { /* CBZ, CBNZ */
        const uint64_t v = i >> 31 ? get(r, rt) : (uint32_t)get(r, rt);
        if ((v != 0) == (bool)((i >> 24) & 1)) {
            next = r->pc + (uint64_t)(sext((i >> 5) & 0x7FFFF, 19) * 4);
        }
    } else if ((i & 0x7E000000) == 0x36000000) { /* TBZ, TBNZ */
        const uint32_t bit = ((i >> 19) & 31) | (i >> 31 << 5);
        if (((get(r, rt) >> bit) & 1) == ((i >> 24) & 1)) {
            next = r->pc + (uint64_t)(sext((i >> 5) & 0x3FFF, 14) * 4);
        }
    } else if (!compute(r, i) && !load_regs(r, i)) {
        return false;
    }
    r->pc = next;
    return true;
}

static bool same(const O2nSpinRegs *a, const O2nSpinRegs *b)
{
    uint64_t d = (a->sp ^ b->sp) | (a->pc ^ b->pc) | (a->nzcv ^ b->nzcv);
    for (uint32_t k = 0; k < 31; k++) {
        d |= a->x[k] ^ b->x[k];
    }
    return !d;
}

bool o2n_spin_waits(const O2nSpinRegs *at, uint64_t *site)
{
    if (!site) {
        return false;
    }
    *site = 0;
    if (!at || !at->pc || (at->pc & 3) || at->pc > UINT64_MAX - 20 ||
        !at->sp || (at->sp & 15) || at->sp > UINT64_MAX - 64) {
        return false;
    }
    O2nSpinRegs r, at_try;
    o2n_memcpy(&r, at, sizeof(r));

    /* The flagless CAS and counter leave NZCV as it was in the game.
       Decode the exact failure tail: pop LR, optional MOV to Rs, optional
       third scratch reload (SP base), pair pop, then branch to site+4. */
    if (load(r.pc, 2) != 0xF84207FEu || !o2n_spin_step(&r)) {
        return false;
    }
    uint32_t rs = 31;
    uint64_t expects = 0;
    uint32_t i = (uint32_t)load(r.pc, 2);
    if ((i & 0x7FE0FFE0u) == 0x2A0003E0u) {
        rs = i & 31;
        expects = get(&r, rs);
        if (!o2n_spin_step(&r)) {
            return false;
        }
        i = (uint32_t)load(r.pc, 2);
    }
    uint32_t pop = 0xA8C103E0u; /* ldp ..., [sp], #16 */
    if ((i & 0xFFFFFFE0u) == 0xF9400BE0u) { /* ldr ..., [sp, #16] */
        if (!o2n_spin_step(&r)) {
            return false;
        }
        i = (uint32_t)load(r.pc, 2);
        pop = 0xA8C203E0u; /* ldp ..., [sp], #32 */
    }
    if ((i & 0xFFFF83E0u) != pop || !o2n_spin_step(&r) ||
        (load(r.pc, 2) & 0xFC000000u) != 0x14000000u || !o2n_spin_step(&r)) {
        return false;
    }

    if (r.pc <= 4) {
        return false;
    }
    /* At the try the registers were these, but for the expected value. */
    o2n_memcpy(&at_try, &r, sizeof(at_try));
    at_try.pc = r.pc - 4;
    set(&at_try, rs, expects, true);
    *site = at_try.pc;
    for (uint32_t k = 0; k < LOOP_STEPS; k++) {
        if (r.pc == at_try.pc) {
            return same(&r, &at_try);
        }
        if (!o2n_spin_step(&r)) {
            return false;
        }
    }
    return false;
}

uint64_t o2n_spin_ns(uint64_t tries)
{
    uint64_t round = tries / O2N_SPIN_TRIES;
    round = round ? round - 1 : 0;
    return O2N_SPIN_SLEEP_NS << (round < O2N_SPIN_DOUBLINGS ? round : O2N_SPIN_DOUBLINGS);
}
