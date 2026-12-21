/*
 * Self-test: runs a small synthetic ARMv8.3 + LSE + RCpc function through the
 * exact path a game takes (rewrite, MapProcessCodeMemory, permissions, SVC
 * gate) and checks its results. Proves on the console, before any game code
 * runs, that the primitive works and that rewritten code executes.
 */

#include <switch.h>

#include <stdio.h>
#include <string.h>

#include "o2n/boot.h"
#include "o2n/gate.h"
#include "o2n/loader.h"
#include "o2n/log.h"
#include "o2n/pacga.h"
#include "o2n/rewrite.h"
#include "o2n/spinsleep.h"
#include "o2n/util.h"

/* Assembled with llvm-mc -mattr=+v8.3a,+lse,+rcpc from:
 *     pacibsp
 *     stp   x29, x30, [sp, #-16]!
 *     mov   x2, #5
 *     ldaddal x2, x3, [x0]        ; mem[0] 10 -> 15, x3 = 10
 *     str   x3, [x0, #8]
 *     mov   x4, #15
 *     mov   x5, #42
 *     casal x4, x5, [x0]          ; mem[0] 15 -> 42, x4 = 15
 *     str   x4, [x0, #16]
 *     ldapr x6, [x0]              ; 42
 *     str   x6, [x0, #24]
 *     mrs   x7, cntpct_el0        ; scaled to 31.25 MHz by the rewrite
 *     str   x7, [x0, #32]
 *     mov   x9, x0
 *     mov   w1, #33               ; GetInfo id 33: answered by the gate
 *     mov   w2, #0
 *     mov   x3, #0
 *     svc   #0x29
 *     stp   x0, x1, [x9, #40]
 *     mov   w1, #0                ; GetInfo CoreMask: real kernel call
 *     mov   w2, #0xffff8001
 *     mov   x3, #0
 *     svc   #0x29
 *     stp   x0, x1, [x9, #56]
 *     mov   x17, #0x1234
 *     mov   x16, sp
 *     cmp   x9, x9
 *     pacga x3, x17, sp           ; uses the pre-instruction SP
 *     pacga x17, x17, x16         ; same inputs, destination alias
 *     stp   x3, x17, [x9, #72]
 *     mrs   x8, nzcv
 *     str   x8, [x9, #88]
 *     add   x10, x9, #96
 *     mov   x11, #0x105
 *     mov   x12, #-1
 *     swpalb w11, w12, [x10]      ; byte swap returns zero-extended 0xfe
 *     str   x12, [x9, #104]
 *     mov   x11, #0x1001
 *     ldclrh w11, w11, [x10]      ; source/destination alias, 0xf005 -> 0xe004
 *     str   x11, [x9, #112]
 *     mov   w13, #3
 *     staddl w13, [x10]           ; discard old word, add three
 *     mov   x14, x10
 *     ldeor xzr, x14, [x14]       ; address/destination alias, zero source
 *     str   x14, [x9, #120]
 *     sub   sp, sp, #16
 *     str   x11, [sp]
 *     swp   xzr, xzr, [sp]        ; discard old doubleword, write zero
 *     ldadd x13, x15, [sp]        ; use the original SP, 0 -> 3
 *     ldr   x16, [sp]
 *     add   sp, sp, #16
 *     stp   x15, x16, [x9, #128]
 *     ldp   x29, x30, [sp], #16
 *     retab
 */
