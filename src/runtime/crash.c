/*
 * CPU exception handler. The kernel enters it at our NSO's entry point (the
 * process entry point) for any thread that faults, so it also catches game
 * threads. It runs on libnx's single exception stack and must not use libnx
 * thread state: built with -mgeneral-regs-only, logs through the lock-free
 * ring only, then ends the faulting thread so the stack is free again.
 */

#include <switch/types.h>
#include <switch/arm/thread_context.h>
#include <switch/kernel/svc.h>
#include <switch/result.h>

#include "o2n/commit.h"
#include "o2n/gate.h"
#include "o2n/giveback.h"
#include "o2n/log.h"
#include "o2n/util.h"
#include "o2n/zram.h"
#include "o2n/reclaim.h"

alignas(16) u8 __nx_exception_stack[0x8000];
u64 __nx_exception_stack_size = sizeof(__nx_exception_stack);

uint64_t g_o2n_launcher_tid;
static uint32_t g_crash_count;

bool o2n_gate_readable(uint64_t addr, uint64_t size);

/* Called when the launcher's own main thread faults: write what we have. */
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
    if (!o2n_pause_try()) {
        return;
    }
    uint64_t none = 0;
    if (!__atomic_compare_exchange_n(&g_o2n_phys_owner, &none, UINT64_MAX, false,
                                     __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
        o2n_pause_unlock();
        return;
    }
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
    __atomic_store_n(&g_o2n_phys_owner, 0, __ATOMIC_RELEASE);
    o2n_pause_unlock();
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
    /* A fault in the lazy heap that the exception entry passed on. */
    bool out_of_memory = false;
    if (ec == 0x24 && (ctx->esr & 0x3c) == 0x04 && o2n_commit_inside(&g_o2n_commit, ctx->far.x)) {
        if (g_o2n_commit.fail_count) {
            out_of_memory = true;
            O2N_ERR("lazy memory: no memory for the chunk at 0x%lx (map result 0x%x) with %lu "
                    "MiB mapped: the game ran out of memory here",
                    (unsigned long)g_o2n_commit.fail_addr, g_o2n_commit.fail_rc,
                    (unsigned long)(o2n_commit_bytes(&g_o2n_commit) >> 20));
        } else if (g_o2n_commit.gave_up) {
            O2N_ERR("lazy memory: the chunk is marked mapped but the access kept faulting");
        }
    }
    if (ec == 0x24 && (ctx->esr & 0x3c) == 0x04 && g_o2n_gb.fail_rc &&
        (ctx->far.x & ~(O2N_GB_CHUNK - 1)) == g_o2n_gb.fail_addr) {
        out_of_memory |= o2n_commit_rc_waits(g_o2n_gb.fail_rc);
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
    }

    if (tid == g_o2n_launcher_tid) {
        o2n_on_launcher_crash();
        svcBreak(BreakReason_Panic, 0, 0);
    }
    o2n_gate_stop(out_of_memory ? O2N_STOP_MEMORY : O2N_STOP_CRASH, ctx->error_desc, ctx->pc.x,
                  ctx->far.x, ctx->pc.x);
    svcExitThread();
}
