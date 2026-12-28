/* Misaligned atomics (o2n/misalign.h): the rewrite's real stubs for LSE
 * atomics, run on an ARMv8.0 CPU (qemu-aarch64 -cpu cortex-a57) on addresses
 * that are not aligned to their size. The misaligned LDXR raises SIGBUS; the
 * handler does what the exception entry does on the console: it runs the
 * loop through o2n_misalign_run (one at a time) and resumes after it.
 *
 * Build and run from the repository root (an AArch64 Linux cross compiler
 * and qemu-user):
 *   aarch64-linux-gnu-gcc -O2 -static -pthread -Iinclude \
 *     tests/misalign_aarch64.c src/runtime/misalign.c src/runtime/rewrite.c \
 *     src/common/util.c -o /tmp/o2n-misalign
 *   qemu-aarch64 -cpu cortex-a57 /tmp/o2n-misalign */
#define _GNU_SOURCE
#include "o2n/misalign.h"
#include "o2n/rewrite.h"

#include <assert.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <ucontext.h>

typedef struct {
    uint64_t x[30];
    uint64_t nzcv;
} Ctx;
typedef void (*Fn)(Ctx *);

static uint64_t rng = 0x9e3779b97f4a7c15;
static uint64_t rnd(void)
{
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    return rng;
}

static int lock;
static long handled, refused;

static void on_bus(int sig, siginfo_t *si, void *ucp)
{
    (void)sig;
    (void)si;
    ucontext_t *uc = ucp;
    mcontext_t *m = &uc->uc_mcontext;
    while (__atomic_exchange_n(&lock, 1, __ATOMIC_ACQUIRE)) {
    }
    uint64_t x[32];
    for (int k = 0; k < 31; k++) {
        x[k] = m->regs[k];
    }
    x[31] = m->sp;
    uint32_t nzcv = (uint32_t)m->pstate & 0xF0000000u;
    uint64_t next = 0;
    int rc = o2n_misalign_run(m->pc, x, &nzcv, &next);
    if (rc != O2N_MISALIGN_RUN_OK) {
        fprintf(stderr, "refused (%d) at pc 0x%llx, insn 0x%08x\n", rc, (unsigned long long)m->pc,
                *(uint32_t *)m->pc);
        abort();
    }
    for (int k = 0; k < 31; k++) {
        m->regs[k] = x[k];
    }
    m->pstate = (m->pstate & 0x0FFFFFFFull) | nzcv;
    m->pc = next;
    handled++;
    __atomic_store_n(&lock, 0, __ATOMIC_RELEASE);
}

/* stp/ldp with a signed offset, 64-bit. */
static uint32_t stp(unsigned t, unsigned t2, unsigned n, int off, bool pre)
{
    return (pre ? 0xA9800000u : 0xA9000000u) | (((uint32_t)(off / 8) & 0x7F) << 15) | (t2 << 10) |
           (n << 5) | t;
}
static uint32_t ldp(unsigned t, unsigned t2, unsigned n, int off)
{
    return 0xA9400000u | (((uint32_t)(off / 8) & 0x7F) << 15) | (t2 << 10) | (n << 5) | t;
}

/* fn(ctx): x0..x29 and NZCV from ctx, the one instruction (rewritten into a
   branch to its stub), x0..x29 and NZCV back into ctx. x30 holds ctx. */