static const uint32_t k_blob[] = {
    0xd503237f, 0xa9bf7bfd, 0xd28000a2, 0xf8e20003, 0xf9000403, 0xd28001e4, 0xd2800545,
    0xc8e4fc05, 0xf9000804, 0xf8bfc006, 0xf9000c06, 0xd53be027, 0xf9001007, 0xaa0003e9,
    0x52800421, 0x52800002, 0xd2800003, 0xd4000521, 0xa9028520, 0x52800001, 0x52900022,
    0x72bfffe2, 0xd2800003, 0xd4000521, 0xa9038520, 0xd2824691, 0x910003f0, 0xeb09013f,
    0x9adf3223, 0x9ad03231, 0xa904c523, 0xd53b4208, 0xf9002d28, 0x9101812a, 0xd28020ab,
    0x9280000c, 0x38eb814c, 0xf900352c, 0xd282002b, 0x782b114b, 0xf900392b, 0x5280006d,
    0xb86d015f, 0xaa0a03ee, 0xf83f21ce, 0xf9003d2e, 0xd10043ff, 0xf90003eb, 0xf83f83ff,
    0xf82d03ef, 0xf94003f0, 0x910043ff, 0xa908412f, 0xa8c17bfd, 0xd65f0fff,
};

/* Each entry uses x0 (expected), x1 (desired), x2 (address) and returns x0. */
static const uint32_t k_cas_alias[] = {
    0xc8a07c40u, /* cas x0, x0, [x2] */
    0xc8a07c01u, /* cas x0, x1, [x0] */
    0xc8a07c42u, /* cas x0, x2, [x2] */
    0xc8bf7c41u, /* cas xzr, x1, [x2] */
    0xc8a07c5fu, /* cas x0, xzr, [x2] */
    0xc8bf7c5fu, /* cas xzr, xzr, [x2] */
};
static const uint32_t k_cas_sp[] = {
    0xa9bf7fe0u, /* stp x0, xzr, [sp, #-16]! */
    0xc8a07fe1u, /* cas x0, x1, [sp] */
    0xf84107e3u, /* ldr x3, [sp], #16 */
    0xf9000043u, /* str x3, [x2] */
    0xd65f03c0u, /* ret */
};
#define CAS_MATRIX 16u
#define CAS_WORDS (2 * (CAS_MATRIX + O2N_ARRAY_SIZE(k_cas_alias)))
#define PAGE 0x1000
_Static_assert(O2N_ARRAY_SIZE(k_blob) + CAS_WORDS + O2N_ARRAY_SIZE(k_cas_sp) + 2 <= PAGE / 4,
               "selftest text must fit before the patch page");

typedef uint64_t (*CasTest)(uint64_t, uint64_t, uint64_t *);

static bool check_cas_matrix(uint64_t entry)
{
    if (!entry) {
        return false;
    }
    for (unsigned size = 0; size < 4; size++) {
        uint64_t mask = UINT64_MAX >> (64 - (8u << size));
        for (unsigned order = 0; order < 4; order++) {
            CasTest cas = (CasTest)(uintptr_t)(entry + 8 * (4 * size + order));
            uint64_t cell = 0xfedcba9876543210ull;
            uint64_t old = cell;
            uint64_t desired = 0x123456789abcdef0ull;
            if (cas(old, desired, &cell) != (old & mask) ||
                cell != ((old & ~mask) | (desired & mask))) {
                return false;
            }
            old = cell;
            if (cas(old ^ 1, 0, &cell) != (old & mask) || cell != old) {
                return false;
            }
        }
    }
    uint64_t cell = 7, addr = (uint64_t)(uintptr_t)&cell;
    CasTest alias = (CasTest)(uintptr_t)(entry + 8 * CAS_MATRIX);
    if (alias(7, 9, &cell) != 7 || cell != 7) {
        return false;
    }
    alias = (CasTest)(uintptr_t)(entry + 8 * (CAS_MATRIX + 1));
    cell = addr;
    if (alias(addr, 9, &cell) != addr || cell != 9 ||
        alias(addr, 10, &cell) != 9 || cell != 9) {
        return false;
    }
    alias = (CasTest)(uintptr_t)(entry + 8 * (CAS_MATRIX + 2));
    if (alias(9, 10, &cell) != 9 || cell != addr) {
        return false;
    }
    alias = (CasTest)(uintptr_t)(entry + 8 * (CAS_MATRIX + 3));
    cell = 0;
    if (alias(17, 12, &cell) != 17 || cell != 12 ||
        alias(17, 13, &cell) != 17 || cell != 12) {
        return false;
    }
    alias = (CasTest)(uintptr_t)(entry + 8 * (CAS_MATRIX + 4));
    if (alias(12, 13, &cell) != 12 || cell != 0) {
        return false;
    }
    alias = (CasTest)(uintptr_t)(entry + 8 * (CAS_MATRIX + 5));
    if (alias(17, 13, &cell) != 17 || cell != 0) {
        return false;
    }
    alias = (CasTest)(uintptr_t)(entry + 4 * CAS_WORDS);
    return alias(17, 13, &cell) == 17 && cell == 13;
}

