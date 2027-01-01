/*
 * CPU exception handler. The kernel enters it at the runtime NSO's entry (the
 * process entry point) for any thread that faults, so it also catches game
 * threads. It runs on libnx's single exception stack and must not use libnx
 * thread state: built with -mgeneral-regs-only, logs through the lock-free
 * ring only, then ends the faulting thread so the stack is free again.
 */

#include <switch/types.h>
#include <switch/arm/counter.h>
#include <switch/arm/thread_context.h>
#include <switch/kernel/svc.h>
#include <switch/result.h>

#include "o2n/commit.h"
#include "o2n/gate.h"
#include "o2n/giveback.h"
#include "o2n/mem_wait.h"
#include "o2n/log.h"
#include "o2n/util.h"
#include "o2n/zram.h"
#include "o2n/reclaim.h"

alignas(16) u8 __nx_exception_stack[0x8000];
u64 __nx_exception_stack_size = sizeof(__nx_exception_stack);

uint64_t g_o2n_launcher_tid;
static uint32_t g_crash_count;
/* Set by the exception entry (commit_asm.s): the TLS pointer of the thread
   whose crash is reported, and how many other threads faulted meanwhile and
   were parked there. */
uint64_t g_o2n_crash_owner;
uint64_t g_o2n_crash_parked;
uint32_t g_o2n_crash_map_rc; /* terminal result captured for the reporting thread */

bool o2n_gate_readable(uint64_t addr, uint64_t size);

/* Called when the launcher's own main thread faults: writes what is known. */
__attribute__((weak)) void o2n_on_launcher_crash(void)
{
}

static const char *ec_name(uint32_t ec)
{
    switch (ec) {
    case 0x00:
        return "undefined instruction";
    case 0x0E:
        return "illegal execution state";
    case 0x15:
        return "svc";
    case 0x18:
        return "system register trap";
    case 0x20:
    case 0x21:
        return "instruction abort";
    case 0x22:
        return "pc alignment";
    case 0x24:
    case 0x25:
        return "data abort";
    case 0x26:
        return "sp alignment";
    case 0x2F:
        return "serror";
    case 0x3C:
        return "brk";
    default:
        return "other";
    }
}

/* Snapshot the fault target before optional reports. Kernel metadata only:
   don't take the pause lock or touch the faulting address. */
static void fault_memory(const ThreadExceptionDump *ctx)
{
    const uint64_t far = ctx->far.x;
    const bool write = (ctx->esr & 0x40) != 0;
    MemoryInfo mem;
    u32 page;
    const Result rc = svcQueryMemory(&mem, &page, far);
    if (R_SUCCEEDED(rc)) {
        O2N_ERR("fault memory: %s 0x%lx in 0x%lx+0x%lx type 0x%x perm 0x%x attr 0x%x page 0x%x",
                write ? "write" : "read", (unsigned long)far, (unsigned long)mem.addr,
                (unsigned long)mem.size, mem.type, mem.perm, mem.attr, page);
    } else {
        O2N_ERR("fault memory: %s 0x%lx query failed (0x%x)", write ? "write" : "read",
                (unsigned long)far, rc);
    }
    u64 used = 0, total = 0;
    if (R_SUCCEEDED(svcGetInfo(&used, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0)) &&
        R_SUCCEEDED(svcGetInfo(&total, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0))) {
        O2N_ERR("fault memory: %lu KiB physical memory free",
                (unsigned long)((total > used ? total - used : 0) >> 10));
    }
}

/* First crash only. Never materialize an absent chunk, wait on an owner,
   follow untrusted pointers recursively or read across a region boundary. */