static Fn make(uint32_t insn)
{
    uint32_t *code = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    assert(code != MAP_FAILED);
    unsigned n = 0;
    code[n++] = stp(29, 30, 31, -0x60, true);
    for (unsigned r = 19; r < 29; r += 2) {
        code[n++] = stp(r, r + 1, 31, 0x10 + (r - 19) * 8, false);
    }
    code[n++] = 0xAA0003FEu; /* mov x30, x0 */
    code[n++] = 0xF9407BC0u; /* ldr x0, [x30, #0xf0] */
    code[n++] = 0xD51B4200u; /* msr nzcv, x0 */
    for (unsigned r = 0; r < 30; r += 2) {
        code[n++] = ldp(r, r + 1, 30, r * 8);
    }
    unsigned site = n;
    code[n++] = insn;
    for (unsigned r = 0; r < 30; r += 2) {
        code[n++] = stp(r, r + 1, 30, r * 8, false);
    }
    code[n++] = 0xD53B4200u; /* mrs x0, nzcv */
    code[n++] = 0xF9007BC0u; /* str x0, [x30, #0xf0] */
    for (unsigned r = 19; r < 29; r += 2) {
        code[n++] = ldp(r, r + 1, 31, 0x10 + (r - 19) * 8);
    }
    code[n++] = 0xA8C67BFDu; /* ldp x29, x30, [sp], #0x60 */
    code[n++] = 0xD65F03C0u; /* ret */
    O2nRewriteTarget t = {.text = code + site, .text_words = 1, .text_addr = (uintptr_t)(code + site),
                          .patch = code + 512, .patch_cap = 256, .patch_addr = (uintptr_t)(code + 512)};
    O2nRewriteOptions opt = {0};
    O2nRewriteStats st;
    char err[256];
    int rc = o2n_rewrite_apply(&t, &opt, &st, err, sizeof(err));
    if (rc) {
        fprintf(stderr, "rewrite 0x%08x: %s\n", insn, err);
    }
    assert(rc == 0 && st.sites[O2N_SITE_LSE] == 1);
    __builtin___clear_cache((char *)code, (char *)code + 4096);
    assert(!mprotect(code, 4096, PROT_READ | PROT_EXEC));
    return (Fn)code;
}

static int64_t sext(uint64_t v, unsigned bits)
{
    return bits == 64 ? (int64_t)v : (int64_t)(v << (64 - bits)) >> (64 - bits);
}

static const char *const NAMES[10] = {"LDADD", "LDCLR", "LDEOR", "LDSET", "LDSMAX",
                                      "LDSMIN", "LDUMAX", "LDUMIN", "SWP", "CAS"};

static long cases;

/* kind 0..7: LD<op>, 8: SWP, 9: CAS. */
static void one(unsigned kind, unsigned sz, unsigned order, unsigned rs, unsigned rt, unsigned rn,
                unsigned off, unsigned mode)
{
    uint32_t insn;
    unsigned a = order & 1, r = order >> 1;
    if (kind == 9) {
        insn = 0x08A07C00u | sz << 30 | a << 22 | rs << 16 | r << 15 | rn << 5 | rt;
    } else {
        insn = 0x38200000u | sz << 30 | a << 23 | r << 22 | rs << 16 | (kind == 8) << 15 |
               (kind == 8 ? 0 : kind) << 12 | rn << 5 | rt;
    }
    Fn fn = make(insn);
    unsigned bits = 8u << sz;
    uint64_t mask = bits == 64 ? ~0ull : (1ull << bits) - 1;
    static uint8_t block[64] __attribute__((aligned(16)));
    for (unsigned k = 0; k < sizeof(block); k++) {
        block[k] = (uint8_t)rnd();
    }
    uint8_t before[64];
    uint64_t addr = (uintptr_t)block + 16 + off;
    uint64_t old = 0;
    memcpy(&old, (void *)addr, 1u << sz);
    Ctx c;
    for (unsigned k = 0; k < 30; k++) {
        c.x[k] = rnd();
    }
    c.x[rn] = addr;
    if (kind == 9 && mode == 0) {
        c.x[rs] = (c.x[rs] & ~mask) | old; /* the compare succeeds */
    }
    c.nzcv = (uint64_t)(rnd() & 0xF) << 28;
    Ctx want = c;
    memcpy(before, block, sizeof(block));
    uint64_t v = (rs == 31 ? 0 : c.x[rs]) & mask, nv = old;
    bool sf = sz == 3;
    switch (kind) {
    case 0: nv = old + v; break;
    case 1: nv = old & ~v; break;
    case 2: nv = old ^ v; break;
    case 3: nv = old | v; break;
    case 4: nv = sext(old, bits) > sext(v, bits) ? old : v; break;
    case 5: nv = sext(old, bits) < sext(v, bits) ? old : v; break;
    case 6: nv = old > v ? old : v; break;
    case 7: nv = old < v ? old : v; break;
    case 8: nv = v; break;
    case 9: nv = old == v ? (rt == 31 ? 0 : c.x[rt]) : old; break;
    }
    nv &= mask;
    if (kind == 9) {
        if (rs != 31) {
            want.x[rs] = sf ? old : (uint32_t)old;
        }
    } else if (rt != 31) {
        want.x[rt] = old;
    }
    memcpy(before + 16 + off, &nv, 1u << sz);
    long h = handled;
    fn(&c);
    long expect_faults = (off & ((1u << sz) - 1)) ? 1 : 0;
    if (memcmp(&c, &want, sizeof(c)) || memcmp(block, before, sizeof(block)) ||
        handled - h != expect_faults) {
        fprintf(stderr, "%s size %u order %u rs %u rt %u rn %u off %u: wrong (faults %ld)\n",
                NAMES[kind], sz, order, rs, rt, rn, off, handled - h);
        for (unsigned k = 0; k < 30; k++) {
            if (c.x[k] != want.x[k]) {
                fprintf(stderr, "  x%u 0x%llx want 0x%llx\n", k, (unsigned long long)c.x[k],
                        (unsigned long long)want.x[k]);
            }
        }
        if (c.nzcv != want.nzcv) {
            fprintf(stderr, "  nzcv 0x%llx want 0x%llx\n", (unsigned long long)c.nzcv,
                    (unsigned long long)want.nzcv);
        }
        exit(1);
    }
    munmap((void *)fn, 4096);
    cases++;
}

