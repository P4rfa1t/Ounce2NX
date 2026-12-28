/* Misaligned atomics: see o2n/misalign.h.

   o2n_misalign_fault runs in the exception entry, on its own stack, while
   the faulting thread may hold any lock of the runtime's: general registers
   only (the entry saves no SIMD state), no libc, no logging. Built without
   __SWITCH__ (the host test) it is the interpreter alone. */
#pragma GCC target("general-regs-only")
#pragma GCC optimize("no-tree-loop-distribute-patterns")

#include "o2n/misalign.h"

#ifdef __SWITCH__
#include <switch.h>

#include "o2n/boot.h"
#include "o2n/gate.h"
#include "o2n/log.h"
#endif

/* Words read past the LDXR at most: the longest loop the rewrite makes
   (a narrow signed LDSMAX) has 7 instructions after it. */
#define MAX_WORDS 24

#define A64_CLREX 0xD5033F5Fu

O2nMisalign g_o2n_misalign;

static uint64_t reg(const uint64_t *x, unsigned r)
{
    return r == 31 ? 0 : x[r]; /* 31 is the zero register here */
}

static uint64_t base_reg(const uint64_t *x, unsigned r)
{
    return x[r]; /* 31 is sp (x[31]) for an address */
}

static void set(uint64_t *x, unsigned r, uint64_t v, bool sf)
{
    if (r != 31) {
        x[r] = sf ? v : (uint32_t)v;
    }
}

static uint64_t load(uint64_t a, unsigned sz)
{
    const void *p = (const void *)(uintptr_t)a;
    switch (sz) {
    case 0:
        return *(const volatile uint8_t *)p;
    case 1: {
        uint16_t v;
        __builtin_memcpy(&v, p, 2);
        return v;
    }
    case 2: {
        uint32_t v;
        __builtin_memcpy(&v, p, 4);
        return v;
    }
    default: {
        uint64_t v;
        __builtin_memcpy(&v, p, 8);
        return v;
    }
    }
}

static void store(uint64_t a, unsigned sz, uint64_t v)
{
    void *p = (void *)(uintptr_t)a;
    switch (sz) {
    case 0:
        *(volatile uint8_t *)p = (uint8_t)v;
        break;
    case 1: {
        uint16_t w = (uint16_t)v;
        __builtin_memcpy(p, &w, 2);
        break;
    }
    case 2: {
        uint32_t w = (uint32_t)v;
        __builtin_memcpy(p, &w, 4);
        break;
    }
    default:
        __builtin_memcpy(p, &v, 8);
        break;
    }
}

/* NZCV (bits 31:28) of a - b. */
static uint32_t subs_flags(uint64_t a, uint64_t b, bool sf)
{
    uint32_t n, z, c, v;
    if (sf) {
        uint64_t r = a - b;
        n = (uint32_t)(r >> 63);
        z = r == 0;
        c = a >= b;
        v = (uint32_t)(((a ^ b) & (a ^ r)) >> 63);
    } else {
        uint32_t a32 = (uint32_t)a, b32 = (uint32_t)b, r = a32 - b32;
        n = r >> 31;
        z = r == 0;
        c = a32 >= b32;
        v = ((a32 ^ b32) & (a32 ^ r)) >> 31;
    }
    return n << 31 | z << 30 | c << 29 | v << 28;
}

static bool cond_holds(unsigned cond, uint32_t f)
{
    bool n = (f >> 31) & 1, z = (f >> 30) & 1, c = (f >> 29) & 1, v = (f >> 28) & 1, r;
    switch (cond >> 1) {
    case 0: r = z; break;
    case 1: r = c; break;
    case 2: r = n; break;
    case 3: r = v; break;
    case 4: r = c && !z; break;
    case 5: r = n == v; break;
    case 6: r = n == v && !z; break;
    default: r = true; break;
    }
    return (cond & 1) && cond != 15 ? !r : r;
}

/* One data-processing instruction of the kinds the rewrite's loops use;
   false if insn is none of them. */
