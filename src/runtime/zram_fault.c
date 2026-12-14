/* Called under g_o2n_phys_owner. Never wait for a pause lock while holding
   the kernel's single user exception slot. MapPhysicalMemory publishes RW
   immediately, so peers must stay stopped through the entire copy. */
#include <switch.h>
#include "o2n/gate.h"
#include "o2n/reclaim.h"
#include "o2n/zram.h"

_Alignas(16) uint8_t g_o2n_fault_stack[16384];

uint16_t o2n_zram_seconds(void)
{
    return armGetSystemTick() / 19200000ull;
}

static uint32_t restore(uint64_t a, bool fault)
{
    if (!fault) {
        u64 used, total;
        if (svcGetInfo(&used, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0) ||
            svcGetInfo(&total, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0) ||
            used >= total || !o2n_gb_phys_fits(total - used, O2N_GB_CHUNK)) {
            __atomic_store_n(&g_o2n_commit.oom_want, 1, __ATOMIC_RELEASE);
            return O2N_COMMIT_RC_LIMIT;
        }
    }
    if (!o2n_pause_try()) {
        return O2N_COMMIT_RC_LIMIT;
    }
    uint32_t handles[O2N_GATE_MAX_THREADS], again[O2N_GATE_MAX_THREADS];
    uint32_t stopped[O2N_GATE_MAX_THREADS], n = 0;
    uint32_t count = o2n_gate_threads(handles, O2N_GATE_MAX_THREADS);
    u64 self, tid;
    bool ok = !svcGetThreadId(&self, CUR_THREAD_HANDLE);
    for (uint32_t i = 0; ok && i < count; i++) {
        Handle h = handles[i];
        if (!svcGetThreadId(&tid, h) && tid == self) {
            continue;
        }
        Result rc = svcSetThreadActivity(h, ThreadActivity_Paused);
        if (!rc) {
            stopped[n++] = h;
        } else if (rc != KERNELRESULT(InvalidHandle)) {
            s32 idx;
            ok = !svcWaitSynchronization(&idx, &h, 1, 0);
        }
    }
    ok = ok && o2n_gate_threads_complete() &&
         count == o2n_gate_threads(again, O2N_GATE_MAX_THREADS);
    for (uint32_t i = 0; ok && i < count; i++) {
        ok = handles[i] == again[i];
    }
    uint32_t rc = ok ? o2n_zram_restore(&g_o2n_zram, a, o2n_zram_seconds(), fault)
                     : O2N_COMMIT_RC_LIMIT;
    while (n) {
        svcSetThreadActivity(stopped[--n], ThreadActivity_Runnable);
    }
    o2n_pause_unlock();
    return rc;
}

/* The assembly caller clears the out bit and updates fault accounting. */
uint32_t o2n_zram_fault(uint64_t a)
{
    if (o2n_zram_out(&g_o2n_zram, a)) {
        return restore(a, true);
    }
    uint32_t rc = svcMapPhysicalMemory((void *)(uintptr_t)a, O2N_GB_CHUNK);
    if (!rc) {
        o2n_gb_event(a, O2N_GB_CHUNK, O2N_GB_REMAP);
    }
    return rc;
}

uint32_t o2n_zram_materialize(uint64_t addr, uint64_t size)
{
    return o2n_zram_back(&g_o2n_zram, &g_o2n_gb, addr, size, restore);
}