static void record_dump(unsigned reg, uint64_t addr)
{
    O2nGiveback *g = &g_o2n_gb;
    if (!g->bits || (addr & 7) || g->size < 64 || addr - g->base > g->size - 64 ||
        (g_o2n_zram.arena && addr + 64 > g_o2n_zram.arena)) {
        return;
    }
    uint8_t events[8] = {0};
    unsigned count = o2n_gb_history(addr, events, 8);
    O2N_ERR("  x%u candidate %lx out %u reused %u recent %u newest first %u %u %u %u %u %u %u %u",
            reg, (unsigned long)addr, o2n_gb_is_out(g, addr),
            o2n_gb_kept_reused(&g_o2n_gb_keep, g, addr, 1), count, events[0], events[1],
            events[2], events[3], events[4], events[5], events[6], events[7]);
    if (!o2n_gb_try_reclaim(&g_o2n_phys_owner)) {
        return;
    }
    if (!o2n_pause_try()) {
        o2n_phys_released();
        return;
    }
    O2nZramCheck check;
    bool audited = g_o2n_zram.audit != NULL;
    bool found = o2n_zram_last_check(&g_o2n_zram, addr, &check);
    bool pinned = o2n_zram_pinned(&g_o2n_zram, addr);
    bool compressed = o2n_zram_out(&g_o2n_zram, addr);
    unsigned long words[10];
    unsigned n = 0;
    if (!compressed && !__atomic_exchange_n(&g_o2n_gb_gpu_unmap, 1, __ATOMIC_ACQUIRE)) {
        MemoryInfo mi;
        u32 pi;
        if (!svcQueryMemory(&mi, &pi, addr) && mi.type == 5 && !mi.attr && (mi.perm & Perm_R) &&
            mi.addr <= addr && mi.size >= 64 && addr - mi.addr <= mi.size - 64) {
            n = addr - mi.addr >= 16 ? 10 : 8;
            const volatile u64 *p = (const volatile u64 *)(uintptr_t)(addr - (n - 8) * 8);
            for (unsigned i = 0; i < n; i++) {
                words[i] = p[i];
            }
        }
        __atomic_store_n(&g_o2n_gb_gpu_unmap, 0, __ATOMIC_RELEASE);
    }
    o2n_pause_unlock();
    o2n_phys_released();
    if (found) {
        O2N_ERR("  zram audit: block=%lx seq=%u/%u stage=%s rc=%x full=%u fault=%u card=%u "
                "before=%lx decoded=%lx copy=%lx resume=%lx",
                (unsigned long)check.addr, check.save_id, check.restore_id, o2n_zram_stage(check.stage),
                check.rc, (unsigned)check.full, (unsigned)check.fault, (unsigned)check.card,
                (unsigned long)check.before, (unsigned long)check.decoded, (unsigned long)check.copied,
                (unsigned long)check.resume);
    } else if (audited) {
        O2N_ERR("  zram audit: block=%lx no retained check", (unsigned long)(addr & ~(O2N_GB_CHUNK - 1)));
    }
    O2N_ERR("  zram %u pinned %u words %u", compressed, pinned, n);
    if (n == 10) {
        O2N_ERR("  preceding %016lx %016lx", words[0], words[1]);
    }
    if (n) {
        for (unsigned i = n - 8; i < n; i += 4) {
            O2N_ERR("  record %016lx %016lx %016lx %016lx",
                    words[i], words[i + 1], words[i + 2], words[i + 3]);
        }
    }
}

/* The loads that led to the fault, made again. The window is the run of
   plain loads, adds and moves right before pc (it ends at anything else; a
   branch into its middle is what it cannot see). A register the window does
   not write still holds what the code used, so each load can be repeated
   from the start. A register that then comes out different from the one the
   game had means the memory changed in between: another thread wrote it, or
   the game read a page of a returning chunk before it was filled
   (o2n/zram.h). */