static bool check_tick_matrix(uint64_t entry)
{
    if (!entry) {
        return false;
    }
    uint64_t (*scale)(uint64_t) = (uint64_t (*)(uint64_t))(uintptr_t)entry;
    const uint64_t bases[] = {0, 384, 1ull << 54, 1ull << 63,
                             UINT64_MAX / 625 * 384, UINT64_MAX - 767};
    for (size_t k = 0; k < O2N_ARRAY_SIZE(bases); k++) {
        for (uint64_t r = 0; r < 768; r++) {
            uint64_t t = bases[k] + r;
            if (scale(t) != t / 384 * 625 + (t % 384) * 625 / 384) {
                return false;
            }
        }
    }
    return true;
}

typedef struct {
    uint64_t entry;
    uint64_t *mem;
    uint64_t cas_entry, tick_entry;
    bool cas_ok, tick_ok;
} BlobRun;

/* The blob runs on its own thread: if rewritten code faults, the crash
   handler logs it and ends this thread, and the launcher keeps running. */
static void blob_thread(void *arg)
{
    BlobRun *b = arg;
    if (!b || !b->entry || !b->mem) {
        return;
    }
    ((void (*)(uint64_t *))(uintptr_t)b->entry)(b->mem);
    b->cas_ok = check_cas_matrix(b->cas_entry);
    b->tick_ok = check_tick_matrix(b->tick_entry);
}