static uint64_t shared[4] __attribute__((aligned(16)));
static Fn shared_fn;
static void *adder(void *unused)
{
    (void)unused;
    Ctx c;
    memset(&c, 0, sizeof(c));
    for (int i = 0; i < 1000; i++) {
        c.x[3] = (uintptr_t)shared + 3; /* rn */
        c.x[1] = 1;                     /* rs */
        shared_fn(&c);
    }
    return NULL;
}

int main(void)
{
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = on_bus;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGBUS, &sa, NULL);

    for (unsigned kind = 0; kind < 10; kind++) {
        for (unsigned sz = 0; sz < 4; sz++) {
            unsigned size = 1u << sz;
            for (unsigned off = 0; off + size <= 16; off++) {
                for (unsigned order = 0; order < 4; order++) {
                    for (unsigned mode = 0; mode < (kind == 9 ? 2u : 1u); mode++) {
                        unsigned rs, rt, rn;
                        do {
                            rs = rnd() % 30;
                            rt = rnd() % 10 == 0 ? 31 : rnd() % 30;
                            rn = rnd() % 30;
                        } while (rn == rs || rn == rt || (rt == rs && kind != 9) ||
                                 (kind == 9 && rt == rs));
                        one(kind, sz, order, rs, rt, rn, off, mode);
                    }
                }
            }
        }
    }
    printf("misaligned atomics: %ld stub cases (all kinds, sizes and offsets in a 16-byte "
           "block), %ld misaligned ones run by the interpreter\n",
           cases, handled);

    /* Four threads add 1 at the same misaligned address 1000 times each. */
    shared_fn = make(0x38200000u | 2u << 30 | 1u << 16 | 3u << 5 | 2u); /* ldadd w1, w2, [x3] */
    pthread_t th[4];
    long h = handled;
    for (int i = 0; i < 4; i++) {
        assert(!pthread_create(th + i, NULL, adder, NULL));
    }
    for (int i = 0; i < 4; i++) {
        assert(!pthread_join(th[i], NULL));
    }
    uint32_t sum;
    memcpy(&sum, (uint8_t *)shared + 3, 4);
    printf("misaligned atomics: 4 threads x 1000 adds at an odd address -> %u (%ld run)\n", sum,
           handled - h);
    if (sum != 4000 || refused) {
        return 1;
    }
    return 0;
}