static void replay_loads(const ThreadExceptionDump *ctx)
{
    enum { MAX = 16 };
    uint64_t pc = ctx->pc.x & ~3ULL, reg[32];
    uint32_t op[MAX], known = ~0u, written = 0;
    int n = 0;
    if (!o2n_gate_readable(pc, 4)) {
        return;
    }
    for (; n < MAX && o2n_gate_readable(pc - 4 * (n + 1), 4); n++) {
        uint32_t w = *(const uint32_t *)(uintptr_t)(pc - 4 * (n + 1));
        bool load = (w & 0xbfc00000) == 0xb9400000; /* ldr w/x, [xn, #imm] */
        bool fp = (w & 0xbfc00000) == 0xbd400000;   /* ldr s/d, [xn, #imm] */
        bool add = (w & 0xff800000) == 0x91000000;  /* add xd, xn, #imm */
        bool mov = (w & 0xffe0ffe0) == 0xaa0003e0;  /* mov xd, xm */
        if (!(load || fp || mov || (add && (w & 31) != 31))) {
            break;
        }
        op[n] = w;
        written |= fp ? 0 : 1u << (w & 31);
    }
    for (int r = 0; r < 29; r++) {
        reg[r] = ctx->cpu_gprs[r].x;
    }
    reg[29] = ctx->fp.x;
    reg[30] = ctx->lr.x;
    reg[31] = ctx->sp.x; /* as a base; never a destination here */
    known &= ~(written & 0x7fffffff);
    for (int i = n - 1; i >= 0; i--) {
        uint32_t w = op[i], rd = w & 31, rn = (w >> 5) & 31;
        uint64_t at = pc - 4 * (uint64_t)(i + 1), v = 0;
        bool ok;
        char where[48];
        if ((w & 0xbfc00000) == 0xbd400000) {
            continue;
        }
        if ((w & 0xffe0ffe0) == 0xaa0003e0) {
            rn = (w >> 16) & 31;
            ok = rn != 31 && (known >> rn & 1);
            v = reg[rn];
        } else if ((w & 0xff800000) == 0x91000000) {
            ok = known >> rn & 1;
            v = reg[rn] + ((uint64_t)(w >> 10 & 0xfff) << (w >> 22 & 1 ? 12 : 0));
        } else {
            uint32_t size = w >> 30 & 1 ? 8 : 4;
            uint64_t a = reg[rn] + (uint64_t)(w >> 10 & 0xfff) * size;
            o2n_gate_describe(at, where, sizeof(where));
            ok = (known >> rn & 1) && o2n_gate_readable(a, size);
            if (ok) {
                v = size == 8 ? *(const uint64_t *)(uintptr_t)a : *(const uint32_t *)(uintptr_t)a;
                O2N_ERR("  read again, %s: x%u = [0x%lx] = 0x%lx now", where, rd, (unsigned long)a,
                        (unsigned long)v);
            } else if (known >> rn & 1) {
                O2N_ERR("  read again, %s: x%u = [0x%lx]: not mapped now", where, rd,
                        (unsigned long)a);
            }
        }
        if (rd != 31) {
            reg[rd] = v;
            known = ok ? known | 1u << rd : known & ~(1u << rd);
        }
    }
    /* The verdict is about the register the faulting instruction used as
       its base (a load or store: bits 27 and 25 are 1 and 0). The same
       value now rules out a passing value only: a write lost before the
       read would look the same. */
    uint32_t at_pc = *(const uint32_t *)(uintptr_t)pc, base = at_pc >> 5 & 31;
    bool mem = (at_pc & 0x0a000000) == 0x08000000 && base != 31;
    for (uint32_t r = 0; r < 31; r++) {
        uint64_t had = r < 29 ? ctx->cpu_gprs[r].x : r == 29 ? ctx->fp.x : ctx->lr.x;
        const char *what = mem && r == base ? " (the fault's base)" : "";
        if (!(written >> r & 1)) {
            continue;
        }
        if (!(known >> r & 1)) {
            if (mem && r == base) {
                O2N_ERR("  read again: x%u%s could not be read again", r, what);
            }
        } else if (had != reg[r]) {
            O2N_ERR("  read again: x%u%s was 0x%lx at the crash and comes out 0x%lx now: the "
                    "memory CHANGED in between",
                    r, what, (unsigned long)had, (unsigned long)reg[r]);
        } else if (mem && r == base) {
            O2N_ERR("  read again: x%u%s comes out 0x%lx again: no passing value (a write lost "
                    "before the read would look the same)",
                    r, what, (unsigned long)had);
        }
    }
}