static bool alu(uint32_t i, uint64_t *x, uint32_t *f)
{
    bool sf = i >> 31;
    unsigned rd = i & 31, rn = (i >> 5) & 31, rm = (i >> 16) & 31;
    uint64_t a = reg(x, rn), b = reg(x, rm), r;
    switch (i & 0x7FE0FC00u) { /* shifted register, no shift */
    case 0x0B000000u: /* ADD */
        r = a + b;
        break;
    case 0x0A200000u: /* BIC */
        r = a & ~b;
        break;
    case 0x4A000000u: /* EOR */
        r = a ^ b;
        break;
    case 0x2A000000u: /* ORR (MOV) */
        r = a | b;
        break;
    case 0x6B000000u: /* SUBS (CMP) */
        *f = subs_flags(a, b, sf);
        r = a - b;
        break;
    default:
        if ((i & 0x7FE00C00u) == 0x1A800000u) { /* CSEL */
            r = cond_holds((i >> 12) & 15, *f) ? a : b;
        } else if ((i & 0xFFFF0000u) == 0x13000000u || (i & 0xFFFF0000u) == 0x53000000u) {
            /* SBFM / UBFM Wd, Wn, #0, #imms: SXTB, SXTH, UXTB, UXTH */
            unsigned imms = (i >> 10) & 63;
            if (imms >= 31) {
                return false;
            }
            uint32_t keep = (2u << imms) - 1, v = (uint32_t)a & keep;
            if ((i & 0x40000000u) == 0 && ((v >> imms) & 1)) {
                v |= ~keep;
            }
            r = v;
            sf = false;
        } else if ((i & 0x7F800000u) == 0x11000000u && rd != 31 && rn != 31) {
            /* ADD (immediate), neither operand sp */
            r = a + ((uint64_t)((i >> 10) & 0xFFF) << ((i >> 22) & 1 ? 12 : 0));
        } else {
            return false;
        }
        break;
    }
    set(x, rd, r, sf);
    return true;
}

bool o2n_misalign_target(uint32_t insn, const uint64_t *x, uint64_t *addr, unsigned *size)
{
    if ((insn & 0x3FFF7C00u) != 0x085F7C00u) { /* LDXR / LDAXR, any size */
        return false;
    }
    *addr = base_reg(x, (insn >> 5) & 31);
    *size = 1u << (insn >> 30);
    return true;
}

int o2n_misalign_run(uint64_t pc, uint64_t *x, uint32_t *nzcv, uint64_t *next)
{
    const uint32_t *code = (const uint32_t *)(uintptr_t)pc;
    uint32_t i = code[0];
    uint64_t addr;
    unsigned size;
    if (!o2n_misalign_target(i, x, &addr, &size)) {
        return O2N_MISALIGN_RUN_NOT_LDXR;
    }
    if ((addr & 15) + size > 16) {
        return O2N_MISALIGN_RUN_CROSSES;
    }
    unsigned sz = i >> 30;
    uint64_t t[32];
    for (unsigned k = 0; k < 32; k++) {
        t[k] = x[k];
    }
    uint32_t f = *nzcv & 0xF0000000u;
    set(t, i & 31, load(addr, sz), true);
    unsigned status = 32; /* the STXR's status register, once it ran */
    bool done = false;
    for (unsigned k = 1; k < MAX_WORDS && !done; k++) {
        uint32_t w = code[k];
        uint64_t at = pc + 4ull * k;
        if (status < 32) {
            /* The store is done; the loop's CBNZ on its status must follow. */
            if ((w & 0xFF00001Fu) != (0x35000000u | status)) {
                return O2N_MISALIGN_RUN_UNKNOWN;
            }
            *next = at + 4;
            done = true;
            continue;
        }
        if ((w & 0x3FE07C00u) == 0x08007C00u) { /* STXR / STLXR */
            unsigned rt = w & 31, rn = (w >> 5) & 31, ws = (w >> 16) & 31;
            if (w >> 30 != sz || base_reg(t, rn) != addr) {
                return O2N_MISALIGN_RUN_OTHER_STORE;
            }
            if (ws == 31) {
                return O2N_MISALIGN_RUN_UNKNOWN;
            }
            store(addr, sz, reg(t, rt));
            set(t, ws, 0, false); /* stored */
            status = ws;
            continue;
        }
        if ((w & 0xFF000010u) == 0x54000000u) { /* B.cond */
            if (!cond_holds(w & 15, f)) {
                continue;
            }
            int32_t off = (int32_t)(w << 8) >> 13; /* imm19, sign-extended */
            uint64_t to = at + (uint64_t)((int64_t)off * 4);
            /* Only away from the store, to a CLREX: a CAS's failed compare. */
            if (*(const uint32_t *)(uintptr_t)to != A64_CLREX) {
                return O2N_MISALIGN_RUN_UNKNOWN;
            }
            *next = to;
            done = true;
            continue;
        }
        if (!alu(w, t, &f)) {
            return O2N_MISALIGN_RUN_UNKNOWN;
        }
    }
    if (!done) {
        return O2N_MISALIGN_RUN_TOO_LONG;
    }
    for (unsigned k = 0; k < 32; k++) {
        x[k] = t[k];
    }
    *nzcv = f;
    return O2N_MISALIGN_RUN_OK;
}