int o2n_selftest(char *err, size_t errsz)
{
    if (!err || !errsz) {
        return -1;
    }
    O2N_INFO("selftest: start");
    int ret = -1;
    uint64_t src = 0, dst = 0;
    bool mapped = false, heap = false;
    uint32_t rc;
    if (!envIsNso()) {
        snprintf(err, errsz, "needs the installed NSP (this is the NRO build)");
        return -1;
    }

    Handle self = o2n_loader_self(&rc);
    if (!self) {
        snprintf(err, errsz, "own process handle: 0x%x", rc);
        goto out;
    }
    O2N_INFO("selftest: own process handle ok");

    rc = o2n_heap_set_extra(O2N_HEAP_ALIGN, &src);
    if (R_FAILED(rc) || !src) {
        snprintf(err, errsz, "heap extend: 0x%x", rc);
        goto out;
    }
    heap = true;
    memset((void *)(uintptr_t)src, 0, 2 * PAGE);
    uint32_t *text = (uint32_t *)(uintptr_t)src;
    memcpy(text, k_blob, sizeof(k_blob));
    size_t cas_start = O2N_ARRAY_SIZE(k_blob), text_words = cas_start;
    for (unsigned size = 0; size < 4; size++) {
        for (unsigned order = 0; order < 4; order++) {
            text[text_words++] = 0x08a07c41u | size << 30 | (order >> 1) << 22 | (order & 1) << 15;
            text[text_words++] = 0xd65f03c0u;
        }
    }
    for (size_t k = 0; k < O2N_ARRAY_SIZE(k_cas_alias); k++) {
        text[text_words++] = k_cas_alias[k];
        text[text_words++] = 0xd65f03c0u;
    }
    memcpy(text + text_words, k_cas_sp, sizeof(k_cas_sp));
    text_words += O2N_ARRAY_SIZE(k_cas_sp);
    text[text_words++] = 0xd503201fu;
    text[text_words++] = 0xd65f03c0u;

    o2n_gate_reset();
    memset(g_o2n_gate.svc_allowed, 0xFF, sizeof(g_o2n_gate.svc_allowed));
    g_o2n_gate.scale_ticks = true;
    g_o2n_gate.svc_trace = O2N_TRACE_ALL;

    O2nRewriteOptions opt = {.scale_ticks = true,
                             .gate_entry = (uint64_t)(uintptr_t)&o2n_svc_trampoline,
                             .pacga_entry = (uint64_t)(uintptr_t)&o2n_pacga_trampoline,
                             .spin_entry = (uint64_t)(uintptr_t)&o2n_spin_entry};
    O2nRewriteStats st;
    char rerr[160];

    virtmemLock();
    dst = (uint64_t)(uintptr_t)virtmemFindCodeMemory(2 * PAGE, PAGE);
    O2nRewriteTarget t = {
        .text = (uint32_t *)(uintptr_t)src,
        .text_words = text_words,
        .text_addr = dst,
        .patch = (uint32_t *)(uintptr_t)(src + PAGE),
        .patch_cap = PAGE / 4,
        .patch_addr = dst + PAGE,
    };
    int ok = dst ? o2n_rewrite_apply(&t, &opt, &st, rerr, sizeof(rerr)) : -1;
    uint64_t tick_entry = t.patch_addr + t.patch_used * 4;
    if (ok == 0) {
        /* Execute the real emitted scaling sequence with an injected x0
           instead of an MRS, returning through the final RET in text. */
        size_t used;
        uint32_t *stub = t.patch + t.patch_used;
        if (o2n_rewrite_emit(0xd53be020u, dst + (text_words - 2) * 4, tick_entry,
                             &opt, stub, t.patch_cap - t.patch_used, &used) < 0) {
            snprintf(rerr, sizeof(rerr), "cannot emit tick matrix stub");
            ok = -1;
        } else {
            stub[0] = 0xd503201fu;
            t.patch_used += used;
        }
    }
    if (ok == 0) {
        rc = svcMapProcessCodeMemory(self, dst, src, 2 * PAGE);
    }
    virtmemUnlock();
    if (!dst) {
        snprintf(err, errsz, "no free code region");
        goto out;
    }
    if (ok != 0) {
        snprintf(err, errsz, "rewrite: %s", rerr);
        goto out;
    }
    O2N_INFO("selftest: rewrote ret_pac %u lse %u rcpc %u svc %u tick %u pacga %u (%zu patch words)",
             st.sites[O2N_SITE_RET_PAC], st.sites[O2N_SITE_LSE], st.sites[O2N_SITE_RCPC],
             st.sites[O2N_SITE_SVC], st.sites[O2N_SITE_TICK], st.sites[O2N_SITE_PACGA], t.patch_used);
    if (R_FAILED(rc)) {
        snprintf(err, errsz, "MapProcessCodeMemory: 0x%x", rc);
        goto out;
    }
    mapped = true;
    rc = svcSetProcessMemoryPermission(self, dst, 2 * PAGE, Perm_Rx);
    if (R_FAILED(rc)) {
        snprintf(err, errsz, "SetProcessMemoryPermission: 0x%x", rc);
        goto out;
    }
    O2N_INFO("selftest: mapped at 0x%lx, running", (unsigned long)dst);
    o2n_logfile_pump();

    uint64_t mem[18] = {10, [12] = 0x112233445566f0fe};
    BlobRun run = {.entry = dst, .mem = mem, .cas_entry = dst + cas_start * 4,
                   .tick_entry = tick_entry};
    Thread th;
    rc = threadCreate(&th, blob_thread, &run, NULL, 0x4000, 0x2C, -2);
    if (R_FAILED(rc)) {
        snprintf(err, errsz, "create test thread: 0x%x", rc);
        goto out;
    }
    uint64_t t0 = armGetSystemTick();
    rc = threadStart(&th);
    if (R_FAILED(rc)) {
        threadClose(&th);
        snprintf(err, errsz, "start test thread: 0x%x", rc);
        goto out;
    }
    rc = svcWaitSynchronizationSingle(th.handle, 5000000000ULL);
    uint64_t t1 = armGetSystemTick();
    if (R_FAILED(rc)) {
        /* Still running inside the mapping: leave it and the heap alone. */
        snprintf(err, errsz, "the rewritten code did not return within 5 s");
        mapped = heap = false;
        goto out;
    }
    threadClose(&th);
    if (__atomic_load_n(&g_o2n_stop.reason, __ATOMIC_ACQUIRE) == O2N_STOP_CRASH) {
        snprintf(err, errsz, "the rewritten code crashed (crash report above)");
        goto out;
    }

    u64 cores = 0;
    svcGetInfo(&cores, InfoType_CoreMask, CUR_PROCESS_HANDLE, 0);
    uint64_t lo = t0 / 384 * 625, hi = t1 / 384 * 625 + 625;
    struct {
        const char *what;
        bool ok;
    } checks[] = {
        {"ldaddal old value", mem[1] == 10},
        {"CAS size/order/alias matrix", run.cas_ok},
        {"counter full-range boundary matrix", run.tick_ok},
        {"casal old value", mem[2] == 15},
        {"memory after casal", mem[0] == 42},
        {"ldapr value", mem[3] == 42},
        {"scaled counter", mem[4] >= lo && mem[4] <= hi},
        {"gate answer (GetInfo 33)", mem[5] == 0 && mem[6] == 0x1000},
        {"kernel call (GetInfo CoreMask)", mem[7] == 0 && mem[8] == (cores & 7)},
        {"pacga modifier and destination", mem[9] == mem[10] && (uint32_t)mem[9] == 0},
        {"pacga NZCV", mem[11] == 0x60000000},
        {"swpalb old byte", mem[13] == 0xfe},
        {"ldclrh source alias", mem[14] == 0xf005},
        {"staddl and ldeor address alias", mem[12] == 0x112233445566e007 && mem[15] == mem[12]},
        {"swp and ldadd with SP base", mem[16] == 0 && mem[17] == 3},
    };
    int bad = 0;
    for (size_t k = 0; k < O2N_ARRAY_SIZE(checks); k++) {
        if (!checks[k].ok) {
            O2N_ERR("selftest: %s FAILED", checks[k].what);
            if (!bad) {
                snprintf(err, errsz, "%s failed", checks[k].what);
            }
            bad++;
        }
    }
    O2N_INFO("selftest: mem %lx %lx %lx %lx tick %lx [%lx..%lx] info %lx/%lx %lx/%lx",
             (unsigned long)mem[0], (unsigned long)mem[1], (unsigned long)mem[2],
             (unsigned long)mem[3], (unsigned long)mem[4], (unsigned long)lo, (unsigned long)hi,
             (unsigned long)mem[5], (unsigned long)mem[6], (unsigned long)mem[7],
             (unsigned long)mem[8]);
    if (!bad) {
        ret = 0;
        O2N_INFO("selftest: all checks passed");
    }

out:
    if (mapped) {
        rc = svcUnmapProcessCodeMemory(self, dst, src, 2 * PAGE);
        if (R_FAILED(rc)) {
            O2N_ERR("selftest: unmap: 0x%x", rc);
            ret = -1;
            heap = false; /* the source is still aliased; leave the heap as is */
        }
    }
    if (heap) {
        o2n_heap_set_extra(0, NULL);
    }
    o2n_gate_reset();
    if (ret != 0) {
        O2N_ERR("selftest: %s", err);
    }
    o2n_logfile_pump();
    return ret;
}