void __libnx_exception_handler(ThreadExceptionDump *ctx)
{
    uint32_t n = __atomic_fetch_add(&g_crash_count, 1, __ATOMIC_ACQ_REL);
    u64 tid = 0;
    svcGetThreadId(&tid, CUR_THREAD_HANDLE);

    char pc[48], lr[48];
    o2n_gate_describe(ctx->pc.x, pc, sizeof(pc));
    o2n_gate_describe(ctx->lr.x, lr, sizeof(lr));
    uint32_t ec = ctx->esr >> 26;
    O2N_ERR("crash #%u on thread %lu: %s (desc 0x%x, esr 0x%x) at %s, lr %s, far 0x%lx", n,
            (unsigned long)tid, ec_name(ec), ctx->error_desc, ctx->esr, pc, lr,
            (unsigned long)ctx->far.x);
    if (!n && (ec == 0x24 || ec == 0x25) && !(ctx->esr & 0x400)) { /* valid FAR */
        fault_memory(ctx);
    }
    /* The first failed map can belong to a different access, even in the
       same chunk. Classify this fault using the exception entry's result. */
    uint32_t map_rc = g_o2n_crash_map_rc;
    bool out_of_memory = ec == 0x24 && o2n_commit_rc_waits(map_rc);
    if (ec == 0x24 && g_o2n_commit.restore_gave_up &&
        ctx->far.x == g_o2n_commit.restore_fail_far) {
        O2N_ERR("memory restore: exhausted retries for reclaimed memory at 0x%lx "
                "while waiting for remap or SD swap", (unsigned long)ctx->far.x);
    } else if (ec == 0x24 && (ctx->esr & 0x3c) == 0x04 && o2n_commit_inside(&g_o2n_commit, ctx->far.x)) {
        if (map_rc && map_rc != UINT32_MAX) {
            O2N_ERR("lazy memory: backing fault at 0x%lx failed (map result 0x%x) with %lu MiB mapped",
                    (unsigned long)ctx->far.x, map_rc,
                    (unsigned long)(o2n_commit_bytes(&g_o2n_commit) >> 20));
        } else if (g_o2n_commit.gave_up) {
            O2N_ERR("lazy memory: the chunk is marked mapped but the access kept faulting");
        }
    }
    if (ec == 0x24 && (ctx->esr & 0x3c) == 0x04 && g_o2n_gb.fail_rc &&
        (ctx->far.x & ~(O2N_GB_CHUNK - 1)) == g_o2n_gb.fail_addr) {
        O2N_ERR("game memory: fault backing physical chunk 0x%lx failed with 0x%x",
                (unsigned long)g_o2n_gb.fail_addr, g_o2n_gb.fail_rc);
    }
    if (__atomic_load_n(&g_o2n_gate_phys.maps, __ATOMIC_RELAXED)) {
        O2N_ERR("game memory: %lu MiB logically mapped (%lu MiB without backing, peak %lu MiB), "
                "%lu failed map(s)%s",
                (unsigned long)(__atomic_load_n(&g_o2n_gate_phys.mapped, __ATOMIC_RELAXED) >> 20),
                (unsigned long)(__atomic_load_n(&g_o2n_gb.out, __ATOMIC_RELAXED) >> 20),
                (unsigned long)(__atomic_load_n(&g_o2n_gate_phys.peak, __ATOMIC_RELAXED) >> 20),
                (unsigned long)__atomic_load_n(&g_o2n_gate_phys.failed, __ATOMIC_RELAXED),
                __atomic_load_n(&g_o2n_gate_phys.pending, __ATOMIC_RELAXED)
                    ? ", the last one too: no map has succeeded since"
                    : "");
    }

    if (n == 0) {
        if (ec == 0x24 && ctx->error_desc == 0x101 && ctx->far.x < 0x1000) {
            uint64_t base = ctx->cpu_gprs[25].x, offset = ctx->cpu_gprs[26].x;
            O2N_ERR("  history 1 defer 2 give 3 drop 4 zero 5 compress 6 restore 7 remap");
            if (offset && offset <= UINT64_MAX - base) {
                record_dump(25, base + offset);
            }
            record_dump(25, base);
            record_dump(24, ctx->cpu_gprs[24].x);
            record_dump(19, ctx->cpu_gprs[19].x);
        }
        for (int r = 0; r < 28; r += 4) {
            O2N_ERR("  x%-2d %016lx %016lx %016lx %016lx", r, (unsigned long)ctx->cpu_gprs[r].x,
                    (unsigned long)ctx->cpu_gprs[r + 1].x, (unsigned long)ctx->cpu_gprs[r + 2].x,
                    (unsigned long)ctx->cpu_gprs[r + 3].x);
        }
        O2N_ERR("  x28 %016lx fp %016lx lr %016lx sp %016lx pstate %x",
                (unsigned long)ctx->cpu_gprs[28].x, (unsigned long)ctx->fp.x,
                (unsigned long)ctx->lr.x, (unsigned long)ctx->sp.x, ctx->pstate);
        /* What each register points at: 6 words, as module offsets where
           they point into a module (a job, its target, a vtable). */
        for (int r = 0; r < 31; r++) {
            uint64_t v = r < 29 ? ctx->cpu_gprs[r].x : (r == 29 ? ctx->fp.x : ctx->sp.x);
            if (v < 0x10000 || (v & 7) || !o2n_gate_readable(v, 48)) {
                continue;
            }
            const uint64_t *w = (const uint64_t *)(uintptr_t)v;
            char d[6][40];
            for (int i = 0; i < 6; i++) {
                o2n_gate_describe(w[i], d[i], sizeof(d[i]));
            }
            char name[8];
            if (r < 29) {
                o2n_snprintf(name, sizeof(name), "x%d", r);
            } else {
                o2n_strlcpy(name, r == 29 ? "fp" : "sp", sizeof(name));
            }
            O2N_ERR("  [%s] %s %s %s %s %s %s", name, d[0], d[1], d[2], d[3], d[4], d[5]);
        }
        /* At a virtual call x0 is the object and its first word its vtable:
           the vtable's first 16 entries, as module offsets, name the class
           and the functions a call through it could reach (a crash at a
           garbage pc after `blr` from a vtable slot). */
        uint64_t vt = 0;
        if (!(ctx->cpu_gprs[0].x & 7) && o2n_gate_readable(ctx->cpu_gprs[0].x, 8)) {
            vt = *(const uint64_t *)(uintptr_t)ctx->cpu_gprs[0].x;
        }
        if (vt && !(vt & 7) && o2n_gate_readable(vt, 128)) {
            const uint64_t *s = (const uint64_t *)(uintptr_t)vt;
            for (int k = 0; k < 16; k += 4) {
                char w0[48], w1[48], w2[48], w3[48];
                o2n_gate_describe(s[k], w0, sizeof(w0));
                o2n_gate_describe(s[k + 1], w1, sizeof(w1));
                o2n_gate_describe(s[k + 2], w2, sizeof(w2));
                o2n_gate_describe(s[k + 3], w3, sizeof(w3));
                O2N_ERR("  [[x0]+0x%02x] %s %s %s %s", k * 8, w0, w1, w2, w3);
            }
        }
        uint64_t p = ctx->pc.x & ~3ULL;
        if (o2n_gate_readable(p - 8, 20)) {
            const uint32_t *w = (const uint32_t *)(uintptr_t)(p - 8);
            O2N_ERR("  code at pc-8: %08x %08x [%08x] %08x %08x", w[0], w[1], w[2], w[3], w[4]);
        }
        /* Frame-pointer backtrace. */
        uint64_t fp = ctx->fp.x;
        for (int depth = 0; depth < 24 && fp && !(fp & 0xF); depth++) {
            if (!o2n_gate_readable(fp, 16)) {
                break;
            }
            const uint64_t *frame = (const uint64_t *)(uintptr_t)fp;
            char where[48];
            o2n_gate_describe(frame[1], where, sizeof(where));
            O2N_ERR("  #%-2d %s", depth, where);
            if (frame[0] <= fp) {
                break;
            }
            fp = frame[0];
        }
        /* What the registers point at in the lazy heap, 16 words each: a
           crash on a value read from an object shows the object as it is
           now. A chunk that is compressed is not mapped and is left out. */
        for (int r = 0; r < 29; r++) {
            uint64_t a = ctx->cpu_gprs[r].x;
            if ((a & 7) || !o2n_commit_inside(&g_o2n_commit, a) || !o2n_gate_readable(a, 128)) {
                continue;
            }
            const uint64_t *w = (const uint64_t *)(uintptr_t)a;
            for (int k = 0; k < 16; k += 4) {
                O2N_ERR("  [x%d+0x%02x] %016lx %016lx %016lx %016lx", r, k * 8,
                        (unsigned long)w[k], (unsigned long)w[k + 1], (unsigned long)w[k + 2],
                        (unsigned long)w[k + 3]);
            }
        }
        replay_loads(ctx);
    }

    uint64_t parked = __atomic_load_n(&g_o2n_crash_parked, __ATOMIC_RELAXED);
    if (parked) {
        O2N_ERR("crash: %lu other thread fault(s) while this one was reported, held until the "
                "game stops", (unsigned long)parked);
    }

    if (tid == g_o2n_launcher_tid) {
        o2n_on_launcher_crash();
        svcBreak(BreakReason_Panic, 0, 0);
    }
    o2n_gate_stop(out_of_memory ? O2N_STOP_MEMORY : O2N_STOP_CRASH, ctx->error_desc, ctx->pc.x,
                  ctx->far.x, ctx->pc.x);
    svcExitThread();
}