#ifdef __SWITCH__

/* ThreadExceptionFrameA64 (commit_asm.s). */
#define F_LR 0x48
#define F_PC 0x58
#define F_PSTATE 0x60

static uint64_t rd64(const uint8_t *p)
{
    return *(const uint64_t *)p;
}

static void wr64(uint8_t *p, uint64_t v)
{
    *(uint64_t *)p = v;
}

static uint32_t refuse(uint64_t pc, uint32_t why)
{
    g_o2n_misalign.refused++;
    g_o2n_misalign.refused_pc = pc;
    g_o2n_misalign.refused_why = why;
    return O2N_MISALIGN_REFUSED;
}

uint32_t o2n_misalign_fault(uint64_t *x, uint8_t *frame)
{
    uint64_t pc = rd64(frame + F_PC);
    uint64_t addr;
    unsigned size;
    if (!o2n_misalign_target(*(const uint32_t *)(uintptr_t)pc, x, &addr, &size)) {
        return refuse(pc, O2N_MISALIGN_RUN_NOT_LDXR);
    }
    /* A 16-byte block never crosses a page: one query covers the access. A
       fault here would be a fault in the exception, which ends the process. */
    MemoryInfo mi;
    u32 pi;
    if (R_FAILED(svcQueryMemory(&mi, &pi, addr))) {
        return refuse(pc, 16);
    }
    if (mi.type == MemType_Unmapped) {
        return O2N_MISALIGN_UNMAPPED;
    }
    if ((mi.perm & Perm_Rw) != Perm_Rw) {
        return O2N_MISALIGN_READ_ONLY;
    }
    uint32_t pstate = *(const uint32_t *)(frame + F_PSTATE), nzcv = pstate & 0xF0000000u;
    uint64_t next = 0;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    int rc = o2n_misalign_run(pc, x, &nzcv, &next);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    if (rc != O2N_MISALIGN_RUN_OK) {
        return refuse(pc, (uint32_t)rc);
    }
    for (unsigned k = 0; k < 9; k++) {
        wr64(frame + 8 * k, x[k]);
    }
    wr64(frame + F_LR, x[30]);
    *(uint32_t *)(frame + F_PSTATE) = (pstate & 0x0FFFFFFFu) | nzcv;
    wr64(frame + F_PC, next);
    if (!g_o2n_misalign.count) {
        g_o2n_misalign.first_pc = pc;
    }
    g_o2n_misalign.count++;
    return O2N_MISALIGN_DONE;
}

/* The loop the rewrite makes for LDADD, on a misaligned address. */
static uint32_t add32(uint64_t addr, uint32_t inc)
{
    uint32_t old, sum, st;
    __asm__ volatile("1: ldxr %w0, [%3]\n"
                     "   add  %w1, %w0, %w4\n"
                     "   stxr %w2, %w1, [%3]\n"
                     "   cbnz %w2, 1b\n"
                     : "=&r"(old), "=&r"(sum), "=&r"(st)
                     : "r"(addr), "r"(inc)
                     : "memory");
    return old;
}

static uint64_t add64(uint64_t addr, uint64_t inc)
{
    uint64_t old, sum;
    uint32_t st;
    __asm__ volatile("1: ldaxr %0, [%3]\n"
                     "   add   %1, %0, %4\n"
                     "   stlxr %w2, %1, [%3]\n"
                     "   cbnz  %w2, 1b\n"
                     : "=&r"(old), "=&r"(sum), "=&r"(st)
                     : "r"(addr), "r"(inc)
                     : "memory");
    return old;
}

bool o2n_misalign_selftest(uint64_t unmapped)
{
    static uint8_t buf[32] __attribute__((aligned(16)));
    uint64_t a = (uintptr_t)buf + 5; /* 5..8: misaligned, in one 16-byte block */
    store(a, 2, 41);
    O2N_INFO("misaligned atomics self-test: an add at 0x%lx (if the log ends here, the "
             "exception entry does not run them)",
             (unsigned long)a);
    o2n_logfile_pump();
    o2n_summary_write("Stopped in the misaligned atomics self-test (the exception entry did not "
                      "run a misaligned exclusive loop). See last.log.");
    uint32_t old = add32(a, 1);
    uint64_t now = load(a, 2);
    bool ok = old == 41 && now == 42 && buf[4] == 0 && buf[9] == 0 && g_o2n_misalign.count == 1;
    O2N_INFO("misaligned atomics self-test: returned %u, memory %lu (want 41, 42), %lu run",
             old, (unsigned long)now, (unsigned long)g_o2n_misalign.count);
    if (ok && unmapped) {
        uint64_t b = unmapped + 0x31;
        O2N_INFO("misaligned atomics self-test: an add at 0x%lx, not mapped yet (if the log ends "
                 "here, an unmapped address is not mapped for it)",
                 (unsigned long)b);
        o2n_logfile_pump();
        uint64_t o = add64(b, 5);
        uint64_t n = load(b, 3);
        ok = o == 0 && n == 5 && g_o2n_misalign.count == 2;
        O2N_INFO("misaligned atomics self-test: returned %lu, memory %lu (want 0, 5), %lu run",
                 (unsigned long)o, (unsigned long)n, (unsigned long)g_o2n_misalign.count);
    }
    if (!ok) {
        O2N_ERR("misaligned atomics self-test: wrong result (refused %lu, why %u)",
                (unsigned long)g_o2n_misalign.refused, g_o2n_misalign.refused_why);
    }
    g_o2n_misalign.count = 0;
    g_o2n_misalign.first_pc = 0;
    return ok;
}

void o2n_misalign_log_status(void)
{
    uint64_t n = __atomic_load_n(&g_o2n_misalign.count, __ATOMIC_RELAXED);
    uint64_t r = __atomic_load_n(&g_o2n_misalign.refused, __ATOMIC_RELAXED);
    if (!n && !r) {
        return;
    }
    char first[48] = "", last[48] = "";
    if (n) {
        o2n_gate_describe(g_o2n_misalign.first_pc, first, sizeof(first));
    }
    if (r) {
        o2n_gate_describe(g_o2n_misalign.refused_pc, last, sizeof(last));
    }
    O2N_INFO("misaligned atomics: %lu run by the exception entry (the first at %s); %lu refused "
             "(the last at %s, reason %u)",
             (unsigned long)n, n ? first : "-", (unsigned long)r, r ? last : "-",
             g_o2n_misalign.refused_why);
}

#endif
