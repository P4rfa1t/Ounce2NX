#include "freeze_capture.h"
/*
 * SVC gate dispatcher. Runs on game threads: see the rules in gate.h.
 * Built with -mgeneral-regs-only.
 */

#include "o2n/gate.h"
#include "o2n/gamelog.h"
#ifndef O2N_THREAD_TEST
#include "o2n/zram.h"
#include "o2n/oom.h"
#include "o2n/alias_view.h"

#include <switch/types.h>
#include <switch/kernel/svc.h>
#include <switch/arm/counter.h>
#include <switch/arm/tls.h>
#include <switch/result.h>

#include "gate_affinity.h"
#include "o2n/config.h"
#include "o2n/corenum.h"
#include "o2n/ipc.h"
#include "o2n/video_mem.h"
#include "o2n/gfx.h"
#include "o2n/log.h"
#include "o2n/patch_file.h"
#include "o2n/commit.h"
#include "o2n/commit_boot.h"
#include "o2n/reclaim.h"
#include "o2n/blockkeep.h"
#include "o2n/giveback.h"
#include "o2n/spin.h"
#include "o2n/farcore.h"
#include "o2n/lockspin.h"
#include "o2n/sched.h"
#include "o2n/util.h"
#include "o2n/yield.h"

#define RC_NOT_IMPLEMENTED 0x4201u /* kernel NotImplemented */
#define RC_INVALID_SIZE 0xCA01u    /* kernel InvalidSize */
#define RC_OUT_OF_RESOURCE 0xCE01u /* kernel OutOfResource */
#define RC_OUT_OF_MEMORY 0xD001u   /* kernel OutOfMemory */
#define RC_INVALID_CURRENT_MEMORY 0xD401u /* kernel InvalidCurrentMemory: range in use */
#define RC_INVALID_MEMORY_REGION 0xDC01u  /* kernel InvalidMemoryRegion */

/* Physical memory kept back from the game's view (GetInfo UsedMemorySize).
 * The game sizes its heap as "free minus 1 MiB"; the launcher needs room for
 * the heap-start correction below and its own allocations. */
#define HEAP_HEADROOM (8ULL << 20)
/* What a game yield (svcSleepThread 0, -1, -2) becomes; see case 0x0B. */
#define YIELD_SLEEP_NS O2N_GATE_YIELD_SLEEP_NS
static bool g_yield_told;
O2nGateSleeps g_o2n_gate_sleeps;
uint32_t g_o2n_yield_mode;
bool g_o2n_yield_spinning;
static O2nYielder g_yielders[O2N_YIELD_PLACES];

#define STATE_CODE 0x03
#define STATE_CODE_DATA 0x04
#define STATE_ALIAS_CODE 0x08
#define STATE_ALIAS_CODE_DATA 0x09
#define STATE_INACCESSIBLE 0x10

O2nGateConfig g_o2n_gate;
/* Every SVC reads the first; threads count in the second. */
O2nStopInfo g_o2n_stop __attribute__((aligned(64)));
O2nGateStats g_o2n_gate_stats __attribute__((aligned(64)));
uint32_t g_o2n_lock_spin_mode;
bool g_o2n_lock_spin_on;
uint64_t g_o2n_frame_tls;
uint64_t g_o2n_feed_tls;
O2nFrameWaits g_o2n_feed_waits;
O2nFrameWaits g_o2n_frame_waits;
uint64_t g_o2n_hid_shmem;

static int g_stop_claimed;
static uint32_t g_svc_logged[0x100];
static uint32_t g_unimpl_logged[0x80];
static uint32_t g_untold_logged; /* refused map picks answered as in use, logged */

static const char *const k_svc_names[0x37] = {
    [0x01] = "SetHeapSize",
    [0x02] = "SetMemoryPermission",
    [0x03] = "SetMemoryAttribute",
    [0x04] = "MapMemory",
    [0x05] = "UnmapMemory",
    [0x06] = "QueryMemory",
    [0x07] = "ExitProcess",
    [0x08] = "CreateThread",
    [0x09] = "StartThread",
    [0x0A] = "ExitThread",
    [0x0B] = "SleepThread",
    [0x0C] = "GetThreadPriority",
    [0x0D] = "SetThreadPriority",
    [0x0E] = "GetThreadCoreMask",
    [0x0F] = "SetThreadCoreMask",
    [0x10] = "GetCurrentProcessorNumber",
    [0x11] = "SignalEvent",
    [0x12] = "ClearEvent",
    [0x13] = "MapSharedMemory",
    [0x14] = "UnmapSharedMemory",
    [0x15] = "CreateTransferMemory",
    [0x16] = "CloseHandle",
    [0x17] = "ResetSignal",
    [0x18] = "WaitSynchronization",
    [0x19] = "CancelSynchronization",
    [0x1A] = "ArbitrateLock",
    [0x1B] = "ArbitrateUnlock",
    [0x1C] = "WaitProcessWideKeyAtomic",
    [0x1D] = "SignalProcessWideKey",
    [0x1E] = "GetSystemTick",
    [0x1F] = "ConnectToNamedPort",
    [0x20] = "SendSyncRequestLight",
    [0x21] = "SendSyncRequest",
    [0x22] = "SendSyncRequestWithUserBuffer",
    [0x23] = "SendAsyncRequestWithUserBuffer",
    [0x24] = "GetProcessId",
    [0x25] = "GetThreadId",
    [0x26] = "Break",
    [0x27] = "OutputDebugString",
    [0x28] = "ReturnFromException",
    [0x29] = "GetInfo",
    [0x2A] = "FlushEntireDataCache",
    [0x2B] = "FlushDataCache",
    [0x2C] = "MapPhysicalMemory",
    [0x2D] = "UnmapPhysicalMemory",
    [0x2E] = "GetDebugFutureThreadInfo",
    [0x2F] = "GetLastThreadInfo",
    [0x30] = "GetResourceLimitLimitValue",
    [0x31] = "GetResourceLimitCurrentValue",
    [0x32] = "SetThreadActivity",
    [0x33] = "GetThreadContext3",
    [0x34] = "WaitForAddress",
    [0x35] = "SignalToAddress",
    [0x36] = "SynchronizePreemptionState",
};

static const char *svc_name(uint32_t n)
{
    if (n < O2N_ARRAY_SIZE(k_svc_names) && k_svc_names[n]) {
        return k_svc_names[n];
    }
    return "?";
}

const char *o2n_gate_svc_name(uint32_t n)
{
    return svc_name(n);
}

static void flush_event(volatile uint32_t *p)
{
    __asm__ volatile("dc civac, %0\n\tdsb ish" : : "r"(p) : "memory");
}

static inline uint64_t tls_base(void);
#endif

uint64_t o2n_gate_svc_calls_total(void)
{
    return o2n_gate_svc_counts(NULL, 0, NULL);
}

uint64_t o2n_gate_svc_by_num_total(uint32_t n)
{
    if (n >= O2N_GATE_SVC_COUNT) {
        return 0;
    }
    uint8_t num = (uint8_t)n;
    uint64_t count;
    o2n_gate_svc_counts(&num, 1, &count);
    return count;
}

/* A presenter can change between the read and the sleep. Never wait for
   another presenter or poll its word. */
static struct {
    bool busy;
    volatile uint32_t *p;
    uint32_t value;
    bool flush;
    uint64_t owner, at;
} g_event_read;

void o2n_gate_event_read(volatile uint32_t *p, uint32_t value, bool flush)
{
    uint64_t owner = tls_base();
    if (owner != __atomic_load_n(&g_o2n_frame_tls, __ATOMIC_RELAXED) ||
        __atomic_exchange_n(&g_event_read.busy, true, __ATOMIC_ACQUIRE)) {
        return;
    }
    g_event_read.owner = owner;
    g_event_read.p = p;
    g_event_read.value = value;
    g_event_read.flush = flush;
    g_event_read.at = armGetSystemTick();
    __atomic_store_n(&g_event_read.busy, false, __ATOMIC_RELEASE);
}

static bool event_sleep(uint64_t *r)
{
    uint64_t ns = r[0], owner = tls_base();
    if (!g_o2n_gate.gpu_event_wake || ns <= O2N_EVENT_SLEEP_STEP_NS || ns > O2N_EVENT_SLEEP_MAX_NS ||
        owner != __atomic_load_n(&g_o2n_frame_tls, __ATOMIC_RELAXED) ||
        __atomic_exchange_n(&g_event_read.busy, true, __ATOMIC_ACQUIRE)) {
        return false;
    }
    volatile uint32_t *p = g_event_read.owner == owner ? g_event_read.p : NULL;
    uint32_t value = g_event_read.value;
    bool flush = g_event_read.flush;
    uint64_t at = g_event_read.at;
    g_event_read.p = NULL;
    __atomic_store_n(&g_event_read.busy, false, __ATOMIC_RELEASE);
    uint64_t start = armGetSystemTick();
    if (!p || armTicksToNs(start - at) > 200000ull) {
        return false;
    }
    uint64_t elapsed = 0;
    do {
        uint64_t left = ns - elapsed;
        r[0] = left < O2N_EVENT_SLEEP_STEP_NS ? left : O2N_EVENT_SLEEP_STEP_NS;
        o2n_svc_invoke(r, 0x0B);
        if (flush) {
            flush_event(p);
        }
        if (__atomic_load_n(p, __ATOMIC_ACQUIRE) != value) {
            break;
        }
        elapsed = armTicksToNs(armGetSystemTick() - start);
    } while (elapsed < ns);
    return true;
}

/* 0: free slot. A closed handle is cleared; a value the kernel reuses for
   another object fails the stall report's thread calls, which skip it. */
static uint32_t g_threads[O2N_GATE_MAX_THREADS];
static uint8_t g_thread_unstarted[O2N_GATE_MAX_THREADS];
static int32_t g_thread_own_prio[O2N_GATE_MAX_THREADS];
static uint64_t g_thread_id[O2N_GATE_MAX_THREADS];
static O2nCoreNums g_corenum;
static uint32_t g_threads_full; /* a game thread the list could not hold */
/* 1 + the core it folds onto, for a thread the game pins to a core from 3 on
   (o2n/farcore.h); 0: any other. Written under g_far_lock. */
static uint8_t g_far[O2N_GATE_MAX_THREADS];
static void far_lock(void);
static void far_unlock(void);

static void note_thread(uint32_t handle, uint64_t tid, uint32_t core,
                        int32_t prio, bool unstarted)
{
    if (core >= 3 && core < 64) {
        o2n_corenum_set(&g_corenum, tid, (int32_t)core);
    }
    for (uint32_t i = 0; handle && i < O2N_GATE_MAX_THREADS; i++) {
        uint32_t z = 0;
        if (__atomic_compare_exchange_n(&g_threads[i], &z, handle, false, __ATOMIC_ACQ_REL,
                                        __ATOMIC_RELAXED)) {
            __atomic_store_n(&g_thread_own_prio[i], prio, __ATOMIC_RELAXED);
            __atomic_store_n(&g_thread_id[i], tid, __ATOMIC_RELEASE);
            __atomic_store_n(&g_thread_unstarted[i], unstarted, __ATOMIC_SEQ_CST);
            return;
        }
    }
    if (handle) {
        /* A reclaim could not pause it: none runs from here on. */
        __atomic_store_n(&g_threads_full, 1, __ATOMIC_RELEASE);
    }
}

void o2n_gate_note_thread(uint32_t handle)
{
    u64 tid = 0;
    svcGetThreadId(&tid, handle);
    s32 prio = -1;
    if (R_FAILED(svcGetThreadPriority(&prio, handle))) {
        prio = -1;
    }
    note_thread(handle, tid, 0, prio, false);
}

static uint32_t thread_slot(uint32_t handle)
{
    for (uint32_t i = 0; handle && i < O2N_GATE_MAX_THREADS; i++) {
        if (__atomic_load_n(&g_threads[i], __ATOMIC_ACQUIRE) == handle) {
            return i;
        }
    }
    return O2N_GATE_MAX_THREADS;
}

/* The handle is authoritative even when the kernel ID lookup failed. */
static bool live_tracked_thread(uint32_t handle)
{
    s32 index;
    return thread_slot(handle) < O2N_GATE_MAX_THREADS &&
           svcWaitSynchronization(&index, &handle, 1, 0) != 0;
}

static void forget_thread(uint32_t handle)
{
    uint32_t i = thread_slot(handle);
    if (i < O2N_GATE_MAX_THREADS) {
        if (__atomic_load_n(&g_far[i], __ATOMIC_RELAXED)) {
            far_lock();
            __atomic_store_n(&g_far[i], 0, __ATOMIC_RELAXED);
            far_unlock();
        }
        /* Clear metadata before a concurrent CreateThread can take the slot. */
        __atomic_store_n(&g_thread_unstarted[i], 0, __ATOMIC_SEQ_CST);
        __atomic_store_n(&g_thread_id[i], 0, __ATOMIC_RELEASE);
        __atomic_store_n(&g_thread_own_prio[i], -1, __ATOMIC_RELEASE);
        __atomic_store_n(&g_threads[i], 0, __ATOMIC_RELEASE);
    }
}

static void start_thread(uint64_t *r)
{
    uint32_t i = thread_slot((uint32_t)r[0]);
    if (i < O2N_GATE_MAX_THREADS) {
        /* From here on a pause must assume the thread can run. */
        __atomic_store_n(&g_thread_unstarted[i], 0, __ATOMIC_SEQ_CST);
    }
    o2n_svc_invoke(r, 0x09);
}

bool o2n_gate_thread_unstarted(uint32_t handle)
{
    uint32_t i = thread_slot(handle);
    return i < O2N_GATE_MAX_THREADS &&
           __atomic_load_n(&g_thread_unstarted[i], __ATOMIC_SEQ_CST) &&
           __atomic_load_n(&g_threads[i], __ATOMIC_ACQUIRE) == handle;
}

static uint32_t thread_place(uint64_t id)
{
    for (uint32_t i = 0; id && i < O2N_GATE_MAX_THREADS; i++) {
        if (__atomic_load_n(&g_thread_id[i], __ATOMIC_ACQUIRE) == id) {
            return i;
        }
    }
    return O2N_GATE_MAX_THREADS;
}

static int32_t far_prio(uint32_t at);
static void far_apply(uint32_t at, uint32_t handle);

static uint32_t priority_slot(Handle handle, uint64_t *tid)
{
    u64 id = 0;
    if (R_FAILED(svcGetThreadId(&id, handle))) {
        id = 0;
    }
    if (tid) {
        *tid = id;
    }
    return thread_place(id);
}

int32_t o2n_gate_own_priority(uint64_t *tid)
{
    uint32_t i = priority_slot(CUR_THREAD_HANDLE, tid);
    return i < O2N_GATE_MAX_THREADS ? far_prio(i) : -1;
}

static void set_thread_priority(uint64_t *r)
{
    uint64_t tid;
    uint32_t i = priority_slot((Handle)r[0], &tid);
    int32_t next = (int32_t)r[1], old = -1;
    bool far = i < O2N_GATE_MAX_THREADS && __atomic_load_n(&g_far[i], __ATOMIC_RELAXED);
    if (far) {
        far_lock();
    }
    /* Publish before the SVC so a concurrent mailbox return sees the change. */
    if (i < O2N_GATE_MAX_THREADS) {
        old = __atomic_exchange_n(&g_thread_own_prio[i], next, __ATOMIC_ACQ_REL);
    }
    o2n_svc_invoke(r, 0x0D);
    if ((uint32_t)r[0] && i < O2N_GATE_MAX_THREADS &&
        __atomic_load_n(&g_thread_id[i], __ATOMIC_ACQUIRE) == tid) {
        __atomic_compare_exchange_n(&g_thread_own_prio[i], &next, old, false,
                                    __ATOMIC_ACQ_REL, __ATOMIC_RELAXED);
    }
    if (far) {
        if (g_far[i] && __atomic_load_n(&g_thread_id[i], __ATOMIC_ACQUIRE) == tid) {
            far_apply(i, __atomic_load_n(&g_threads[i], __ATOMIC_ACQUIRE));
        }
        far_unlock();
    }
}

/* The pause owner serializes these calls, including the restore path.
   Publish only a handle and a count; the watchdog must not take the lock. */
static uint64_t g_pause_target;
/* Protected by the pause lock. A pinned thread can need a peer to run
   before it can unpin. Give a slow target the first attempt next time,
   while all its peers are still runnable. */
static Handle g_slow_peer;

uint64_t o2n_gate_pause_target(void)
{
    return __atomic_load_n(&g_pause_target, __ATOMIC_ACQUIRE);
}

static Result pause_thread(Handle h, bool *unstarted, uint32_t *stopped, uint32_t *n,
                           bool reclaim)
{
    uint64_t start = armGetSystemTick();
    __atomic_store_n(&g_pause_target, ((uint64_t)*n << 32) | h, __ATOMIC_RELEASE);
    Result rc = svcSetThreadActivity(h, ThreadActivity_Paused);
    __atomic_store_n(&g_pause_target, 0, __ATOMIC_RELEASE);
    if (!rc) {
        stopped[(*n)++] = h;
        if (armTicksToNs(armGetSystemTick() - start) >= O2N_GATE_RECLAIM_PAUSE_NS) {
            g_slow_peer = h;
            /* The call has returned and the peer is in stopped[]. End
               this reclaim attempt before suspending any more peers.
               A fault restore still needs to finish acquiring coverage. */
            if (reclaim) {
                return O2N_GATE_PAUSE_SLOW;
            }
        }
    } else if (rc != KERNELRESULT(InvalidHandle)) {
        if (unstarted && o2n_gate_thread_unstarted(h)) {
            *unstarted = true;
            return 0;
        }
        s32 idx;
        if (svcWaitSynchronization(&idx, &h, 1, 0)) {
            return rc; /* neither closed nor signalled */
        }
    }
    return 0;
}

/* Only game threads start peers. Once the others are stopped, a skipped
   thread must still be unstarted or pass the normal pause checks. */
static Result pause_unstarted(const uint32_t *handles, const bool *unstarted, uint32_t count,
                              uint32_t *stopped, uint32_t *n, uint32_t *failed_handle,
                              bool reclaim)
{
    for (uint32_t i = 0; i < count; i++) {
        if (unstarted[i] && !o2n_gate_thread_unstarted(handles[i])) {
            Result rc = pause_thread(handles[i], NULL, stopped, n, reclaim);
            if (rc) {
                *failed_handle = handles[i];
                return rc;
            }
        }
    }
    return 0;
}

uint32_t o2n_gate_pause_threads(const uint32_t *handles, uint32_t count, bool allow_self,
                                uint32_t *stopped, uint32_t *n)
{
    uint32_t failed_handle;
    return o2n_gate_pause_threads_detail(handles, count, allow_self, stopped, n, &failed_handle);
}

uint32_t o2n_gate_pause_threads_detail(const uint32_t *handles, uint32_t count, bool allow_self,
                                       uint32_t *stopped, uint32_t *n, uint32_t *failed_handle)
{
    *failed_handle = 0;
    bool unstarted[O2N_GATE_MAX_THREADS];
    u64 self, tid;
    *n = 0;
    if (count > O2N_GATE_MAX_THREADS || svcGetThreadId(&self, CUR_THREAD_HANDLE)) {
        return UINT32_MAX;
    }
    /* Keep the snapshot intact for the caller's coverage check. The
       unstarted flags are indexed by snapshot position, not pause order. */
    uint32_t first = 0;
    if (g_slow_peer) {
        while (first < count && handles[first] != g_slow_peer) {
            first++;
        }
        if (first == count) {
            g_slow_peer = 0;
            first = 0;
        }
    }
    for (uint32_t k = 0; k < count; k++) {
        uint32_t i = k;
        if (k == 0) {
            i = first;
        } else if (k <= first) {
            i = k - 1;
        }
        unstarted[i] = false;
        if (!svcGetThreadId(&tid, handles[i]) && tid == self) {
            if (!allow_self) {
                *failed_handle = handles[i];
                return UINT32_MAX;
            }
            continue;
        }
        Result rc = pause_thread(handles[i], &unstarted[i], stopped, n, !allow_self);
        if (rc) {
            *failed_handle = handles[i];
            return rc;
        }
    }
    return pause_unstarted(handles, unstarted, count, stopped, n, failed_handle, !allow_self);
}

/* Also called after a partial pause. Never park or log from the fault path:
   finish the entire list and publish a fatal stop for the supervisor. */
uint32_t o2n_gate_resume_threads(const uint32_t *stopped, uint32_t count)
{
    Result failure = 0;
    Handle peer = 0;
    /* Runnable peers need not acquire the physical owner before their first
       ordinary load. Order completed writes before the first wakeup SVC. */
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    while (count) {
        Handle h = stopped[--count];
        for (unsigned attempt = 0; attempt < 3; attempt++) {
            Result rc = svcSetThreadActivity(h, ThreadActivity_Runnable);
            if (!rc || rc == KERNELRESULT(InvalidHandle)) {
                break;
            }
            s32 index;
            Result wait = svcWaitSynchronization(&index, &h, 1, 0);
            if (!wait || wait == KERNELRESULT(InvalidHandle)) {
                break; /* exited or closed during the resume */
            }
            if (attempt == 2 && !failure) {
                failure = rc;
                peer = h;
            }
        }
    }
    if (failure) {
        o2n_gate_stop_what(O2N_STOP_RESUME, failure, peer, 0, "thread resume failed");
    }
    return failure;
}

#ifndef O2N_THREAD_TEST
static uint64_t tracked_thread_id(uint32_t handle)
{
    uint32_t i = thread_slot(handle);
    return i < O2N_GATE_MAX_THREADS ? __atomic_load_n(&g_thread_id[i], __ATOMIC_ACQUIRE) : 0;
}

bool o2n_gate_threads_complete(void)
{
    return !__atomic_load_n(&g_threads_full, __ATOMIC_ACQUIRE);
}

uint32_t o2n_gate_threads(uint32_t *out, uint32_t max)
{
    uint32_t n = 0;
    for (uint32_t i = 0; i < O2N_GATE_MAX_THREADS && n < max; i++) {
        uint32_t h = __atomic_load_n(&g_threads[i], __ATOMIC_ACQUIRE);
        if (h) {
            out[n++] = h;
        }
    }
    return n;
}

static void inflight_reset(void);

void o2n_gate_reset(void)
{
    g_slow_peer = 0;
    o2n_memset(&g_o2n_gate, 0, sizeof(g_o2n_gate));
    o2n_memset(&g_o2n_stop, 0, sizeof(g_o2n_stop));
    o2n_memset(&g_o2n_gate_stats, 0, sizeof(g_o2n_gate_stats));
    o2n_memset(g_svc_logged, 0, sizeof(g_svc_logged));
    o2n_memset(g_unimpl_logged, 0, sizeof(g_unimpl_logged));
    o2n_memset(g_threads, 0, sizeof(g_threads));
    o2n_memset(g_thread_id, 0, sizeof(g_thread_id));
    o2n_memset(g_thread_own_prio, 0xff, sizeof(g_thread_own_prio));
    o2n_memset(g_thread_unstarted, 0, sizeof(g_thread_unstarted));
    o2n_memset(&g_event_read, 0, sizeof(g_event_read));
    o2n_memset(g_far, 0, sizeof(g_far));
    o2n_memset(&g_corenum, 0, sizeof(g_corenum));
    g_threads_full = 0;
    inflight_reset();
    __atomic_store_n(&g_stop_claimed, 0, __ATOMIC_RELEASE);
}

static uint64_t raw_info(uint32_t id);
static uint64_t phys_free(void);
static bool phys_free_sample(uint64_t *free);

static void *audio_alloc(size_t bytes)
{
    return o2n_gb_phys_fits(phys_free(), bytes) ? o2n_video_mem_alloc(bytes) : NULL;
}

static void lazy_args_index(void);

/* The runtime's own use (its image, heap and set-up) before the game's
   modules are loaded: UsedMemorySize and UsedNonSystemMemorySize then. With
   lazy memory it is left out of the used and the total memory the game is
   told (lazy_info), so the game sees what it uses itself, as on a Switch 2,
   where there is no runtime. Total minus used, which games size their heaps
   from, stays the same. A game that checks its used memory against a limit
   at boot can stop otherwise. The idea and this code are WhiteCoreWebUI's,
   from the switch1-4gb fork of Ounce2NX. Not reset with the gate. */
static uint64_t g_own_used7, g_own_used22;

void o2n_gate_note_own_use(void)
{
    if (!g_o2n_gate.memory_hide_runtime) {
        return;
    }
    g_own_used7 = raw_info(7);
    g_own_used22 = raw_info(22);
    O2N_INFO("lazy memory: the runtime's own use before the game loads, %lu MiB (%lu MiB "
             "non-system), is left out of the used and total memory the game is told",
             (unsigned long)(g_own_used7 >> 20), (unsigned long)(g_own_used22 >> 20));
}

static uint64_t less_own(uint64_t v, uint64_t own)
{
    if (!g_o2n_gate.memory_hide_runtime) {
        return v;
    }
    return v > own ? v - own : 0;
}

void o2n_gate_lazy_setup(uint64_t base, uint64_t b, uint64_t cap, uint64_t heap,
                         uint64_t alias)
{
    o2n_ipc_audio_allocator(audio_alloc, o2n_video_mem_free);
    g_o2n_gate.lazy_base = base;
    g_o2n_gate.lazy_b = b;
    g_o2n_gate.lazy_cap = cap;
    g_o2n_gate.lazy_alias = alias;
    g_o2n_gate.lazy_heap = heap;
    g_o2n_gate.lazy_used7 = raw_info(7) + HEAP_HEADROOM;
    g_o2n_gate.lazy_used22 = raw_info(22) + HEAP_HEADROOM;
    lazy_args_index();
    __atomic_store_n(&g_o2n_gate.lazy, true, __ATOMIC_RELEASE);
}

uint64_t g_o2n_self_start, g_o2n_self_end; /* the runtime NSO, set at startup */

void o2n_gate_describe(uint64_t addr, char *out, unsigned outsz)
{
    if (addr >= g_o2n_self_start && addr < g_o2n_self_end) {
        o2n_snprintf(out, outsz, "o2n+0x%lx", (unsigned long)(addr - g_o2n_self_start));
        return;
    }
    for (uint32_t k = 0; k < g_o2n_gate.module_count; k++) {
        const O2nGateModule *m = &g_o2n_gate.modules[k];
        if (addr >= m->start && addr < m->end) {
            o2n_snprintf(out, outsz, "%s+0x%lx", m->name, (unsigned long)(addr - m->start));
            return;
        }
    }
    if (addr >= g_o2n_gate.cave_start && addr < g_o2n_gate.cave_end) {
        o2n_snprintf(out, outsz, "cave+0x%lx", (unsigned long)(addr - g_o2n_gate.cave_start));
        return;
    }
    if (addr >= g_o2n_gate.player_start && addr < g_o2n_gate.player_end) {
        o2n_snprintf(out, outsz, O2N_PATCH_FILE_NAME "+0x%lx",
                     (unsigned long)(addr - g_o2n_gate.player_start));
        return;
    }
    for (uint32_t k = 0; k < g_o2n_gate.hidden_count; k++) {
        const O2nGateModule *m = &g_o2n_gate.hidden[k];
        if (addr >= m->start && addr < m->end) {
            o2n_snprintf(out, outsz, "%s+0x%lx", m->name, (unsigned long)(addr - m->start));
            return;
        }
    }
    o2n_snprintf(out, outsz, "0x%lx", (unsigned long)addr);
}

/* True if [addr, addr + size) is plain read-write heap memory. */
static bool heap_usable(uint64_t addr, uint64_t size, MemoryInfo *mi)
{
    u32 pi;
    if (R_FAILED(svcQueryMemory(mi, &pi, addr))) {
        o2n_memset(mi, 0, sizeof(*mi));
        return false;
    }
    return mi->type == MemType_Heap && (mi->perm & Perm_Rw) == Perm_Rw && mi->attr == 0 &&
           mi->addr <= addr && mi->addr + mi->size >= addr + size;
}

static uint64_t raw_info(uint32_t id)
{
    uint64_t a[8];
    o2n_memset(a, 0, sizeof(a));
    a[1] = id;
    a[2] = CUR_PROCESS_HANDLE;
    o2n_svc_invoke(a, 0x29);
    if ((uint32_t)a[0]) {
        return 0;
    }
    uint64_t own = id == 7 || id == 22 ? g_o2n_gate.own_bytes : 0;
    return a[1] > own ? a[1] - own : 0;
}

/* Start of the game's heap: the first byte after the launcher's reserve. */
static uint64_t game_heap_start(void)
{
    return g_o2n_gate.heap_base + g_o2n_gate.heap_reserve;
}

static bool mapped_with(uint64_t addr, uint64_t size, u32 perm)
{
    if (!size || addr + size < addr) {
        return false;
    }
    uint64_t end = addr + size;
    while (addr < end) {
        MemoryInfo mi;
        u32 pi;
        if (R_FAILED(svcQueryMemory(&mi, &pi, addr)) || (mi.perm & perm) != perm ||
            mi.type == 0) {
            return false;
        }
        uint64_t next = mi.addr + mi.size;
        if (next <= addr) {
            return false;
        }
        addr = next;
    }
    return true;
}

bool o2n_gate_readable(uint64_t addr, uint64_t size)
{
    return mapped_with(addr, size, Perm_R);
}

bool o2n_gate_writable(uint64_t addr, uint64_t size)
{
    return mapped_with(addr, size, Perm_Rw);
}

static void stop(int reason, uint64_t code, uint64_t arg0, uint64_t arg1, uint64_t site,
                 const char *what)
{
    int expected = 0;
    if (__atomic_compare_exchange_n(&g_stop_claimed, &expected, 1, false, __ATOMIC_ACQ_REL,
                                    __ATOMIC_ACQUIRE)) {
        u64 tid = 0;
        svcGetThreadId(&tid, CUR_THREAD_HANDLE);
        g_o2n_stop.code = code;
        g_o2n_stop.arg0 = arg0;
        g_o2n_stop.arg1 = arg1;
        g_o2n_stop.site = site;
        g_o2n_stop.thread_id = tid;
        o2n_strlcpy(g_o2n_stop.what, what ? what : "", sizeof(g_o2n_stop.what));
        __atomic_store_n(&g_o2n_stop.reason, reason, __ATOMIC_RELEASE);
    }
}

void o2n_gate_stop(int reason, uint64_t code, uint64_t arg0, uint64_t arg1, uint64_t site)
{
    stop(reason, code, arg0, arg1, site, NULL);
}

void o2n_gate_stop_what(int reason, uint64_t code, uint64_t arg0, uint64_t site,
                        const char *what)
{
    stop(reason, code, arg0, 0, site, what);
}

void o2n_gate_park(void)
{
    for (;;) {
        svcSleepThread(1000000000000000000LL);
    }
}

void o2n_gate_log_backtrace(int level, uint64_t fp)
{
    for (int depth = 0; depth < 12 && fp && !(fp & 0xF); depth++) {
        if (!o2n_gate_readable(fp, 16)) {
            break;
        }
        const uint64_t *frame = (const uint64_t *)(uintptr_t)fp;
        char where[48];
        o2n_gate_describe(frame[1], where, sizeof(where));
        o2n_log(level, "  #%-2d %s", depth, where);
        if (frame[0] <= fp) {
            break;
        }
        fp = frame[0];
    }
}

/* Stop a game thread that keeps retrying a command the system rejects.
   game_fp is the game's x29 at the SVC. The SVC wrappers are leaf functions,
   so the first backtrace entry is the caller of the wrapper's caller. */
static void retry_check(const O2nIpcCall *c, uint64_t site, uint64_t game_fp)
{
    if (!g_o2n_gate.retry_stop || c->streak < g_o2n_gate.retry_stop) {
        return;
    }
    char where[48];
    o2n_gate_describe(site, where, sizeof(where));
    if (c->req.domain) {
        O2N_ERR("game retried ipc %s.%u cmd %u %u times, failing every time (last 0x%x), "
                "at %s; stopping it",
                c->name, c->req.object_id, c->req.cmd, c->streak, c->result, where);
    } else {
        O2N_ERR("game retried ipc %s cmd %u %u times, failing every time (last 0x%x), at %s; "
                "stopping it",
                c->name, c->req.cmd, c->streak, c->result, where);
    }
    o2n_gate_log_backtrace(O2N_LOG_ERROR, game_fp);
    o2n_gate_stop(O2N_STOP_RETRY, c->result, c->req.cmd, c->handle, site);
    o2n_gate_park();
}

void o2n_gate_on_return(void);
void o2n_gate_on_return(void)
{
    O2N_ERR("game entry returned to the launcher");
    o2n_gate_stop(O2N_STOP_RETURNED, 0, 0, 0, 0);
    o2n_gate_park();
}

static inline uint64_t tls_base(void)
{
    uint64_t v;
    __asm__ volatile("mrs %0, tpidrro_el0" : "=r"(v));
    return v;
}

bool o2n_gate_may_svc(void)
{
    return *(const volatile uint16_t *)(uintptr_t)(tls_base() + 0x100) == 0;
}

/* The stub's `blr` returns to its `ldp x29, x30`; the word after it is
 * `b site+4`. */
static uint64_t site_of(const O2nGateFrame *f)
{
    const uint32_t *p = (const uint32_t *)(uintptr_t)f->lr;
    uint32_t b = p[1];
    if ((b & 0xFC000000u) != 0x14000000u) {
        return 0;
    }
    int64_t off = (int64_t)((uint64_t)(b & 0x3FFFFFFu) << 38) >> 36;
    return f->lr + 4 + (uint64_t)off - 4;
}

/* The stub pushed the game's x29/x30 just above the frame. */
static uint64_t caller_of(const O2nGateFrame *f)
{
    return ((const uint64_t *)(const void *)(f + 1))[1];
}

static uint64_t scale_tick(uint64_t t)
{
    /* 19.2 MHz -> 31.25 MHz. Match the MRS rewrite in rewrite.c for
       every uint64_t input, including wrap of the scaled result. */
    return t / 384 * 625 + (t % 384) * 625 / 384;
}

static bool allowed(uint32_t n)
{
    return n < 0x100 && ((g_o2n_gate.svc_allowed[n / 8] >> (n % 8)) & 1);
}

/* Lazy heap: unmapped chunks of the heap are reported as heap memory, the
   rest of the range as inaccessible, and a free block below it ends where it
   starts. Returns true if addr is in the range. */
static bool fix_meminfo_lazy(MemoryInfo *mi, uint64_t addr)
{
    uint64_t b = g_o2n_gate.lazy_base, end = b + g_o2n_gate.lazy_cap;
    uint64_t lim = b + __atomic_load_n(&g_o2n_commit.limit, __ATOMIC_ACQUIRE);
    if (addr < b || addr >= end) {
        if (addr < b && mi->addr + mi->size > b) {
            mi->size = b - mi->addr;
        } else if (addr >= end && mi->addr < end) {
            mi->size -= end - mi->addr;
            mi->addr = end;
        }
        return false;
    }
    if (addr < lim) {
        uint64_t lo = mi->addr < b ? b : mi->addr;
        uint64_t hi = mi->addr + mi->size > lim ? lim : mi->addr + mi->size;
        if (mi->type == MemType_Unmapped) {
            mi->type = MemType_Heap;
            mi->perm = Perm_Rw;
            mi->attr = 0;
            mi->ipc_refcount = 0;
            mi->device_refcount = 0;
        } else if (mi->type == MemType_ModuleCodeMutable || mi->type == MemType_ModuleCodeStatic) {
            /* the heap as code-memory aliases (o2n/heapalias.h): heap to the
               game; a chunk being shown (0x08, no access for a moment) reads
               as heap too. A shown one keeps its permission (the game may
               have protected it). */
            if (mi->type == MemType_ModuleCodeStatic && mi->perm == Perm_None) {
                mi->perm = Perm_Rw;
            }
            mi->type = MemType_Heap;
        }
        mi->addr = lo;
        mi->size = hi - lo;
    } else {
        mi->addr = lim;
        mi->size = end - lim;
        mi->type = STATE_INACCESSIBLE;
        mi->perm = 0;
        mi->attr = 0;
        mi->ipc_refcount = 0;
        mi->device_refcount = 0;
    }
    return true;
}

/* [addr, addr + size) overlaps the kernel's heap or alias region where the
   game is told another one: its heap region is the lazy heap range or the
   part after the launcher's reserve (svc_get_info), and with the lazy heap
   its alias region ends early. The game does not know these parts are
   there, and the free parts of them look free to it. */
static bool in_untold_region(uint64_t addr, uint64_t size)
{
    uint64_t end = addr + size;
    uint64_t h = raw_info(4), hs = raw_info(5), a = raw_info(2), as = raw_info(3);
    return (hs && addr < h + hs && h < end) || (as && addr < a + as && a < end);
}

static void fix_meminfo(MemoryInfo *mi, uint64_t addr)
{
    if (g_o2n_gate.lazy && fix_meminfo_lazy(mi, addr)) {
        return;
    }
    uint64_t end = mi->addr + mi->size;
    if (mi->type == MemType_Unmapped && end > addr &&
        __atomic_load_n(&g_o2n_gb.out, __ATOMIC_RELAXED)) {
        uint64_t lo = mi->addr;
        if (o2n_gb_query(&g_o2n_gb, addr, &lo, &end)) {
            mi->type = MemType_Heap;
            mi->perm = Perm_Rw;
            mi->attr = 0;
            mi->ipc_refcount = 0;
            mi->device_refcount = 0;
        }
        mi->addr = lo;
        mi->size = end - lo;
    }
    for (uint32_t k = 0; k < g_o2n_gate.hidden_count; k++) {
        const O2nGateModule *h = &g_o2n_gate.hidden[k];
        if (addr >= h->start && addr < h->end) {
            mi->addr = h->start;
            mi->size = h->end - h->start;
            mi->type = STATE_INACCESSIBLE;
            mi->attr = 0;
            mi->perm = 0;
            mi->ipc_refcount = 0;
            mi->device_refcount = 0;
            return;
        }
    }
    /* A kernel block may run into a hidden range (heap blocks merge): clip it
       so the game never sees part of one. */
    for (uint32_t k = 0; k < g_o2n_gate.hidden_count; k++) {
        const O2nGateModule *h = &g_o2n_gate.hidden[k];
        uint64_t end = mi->addr + mi->size;
        if (h->end <= addr && mi->addr < h->end) {
            mi->addr = h->end;
            mi->size = end - h->end;
        } else if (h->start > addr && end > h->start) {
            mi->size = h->start - mi->addr;
        }
    }
    if (addr >= g_o2n_gate.modules_start && addr < g_o2n_gate.modules_end) {
        if (mi->type == STATE_ALIAS_CODE) {
            mi->type = STATE_CODE;
        } else if (mi->type == STATE_ALIAS_CODE_DATA) {
            mi->type = STATE_CODE_DATA;
        }
    }
}

/* The kernel reads a core mask of 64 bits, but libnx declares this call with
   32: a compiler may then leave anything in the register's upper half, which
   names cores the process does not have, and the kernel refuses the call. */
Result set_core_mask(Handle handle, s32 ideal, u64 mask) __asm__("svcSetThreadCoreMask");

/* A Switch 1 application has cores 0-2 (APP_CORES). A Switch 2 game also
   names core 3 and up: those fold onto 0..2 (n % 3), which keeps a per-core
   worker pool spread evenly. A thread of the main thread's priority or
   higher that this would put on the main thread's core goes to the other
   two cores instead, as there it would preempt the main thread or, at the
   same priority, hold the core from it.

   With fourth_core (g_o2n_gate.core3) the game's core 3 is the console's
   core 3, where Horizon runs its system services and which the title's NPDM
   allows. Cores 4 and up still fold. This helps a game with a worker for
   each of its cores 1 to 5: folded onto three cores, the five would share
   cores 1 and 2 while core 3 ran none of the game. */
#define APP_CORES 0x7ULL

static uint64_t own_cores(void)
{
    return g_o2n_gate.core3 ? APP_CORES | 8u : APP_CORES;
}

static uint64_t spare_cores(void)
{
    uint64_t m = APP_CORES & ~(1ULL << g_o2n_gate.main_core);
    return m ? m : APP_CORES;
}

/* prio < 0: not known. */
static bool keep_off_main(int32_t prio)
{
    return prio >= 0 && prio <= g_o2n_gate.main_prio;
}

static uint64_t fold_mask(uint64_t mask, int32_t prio)
{
    uint64_t low = mask & own_cores(), high = 0;
    for (unsigned i = 3; i < 64; i++) {
        if (((mask & ~low) >> i) & 1) {
            high |= 1ULL << (i % 3);
        }
    }
    uint64_t main_bit = 1ULL << g_o2n_gate.main_core;
    if ((high & main_bit) && !(low & main_bit) && keep_off_main(prio)) {
        high = (high & ~main_bit) | spare_cores();
    }
    return low | high;
}

static int32_t fold_core(int32_t core, int32_t prio)
{
    if (core < 3 || (core == 3 && g_o2n_gate.core3)) {
        return core;
    }
    int32_t c = core % 3;
    if (c == g_o2n_gate.main_core && keep_off_main(prio)) {
        uint64_t m = spare_cores();
        uint32_t k = (uint32_t)(core / 3 - 1) % (uint32_t)__builtin_popcountll(m);
        for (int32_t i = 0; i < 3; i++) {
            if (((m >> i) & 1) && k-- == 0) {
                return i;
            }
        }
    }
    return c;
}

/* Threads the game pins to its cores 3 and up (o2n/farcore.h). */
uint32_t g_o2n_far_mode;
static bool g_far_on;
static uint32_t g_far_lock;

static O2nFarPlace far_place(uint32_t at)
{
    return o2n_far_place(__atomic_load_n(&g_far_on, __ATOMIC_RELAXED),
                         __atomic_load_n(&g_far[at], __ATOMIC_RELAXED) - 1,
                         __atomic_load_n(&g_thread_own_prio[at], __ATOMIC_ACQUIRE),
                         (uint32_t)own_cores(), g_o2n_gate.main_core, g_o2n_gate.main_prio);
}

/* The priority a listed thread is to run at. */
static int32_t far_prio(uint32_t at)
{
    return __atomic_load_n(&g_far[at], __ATOMIC_RELAXED)
               ? far_place(at).prio
               : __atomic_load_n(&g_thread_own_prio[at], __ATOMIC_ACQUIRE);
}

/* Taken for a pin, a priority or a switch of all of them, which are rare. A
   short sleep, not a yield: a yielding thread can lose its core for good. */
static void far_lock(void)
{
    while (__atomic_exchange_n(&g_far_lock, 1, __ATOMIC_ACQUIRE)) {
        svcSleepThread(YIELD_SLEEP_NS);
    }
}

static void far_unlock(void)
{
    __atomic_store_n(&g_far_lock, 0, __ATOMIC_RELEASE);
}

/* Under the lock: a listed thread's cores and priority as they are to be. */
static void far_apply(uint32_t at, uint32_t handle)
{
    const O2nFarPlace p = far_place(at);
    /* Its ideal core stays (-3): a later call of the game's can name it. One
       without an ideal core, or with one it is to keep off, has none (-1). */
    Result rc = set_core_mask(handle, -3, p.mask);
    if (R_FAILED(rc)) {
        rc = set_core_mask(handle, -1, p.mask);
    }
    if (R_SUCCEEDED(rc) && p.prio >= 0) {
        rc = svcSetThreadPriority(handle, (u32)p.prio);
    }
    static bool told;
    if (R_FAILED(rc) && !__atomic_exchange_n(&told, true, __ATOMIC_RELAXED)) {
        O2N_ERR("far_cores: thread %lu keeps its cores or its priority (cores 0x%x, priority %d "
                "refused: 0x%x)",
                (unsigned long)g_thread_id[at], p.mask, (int)p.prio, rc);
    }
}

/* The game has just pinned a thread to one core of the Switch 2's, or given
   it several (core -1). The kernel has the folded one by then. */
static void far_set(uint32_t handle, int32_t core)
{
    u64 tid = 0;
    if (g_o2n_far_mode == O2N_FAR_CORES_PINNED || R_FAILED(svcGetThreadId(&tid, handle))) {
        return;
    }
    const uint32_t at = thread_place(tid);
    if (at == O2N_GATE_MAX_THREADS) {
        return;
    }
    far_lock();
    const int32_t prio = __atomic_load_n(&g_thread_own_prio[at], __ATOMIC_ACQUIRE);
    if (core >= 3) {
        __atomic_store_n(&g_far[at], (uint8_t)(1 + fold_core(core, prio)), __ATOMIC_RELAXED);
        far_apply(at, handle);
    } else if (g_far[at]) {
        const bool lower = far_prio(at) != prio;
        __atomic_store_n(&g_far[at], 0, __ATOMIC_RELAXED);
        if (lower) {
            svcSetThreadPriority(handle, (u32)prio);
        }
    }
    far_unlock();
}

/* The priority the game gave a thread, for the choice of its cores: one that
   runs a step lower (o2n_far_place) says so to the kernel. */
static int32_t given_prio(uint32_t handle)
{
    int32_t prio = -1;
    u64 tid = 0;
    if (g_o2n_far_mode != O2N_FAR_CORES_PINNED && R_SUCCEEDED(svcGetThreadId(&tid, handle))) {
        const uint32_t at = thread_place(tid);
        if (at < O2N_GATE_MAX_THREADS && __atomic_load_n(&g_far[at], __ATOMIC_RELAXED)) {
            return __atomic_load_n(&g_thread_own_prio[at], __ATOMIC_ACQUIRE);
        }
    }
    svcGetThreadPriority(&prio, handle);
    return prio;
}

/* What the game reads back of such a thread: the priority it gave it, and the
   core it folds onto alone, as with far_cores = pinned. */
static void far_answer(uint32_t nr, uint32_t handle, uint64_t *r)
{
    u64 tid = 0;
    const uint32_t at = R_SUCCEEDED(svcGetThreadId(&tid, handle)) ? thread_place(tid)
                                                                  : O2N_GATE_MAX_THREADS;
    const uint8_t far = at < O2N_GATE_MAX_THREADS
                            ? __atomic_load_n(&g_far[at], __ATOMIC_RELAXED)
                            : 0;
    if (!far) {
        return;
    }
    if (nr == 0x0E) {
        r[2] = 1ULL << (far - 1);
    } else if ((int32_t)r[1] == far_prio(at)) {
        r[1] = (uint32_t)__atomic_load_n(&g_thread_own_prio[at], __ATOMIC_ACQUIRE);
    }
}

void o2n_gate_far_cores(uint32_t mode)
{
    g_o2n_far_mode = mode;
    __atomic_store_n(&g_far_on, mode == O2N_FAR_CORES_FREE, __ATOMIC_RELAXED);
}

void o2n_gate_far_flip(void)
{
    far_lock();
    __atomic_store_n(&g_far_on, !g_far_on, __ATOMIC_RELAXED);
    for (uint32_t i = 0; i < O2N_GATE_MAX_THREADS; i++) {
        const uint32_t h = __atomic_load_n(&g_threads[i], __ATOMIC_ACQUIRE);
        if (h && g_far[i] && __atomic_load_n(&g_thread_id[i], __ATOMIC_ACQUIRE)) {
            far_apply(i, h);
        }
    }
    far_unlock();
}

bool o2n_gate_far_count(uint32_t *threads)
{
    uint32_t n = 0;
    for (uint32_t i = 0; i < O2N_GATE_MAX_THREADS; i++) {
        n += __atomic_load_n(&g_far[i], __ATOMIC_RELAXED) != 0;
    }
    *threads = n;
    return __atomic_load_n(&g_far_on, __ATOMIC_RELAXED);
}

/* The core numbers the game asked for (o2n/corenum.h): what
   GetCurrentProcessorNumber answers a thread pinned to one of the Switch 2's
   cores 3 and up. */
_Static_assert(O2N_CORENUM_SLOTS == O2N_GATE_MAX_THREADS, "a slot for each listed thread");

static void vcore_set(uint32_t handle, uint64_t mask)
{
    u64 tid = 0;
    if (R_SUCCEEDED(svcGetThreadId(&tid, (Handle)handle))) {
        const bool one = mask && !(mask & (mask - 1));
        o2n_corenum_set(&g_corenum, tid, one ? __builtin_ctzll(mask) : -1);
    }
}

int32_t o2n_gate_vcore_of(uint64_t tid)
{
    return o2n_corenum_of(&g_corenum, tid);
}

void o2n_gate_corenum_status(bool final)
{
    static uint64_t last_given; /* supervisor only, as last_now */
    static uint32_t last_now;
    const O2nCoreNums *t = &g_corenum;
    const uint64_t given = __atomic_load_n(&t->given, __ATOMIC_RELAXED);
    const uint32_t now = __atomic_load_n(&t->now, __ATOMIC_RELAXED);
    if (given == 0 || (!final && given == last_given && now == last_now)) {
        return;
    }
    last_given = given;
    last_now = now;
    O2N_INFO("core numbers: %u of %u places in use, at most %u at once, %lu given so far; %u "
             "pins found none",
             now, O2N_CORENUM_MAX,
             __atomic_load_n(&t->most, __ATOMIC_RELAXED), (unsigned long)given,
             __atomic_load_n(&t->left_out, __ATOMIC_RELAXED));
}

static const char *g_own_names[O2N_GATE_OWN_MAX];
static uint32_t g_own_handles[O2N_GATE_OWN_MAX];
static uint32_t g_own_n;

void o2n_gate_note_own_thread(const char *name, uint32_t handle)
{
    uint32_t i = __atomic_fetch_add(&g_own_n, 1, __ATOMIC_ACQ_REL);
    if (i >= O2N_GATE_OWN_MAX || !handle) {
        return;
    }
    g_own_names[i] = name;
    __atomic_store_n(&g_own_handles[i], handle, __ATOMIC_RELEASE);
}

uint32_t o2n_gate_own_threads(const char **names, uint32_t *handles, uint32_t max)
{
    uint32_t n = 0;
    for (uint32_t i = 0; i < O2N_GATE_OWN_MAX && n < max; i++) {
        uint32_t h = __atomic_load_n(&g_own_handles[i], __ATOMIC_ACQUIRE);
        if (h) {
            names[n] = g_own_names[i];
            handles[n++] = h;
        }
    }
    return n;
}

static int32_t vcore_get(void)
{
    if (!__atomic_load_n(&g_corenum.top, __ATOMIC_RELAXED)) {
        return -1;
    }
    const uint64_t tls = tls_base();
    uint64_t tid;
    if (!o2n_corenum_id(&g_corenum, tls, &tid)) {
        if (R_FAILED(svcGetThreadId(&tid, CUR_THREAD_HANDLE))) {
            return -1;
        }
        o2n_corenum_keep_id(&g_corenum, tls, tid);
    }
    return o2n_corenum_of(&g_corenum, tid);
}

/* The calling thread ends: its core number's place is free again. */
static void vcore_end(void)
{
    u64 tid = 0;
    svcGetThreadId(&tid, CUR_THREAD_HANDLE);
    o2n_corenum_end(&g_corenum, tid, tls_base(), thread_place(tid));
}

static void copy_name(char *dst, size_t dstsz, uint64_t src, size_t max)
{
    dst[0] = 0;
    if (!g_o2n_gate.lazy) {
        o2n_gate_commit(src, max); /* lazy SVC arguments are restored before dispatch */
    }
    if (!o2n_gate_readable(src, 1)) {
        return;
    }
    size_t k = 0;
    const char *s = (const char *)(uintptr_t)src;
    while (k + 1 < dstsz && k < max && o2n_gate_readable(src + k, 1) && s[k]) {
        char c = s[k];
        dst[k++] = (c >= 0x20 && c < 0x7F) ? c : '?';
    }
    dst[k] = 0;
}

static bool take_log_slot(uint32_t *count, uint32_t limit)
{
    if (!count) {
        return false;
    }
    uint32_t seen = __atomic_load_n(count, __ATOMIC_RELAXED);
    while (seen < limit) {
        if (__atomic_compare_exchange_n(count, &seen, seen + 1, true,
                                        __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
            return true;
        }
    }
    return false;
}

static void trace(uint32_t n, const uint64_t *in, const uint64_t *out, uint64_t site,
                  const char *note)
{
    int mode = g_o2n_gate.svc_trace;
    if (mode == O2N_TRACE_OFF) {
        return;
    }
    if (mode == O2N_TRACE_FIRST && !take_log_slot(&g_svc_logged[n & 0xFF], 4)) {
        return;
    }
    char where[48];
    o2n_gate_describe(site, where, sizeof(where));
    o2n_log(O2N_LOG_INFO, "svc %02x %s @%s (%lx %lx %lx %lx) -> %x %lx%s%s", n, svc_name(n), where,
            (unsigned long)in[0], (unsigned long)in[1], (unsigned long)in[2],
            (unsigned long)in[3], (uint32_t)out[0], (unsigned long)out[1], note[0] ? " " : "",
            note);
}

/* Lazy heap: the alias region ends where the heap range starts, the heap
   region is the range, and the memory totals let the game size a lazy_heap
   heap (used memory counts the heap as the game sized it, not what is
   mapped). Returns false for other IDs. */
static bool lazy_info(uint32_t id, uint64_t *r, const char **note)
{
    const O2nGateConfig *g = &g_o2n_gate;
    uint64_t v;
    switch (id) {
    case 3: /* AliasRegionSize */
    case 28: /* AliasRegionExtraSize */
    case 29: { /* Empty Switch 2 region begins at the guest alias end. */
        uint64_t end = o2n_alias_end(g->lazy_b, g->lazy_side, g_o2n_zram.arena);
        v = id == 29 ? end : end - g->lazy_alias;
        if (id == 28) {
            o2n_svc_invoke(r, 0x29);
            if ((uint32_t)r[0]) {
                return true;
            }
            v = o2n_alias_extra(g->lazy_b + g->lazy_cap - g->lazy_alias, v, r[1]);
        }
        break;
    }
    case 4: /* HeapRegionAddress */
        v = g->lazy_base;
        break;
    case 5: /* HeapRegionSize */
        v = g->lazy_cap;
        break;
    case 6: /* TotalMemorySize */
        v = less_own(g->lazy_used7 + g->lazy_heap, g_own_used7);
        break;
    case 21: /* TotalNonSystemMemorySize */
        v = less_own(g->lazy_used22 + g->lazy_heap, g_own_used22);
        break;
    case 7:    /* UsedMemorySize */
    case 22: { /* UsedNonSystemMemorySize */
        uint64_t raw = raw_info(id), mapped = o2n_commit_bytes(&g_o2n_commit);
        v = (raw > mapped ? raw - mapped : 0) + HEAP_HEADROOM +
            __atomic_load_n(&g_o2n_commit.limit, __ATOMIC_ACQUIRE);
        O2nGatePhys *p = &g_o2n_gate_phys;
        uint64_t total = (id == 7 ? g->lazy_used7 : g->lazy_used22) + g->lazy_heap;
        v = o2n_budget_query(&p->budget, id, total, v,
                             __atomic_load_n(&p->mapped, __ATOMIC_RELAXED),
                             g->memory_budget, g->memory_budget_shadow);
        /* As for the totals above: the free memory told stays the same. */
        v = less_own(v, id == 7 ? g_own_used7 : g_own_used22);
        break;
    }
    default:
        return false;
    }
    r[0] = 0;
    r[1] = v;
    *note = "(lazy heap)";
    return true;
}

static void svc_get_info(uint64_t *r, const char **note)
{
    uint32_t id0 = (uint32_t)r[1];
    if (g_o2n_gate.lazy && r[2] == CUR_PROCESS_HANDLE && r[3] == 0 &&
        lazy_info(id0, r, note)) {
        return;
    }
    switch (id0) {
    case 0: /* CoreMask */
        /* The title's NPDM may also allow the console's core 3
           (fourth_core). The game is still told a Switch 1 application's
           cores: only the threads it pins to its core 3 go there. */
        if (r[2] == CUR_PROCESS_HANDLE) {
            o2n_svc_invoke(r, 0x29);
            if ((uint32_t)r[0] == 0) {
                r[1] &= APP_CORES;
            }
            return;
        }
        break;
    case 29:
    case 30: {
        /* Switch 2 kernel only. Answered as an empty region right after the
         * alias region, as emulators answer it. */
        uint64_t a[8], s[8];
        o2n_memset(a, 0, sizeof(a));
        o2n_memset(s, 0, sizeof(s));
        a[1] = 2; /* AliasRegionAddress */
        a[2] = r[2];
        s[1] = 3; /* AliasRegionSize */
        s[2] = r[2];
        o2n_svc_invoke(a, 0x29);
        o2n_svc_invoke(s, 0x29);
        r[0] = (uint32_t)a[0] ? a[0] : s[0];
        r[1] = id0 == 29 ? a[1] + s[1] : 0;
        *note = "(gate answer, unverified)";
        return;
    }
    case 31:
    case 32:
        r[0] = 0;
        r[1] = 0;
        *note = "(gate answer, unverified)";
        return;
    case 33:
        r[0] = 0;
        r[1] = 0x1000;
        *note = "(gate answer, unverified)";
        return;
    case 4: /* HeapRegionAddress */
    case 5: /* HeapRegionSize */
        if (r[2] == CUR_PROCESS_HANDLE) {
            /* The game's heap region starts after the launcher's reserve. */
            uint64_t a[8], s[8];
            o2n_memset(a, 0, sizeof(a));
            o2n_memset(s, 0, sizeof(s));
            a[1] = 4;
            a[2] = r[2];
            s[1] = 5;
            s[2] = r[2];
            o2n_svc_invoke(a, 0x29);
            o2n_svc_invoke(s, 0x29);
            r[0] = (uint32_t)a[0] ? a[0] : s[0];
            uint64_t gstart = game_heap_start(), kend = a[1] + s[1];
            r[1] = id0 == 4 ? gstart : (kend > gstart ? kend - gstart : 0);
            *note = "(virtualized)";
            return;
        }
        break;
    case 7: /* UsedMemorySize */
        if (r[2] == CUR_PROCESS_HANDLE) {
            o2n_svc_invoke(r, 0x29);
            if ((uint32_t)r[0] == 0) {
                r[1] = (r[1] > g_o2n_gate.own_bytes ? r[1] - g_o2n_gate.own_bytes : 0) +
                       HEAP_HEADROOM;
                *note = "(+8 MiB launcher headroom)";
            }
            return;
        }
        break;
    case 22: /* UsedNonSystemMemorySize */
        if (r[2] == CUR_PROCESS_HANDLE) {
            o2n_svc_invoke(r, 0x29);
            if ((uint32_t)r[0] == 0) {
                r[1] = r[1] > g_o2n_gate.own_bytes ? r[1] - g_o2n_gate.own_bytes : 0;
            }
            return;
        }
        break;
    default:
        break;
    }
    o2n_svc_invoke(r, 0x29);
    if ((uint32_t)r[0] == 0 && g_o2n_gate.scale_ticks && (id0 == 10 || id0 == 25)) {
        r[1] = scale_tick(r[1]);
        *note = "(ticks scaled)";
    }
}

/* --- lazy heap: memory the kernel is handed must be mapped first ----------
   The kernel answers unmapped memory in an SVC argument with an error, not a
   fault, so these ranges are mapped before the call. Rows: register with the
   address, register with the size (-1: fixed), and the fixed size or the
   size register's unit. */
typedef struct {
    uint8_t svc;
    int8_t addr;
    int8_t size;
    uint16_t unit;
    bool attr;
} LazyArg;

static const LazyArg k_lazy_args[] = { /* one SVC's rows together (lazy_args) */
    {0x02, 0, 1, 1, 1},      /* SetMemoryPermission(addr, size, perm) */
    {0x03, 0, 1, 1, 1},      /* SetMemoryAttribute(addr, size, mask, attr) */
    {0x04, 1, 2, 1, 1},      /* MapMemory(dst, src, size): the source */
    {0x06, 0, -1, 0x28, 0},  /* QueryMemory(info out, -, addr) */
    {0x15, 1, 2, 1, 1},      /* CreateTransferMemory(-, addr, size, perm) */
    {0x18, 1, 2, 4, 0},      /* WaitSynchronization(-, handles, count, timeout) */
    {0x1A, 1, -1, 4, 0},     /* ArbitrateLock(owner, addr, tag) */
    {0x1B, 0, -1, 4, 0},     /* ArbitrateUnlock(addr) */
    {0x1C, 0, -1, 4, 0},     /* WaitProcessWideKeyAtomic(addr, key, tag, timeout) */
    {0x1C, 1, -1, 4, 0},
    {0x1D, 0, -1, 4, 0},     /* SignalProcessWideKey(key, count) */
    {0x1F, 1, -1, 12, 0},    /* ConnectToNamedPort(-, name) */
    {0x2B, 0, 1, 1, 0},      /* FlushDataCache(addr, size) */
    {0x33, 0, -1, 0x320, 0}, /* GetThreadContext3(out, thread) */
    {0x34, 0, -1, 4, 0},     /* WaitForAddress(addr, type, value, timeout) */
    {0x35, 0, -1, 4, 0},     /* SignalToAddress(addr, type, value, count) */
    {0x43, 1, 2, 4, 0},      /* ReplyAndReceive(-, handles, count, target, timeout) */
    {0x44, 1, 2, 1, 1},      /* ReplyAndReceiveWithUserBuffer(-, buf, size, handles, count, ...) */
    {0x44, 3, 4, 4, 0},
    {0x4B, 1, 2, 1, 1},      /* CreateCodeMemory(-, addr, size) */
    {0x5D, 1, 2, 1, 0},      /* Flush/Store/InvalidateProcessDataCache(process, addr, size) */
    {0x5E, 1, 2, 1, 0},
    {0x5F, 1, 2, 1, 0},
    {0x65, 1, 2, 8, 0},      /* GetProcessList(-, ids, max) */
    {0x66, 1, 2, 8, 0},      /* GetThreadList(-, ids, max, debug) */
    {0x76, 0, -1, 0x28, 0},  /* QueryProcessMemory(info out, -, process, addr) */
};

static uint32_t g_lazy_fail_logged, g_lazy_missed_logged[0x80];

/* Back all deferred or reclaimed chunks an SVC or IPC buffer names.
   Kernel accesses cannot fault them in. Raw SVCs and atomics only. */
static const O2nGbOps k_gate_gb_ops = {o2n_commit_svc_unmap, o2n_commit_svc_map,
                                       o2n_safe_all_zero};
static uint32_t g_gb_fail_logged;
/* The exception entry uses the same TLS owner token. Hold this only for
   memory queries and map/unmap operations, never across reclaim or IPC. */
uint64_t g_o2n_phys_owner;

/* Never take this while holding pause. Contention does not justify
   reclaim. Bound both a stale owner and a sequence of changing owners. */
static bool phys_lock(uint64_t budget_ns)
{
    uint64_t owner = tls_base(), none = 0;
    if (__atomic_compare_exchange_n(&g_o2n_phys_owner, &none, owner, false,
                                    __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
        return true;
    }
    uint64_t start = armGetSystemTick();
    O2nOwnerWatch watch = {0};
    do {
        uint64_t now = armGetSystemTick();
        uint64_t seq = __atomic_load_n(&g_o2n_phys_progress, __ATOMIC_RELAXED);
        if (o2n_owner_timeout(&watch, owner, none, seq, now, start, armNsToTicks(budget_ns),
                              armNsToTicks(250000000))) {
            o2n_mem_request(O2N_WAIT_LOCK);
            return false;
        }
        o2n_phys_wait(owner, 100000);
        none = 0;
    } while (!__atomic_compare_exchange_n(&g_o2n_phys_owner, &none, owner, false,
                                          __ATOMIC_ACQUIRE, __ATOMIC_RELAXED));
    return true;
}

static void phys_unlock(void)
{
    o2n_phys_released();
}

/* If a live thread loses its last tracked handle we cannot pause it for
   restore. Drain before the close, while the handle is still usable.
   This is rare (normal closes follow a successful join). */
static uint32_t drain_zram(void)
{
    O2nZram *z = &g_o2n_zram;
    if (o2n_lzram_requested() || __atomic_load_n(&g_o2n_commit.zrec, __ATOMIC_ACQUIRE)) {
        uint32_t rc = o2n_lzram_drain();
        if (rc) {
            return rc;
        }
    }
    if (z->arena) {
        uint64_t start = armGetSystemTick();
        for (;;) {
            uint64_t elapsed = armTicksToNs(armGetSystemTick() - start);
            if (elapsed >= 500000000ull || !phys_lock(500000000ull - elapsed)) {
                return O2N_COMMIT_RC_LOCK;
            }
            z->disabled = true;
            uint32_t rc = o2n_zram_materialize(z->base, z->arena - z->base);
            phys_unlock();
            if (!o2n_commit_rc_retry(rc)) {
                return rc;
            }
            /* Let the reader acquire the physical owner and publish data. */
            svcSleepThread(O2N_PHYS_POLL_NS);
        }
    }
    return 0;
}

static bool own_process(uint32_t handle)
{
    uint64_t pid, self;
    return handle == CUR_PROCESS_HANDLE ||
           (R_SUCCEEDED(svcGetProcessId(&pid, handle)) &&
            R_SUCCEEDED(svcGetProcessId(&self, CUR_PROCESS_HANDLE)) && pid == self);
}

/* Pin even before the first eviction. No deferred zero pages are
   committed merely because an NVN pool was declared. */
uint32_t o2n_zram_before_stats(uint64_t addr, uint64_t size, O2nPoolStats *stats, bool pool)
{
    O2nZram *z = &g_o2n_zram;
    if (!z->arena || !size || addr >= z->arena || size > UINT64_MAX - addr ||
        addr + size <= z->base) {
        return 0;
    }
    if (!phys_lock(5000000)) {
        if (stats) {
            stats->failures[O2N_POOL_OWNER]++;
        }
        return O2N_COMMIT_RC_LOCK;
    }
    uint32_t rc = pool && stats ? o2n_zram_materialize_pool(addr, size, stats)
                                : o2n_zram_materialize(addr, size);
    if (!rc && pool) {
        o2n_zram_pin_pool(z, addr, size);
    } else if (!rc) {
        o2n_zram_pin(z, addr, size);
    }
    if (rc && stats) {
        stats->cause = z->last_failure;
        stats->failures[stats->cause]++;
    }
    phys_unlock();
    return rc;
}

/* Materialize compressed chunks for a transient kernel/CPU access without
   permanently pinning them out of ZRAM/SD swap. In-flight SVCs are already
   protected against concurrent reclaim by held_by_svc(). */
static uint32_t zram_materialize_only(uint64_t addr, uint64_t size)
{
    O2nZram *z = &g_o2n_zram;
    if (!z->arena || !size || addr >= z->arena || size > UINT64_MAX - addr ||
        addr + size <= z->base) {
        return 0;
    }
    if (!phys_lock(5000000)) {
        return O2N_COMMIT_RC_LOCK;
    }
    uint32_t rc = o2n_zram_materialize(addr, size);
    phys_unlock();
    return rc;
}

static uint32_t gb_back_locked(uint64_t addr, uint64_t size, O2nGbAttempt *snapshot,
                               bool allow_small_ipc, bool sync_ipc)
{
    uint64_t lo = addr & ~(O2N_GB_CHUNK - 1);
    uint64_t last = (addr + size - 1) | (O2N_GB_CHUNK - 1);
    uint64_t need = o2n_gb_out(&g_o2n_gb, lo, last == UINT64_MAX ? last - lo : last + 1 - lo);
    uint64_t free = 0;
    bool measured = !need || phys_free_sample(&free);
    if (snapshot) {
        snapshot->need = need;
        snapshot->available = free;
    }
    uint32_t rc = O2N_COMMIT_RC_LIMIT;
    bool fits = snapshot || !allow_small_ipc ? o2n_gb_phys_fits(free, need) :
                sync_ipc ? o2n_gb_sync_fits(free, need) : o2n_gb_ipc_fits(free, need);
    if (!measured) {
        rc = O2N_COMMIT_RC_RESTORE;
    } else if (fits) {
        rc = o2n_gb_back(&g_o2n_gb, addr, size, &k_gate_gb_ops);
    }
    if (o2n_gb_back_pressure(rc, need, free)) {
        o2n_mem_request(snapshot ? O2N_WAIT_GPU : O2N_WAIT_MAP);
    } else if (snapshot && o2n_commit_rc_transient(rc)) {
        o2n_gpu_retry_skipped();
    }
    return rc;
}

/* SVCs whose kernel effect outlives the call (aliases, transfer/code memory,
   persistent permissions or attributes) must permanently pin ZRAM chunks. */
static bool svc_needs_pin(uint32_t svc)
{
    return svc == 0x02 || svc == 0x03 || svc == 0x04 || svc == 0x15 || svc == 0x4B;
}

static uint32_t gate_gb_attempt(uint64_t addr, uint64_t size, O2nGbAttempt *snapshot,
                                uint64_t deadline, bool allow_small_ipc)
{
    /* A GPU caller may just have excluded a cold pool. Cross the physical
       owner even with no holes yet: an earlier pack can still publish one. */
    if (!size || size > UINT64_MAX - addr ||
        (!snapshot && !__atomic_load_n(&g_o2n_gb.out, __ATOMIC_RELAXED))) {
        return 0;
    }
    if (!deadline) {
        if (!phys_lock(5000000)) {
            if (snapshot) {
                o2n_gpu_retry_skipped();
            }
            return O2N_COMMIT_RC_LOCK;
        }
    } else {
        uint64_t owner = tls_base(), none = 0;
        while (!__atomic_compare_exchange_n(&g_o2n_phys_owner, &none, owner, false,
                                            __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
            uint64_t now = armGetSystemTick();
            if (none == owner || now >= deadline) {
                uint64_t first = addr & ~(O2N_GB_CHUNK - 1);
                uint64_t end = (addr + size + O2N_GB_CHUNK - 1) & ~(O2N_GB_CHUNK - 1);
                o2n_mem_request(O2N_WAIT_LOCK);
                if (snapshot) {
                    snapshot->need = o2n_gb_out(&g_o2n_gb, first, end - first);
                    snapshot->available = phys_free();
                    o2n_gpu_retry_skipped();
                }
                return O2N_COMMIT_RC_LOCK;
            }
            none = 0;
            uint64_t left = armTicksToNs(deadline - now);
            o2n_phys_wait(owner, left < 100000 ? left : 100000);
        }
    }
    uint32_t rc = gb_back_locked(addr, size, snapshot, allow_small_ipc, false);
    phys_unlock();
    /* NVN retries locally without entering the CPU wait. Wake the
       supervisor for the GPU pressure posted above. */
    if (snapshot && o2n_gb_back_pressure(rc, snapshot->need, snapshot->available) &&
        o2n_commit_oom_wake()) {
        svcSignalToAddress(&g_o2n_commit.oom_want, SignalType_Signal, 0, 1);
    }
    return rc;
}

uint32_t o2n_gate_gb_back(uint64_t addr, uint64_t size)
{
    return gate_gb_attempt(addr, size, NULL, 0, false);
}

uint32_t o2n_gate_gb_attempt(uint64_t addr, uint64_t size, O2nGbAttempt *snapshot,
                             uint64_t deadline)
{
    return gate_gb_attempt(addr, size, snapshot, deadline, false);
}

static bool map_wait(void)
{
    if (o2n_reclaim_release_reserve(0)) {
        return false; /* try again immediately, before requesting a full scan */
    }
    return o2n_commit_oom_wait(&g_o2n_commit);
}

static uint32_t gb_ahead_ex(uint64_t addr, uint64_t size, uint32_t svc, bool pin,
                            bool allow_small_ipc)
{
    if (!size || !__atomic_load_n(&g_o2n_gb.bits, __ATOMIC_ACQUIRE)) {
        return 0;
    }
    /* Reclaim pauses peers and excludes published SVC arguments. The
       giveback bit covers compressed chunks until restore completes.
       An unrelated owner must not block an already resident mutex/key. */
    if (o2n_sync_resident(&g_o2n_gb, svc, addr, size, pin)) {
        return 0;
    }
    if (size > UINT64_MAX - addr) {
        return 0;
    }
    O2nZram *z = &g_o2n_zram;
    bool sync_ipc = allow_small_ipc && o2n_gb_sync_span(svc, pin, addr, size);
    bool overlap = z->arena && addr < z->arena && addr + size > z->base;
    if (!overlap && !__atomic_load_n(&g_o2n_gb.out, __ATOMIC_RELAXED)) {
        return 0;
    }
    uint32_t limit = o2n_commit_tries(&g_o2n_commit, tls_base());
    uint64_t start = armGetSystemTick();
    uint64_t budget = limit * O2N_COMMIT_OOM_WAIT_NS;
    uint32_t rc = O2N_COMMIT_RC_LIMIT;
    bool busy = false;
    uint64_t need = 0, free = 0;
    uint32_t retries = 0;
    for (uint32_t t = 0;; t++) {
        /* One bounded acquisition covers both restore and zero backing.
           A fresh 5 ms watch per retry never sees a 250 ms stale owner. */
        uint64_t elapsed = armTicksToNs(armGetSystemTick() - start);
        if (t && elapsed >= budget) {
            break;
        }
        uint64_t left = elapsed < budget ? budget - elapsed : 0;
        if (!phys_lock(left < 500000000 ? left : 500000000)) {
            busy = true;
            rc = O2N_COMMIT_RC_LOCK;
            break;
        }
        rc = 0;
        O2nZramCard *card = overlap ? z->card : NULL;
        uint32_t seq = card ? __atomic_load_n(&card->result_seq, __ATOMIC_ACQUIRE) : 0;
        if (overlap) {
            bool ipc_small = allow_small_ipc && svc >= 0x21 && svc <= 0x23 &&
                             size <= O2N_GB_IPC_SMALL_MAX;
            rc = o2n_zram_materialize_ex(addr, size, ipc_small || sync_ipc);
            if (!rc && pin) {
                o2n_zram_pin(z, addr, size);
            }
        }
        bool restoring = rc != 0;
        if (!restoring && __atomic_load_n(&g_o2n_gb.out, __ATOMIC_RELAXED)) {
            rc = gb_back_locked(addr, size, NULL, allow_small_ipc, sync_ipc);
        }
        bool reading = card && rc == O2N_COMMIT_RC_CARD;
        if (rc && sync_ipc) {
            uint64_t lo = addr & ~(O2N_GB_CHUNK - 1);
            uint64_t span = (addr - lo + size + O2N_GB_CHUNK - 1) & ~(O2N_GB_CHUNK - 1);
            need = o2n_gb_out(&g_o2n_gb, lo, span);
            free = phys_free();
        }
        phys_unlock();
        if (!o2n_commit_rc_retry(rc) || t >= limit) {
            break;
        }
        retries++;
        if (reading) {
            /* Sample before requesting the read. Publication between unlock
               and wait then yields immediately rather than costing 5 ms. */
            svcWaitForAddress(&card->result_seq, ArbitrationType_WaitIfEqual, (s32)seq,
                              O2N_COMMIT_OOM_WAIT_NS);
        } else if (restoring || o2n_commit_rc_transient(rc)) {
            svcSleepThread(O2N_COMMIT_OOM_WAIT_NS);
        } else {
            (void)map_wait();
        }
    }
    if (rc && take_log_slot(&g_gb_fail_logged, 1)) {
        if (sync_ipc) {
            O2N_ERR("sync IPC backing: need_KiB=%lu free_KiB=%lu retries=%u elapsed_ms=%lu",
                    (unsigned long)(need >> 10), (unsigned long)(free >> 10), retries,
                    (unsigned long)(armTicksToNs(armGetSystemTick() - start) / 1000000));
        }
        O2N_ERR("game memory: backing physical memory in [0x%lx, +0x%lx) before "
                "svc 0x%x failed: 0x%x%s",
                (unsigned long)addr, (unsigned long)size, svc, rc, busy ? " (physical owner busy)" : "");
    }
    return rc;
}

static uint32_t gb_ahead(uint64_t addr, uint64_t size, uint32_t svc)
{
    return gb_ahead_ex(addr, size, svc, true, false);
}

static uint32_t lazy_map_ex(uint64_t addr, uint64_t size, uint32_t svc, bool pin,
                            bool allow_small_ipc)
{
    uint32_t gb_rc = gb_ahead_ex(addr, size, svc, pin, allow_small_ipc);
    if (gb_rc) {
        return gb_rc;
    }
    uint64_t chunk = 0;
    uint32_t rc = o2n_commit_try_range(&g_o2n_commit, addr, size, &chunk);
    /* Out of memory: ask the supervisor for a reclaim pass and try again, as
       the exception entry does (o2n/commit.h). This thread holds its
       in-flight slot, so the pass leaves its arguments alone. */
    uint32_t limit = o2n_commit_tries(&g_o2n_commit, tls_base());
    for (uint32_t t = 0; o2n_commit_rc_retry(rc) && t < limit;) {
        if (o2n_commit_rc_waits(rc)) {
            (void)map_wait();
        } else {
            svcSleepThread(O2N_COMMIT_OOM_WAIT_NS);
        }
        t++;
        rc = o2n_commit_try_range(&g_o2n_commit, addr, size, &chunk);
    }
    if (rc) {
        o2n_commit_note_fail(&g_o2n_commit, chunk, rc);
    }
    if (rc && take_log_slot(&g_lazy_fail_logged, 1)) {
        O2N_ERR("lazy memory: mapping [0x%lx, +0x%lx) before svc 0x%x failed: 0x%x, %lu MiB "
                "mapped",
                (unsigned long)addr, (unsigned long)size, svc, rc,
                (unsigned long)(o2n_commit_bytes(&g_o2n_commit) >> 20));
    }
    return rc;
}

static uint32_t lazy_map(uint64_t addr, uint64_t size, uint32_t svc)
{
    return lazy_map_ex(addr, size, svc, true, false);
}

/* gpu_block_reuse (o2n/blockkeep.h): a GPU block kept over memory the
   kernel is handed in an IPC buffer or a memory SVC goes first (the kernel
   refuses memory a device maps there). Runs on the service thread, with the
   NVN calls' timeout (nvn_priv.h NVN_RPC_MS): a timeout marks presenting
   stuck, and the service thread may be busy for seconds (a GPU map that
   waits for memory). */
#define KEPT_DROP_MS 20000u

static void kept_ahead(uint64_t addr, uint64_t size)
{
    if (o2n_bk_pub_overlap(&g_o2n_bk_pub, addr, size)) {
        uint64_t r[2] = {addr, size};
        (void)o2n_gfx_run(o2n_nvn_kept_drop, r, KEPT_DROP_MS);
    }
}

/* Each SVC's first row in k_lazy_args, plus one; 0: none. */
static uint8_t g_lazy_row[0x80];

static void lazy_args_index(void)
{
    for (size_t k = O2N_ARRAY_SIZE(k_lazy_args); k-- > 0;) {
        g_lazy_row[k_lazy_args[k].svc] = (uint8_t)(k + 1);
    }
}

static uint32_t lazy_args(uint32_t n, const uint64_t *r)
{
    size_t k = n < sizeof(g_lazy_row) ? g_lazy_row[n] : 0;
    if (!k--) {
        return 0;
    }
    for (; k < O2N_ARRAY_SIZE(k_lazy_args) && k_lazy_args[k].svc == n; k++) {
        const LazyArg *a = &k_lazy_args[k];
        uint64_t count = a->size >= 0 ? r[a->size] : 1;
        if (count <= UINT64_MAX / a->unit) {
            if (a->attr) {
                kept_ahead(r[a->addr], count * a->unit);
            }
            bool pin = svc_needs_pin(n);
            uint32_t rc = lazy_map_ex(r[a->addr], count * a->unit, n, false, !pin);
            if (rc) {
                return rc;
            }
        }
    }
    return 0;
}

typedef struct {
    uint32_t svc, rc;
} LazyIpc;

/* A service may keep using memory a request only points at, such as audio
   samples named by address in a small buffer (audout's AppendAudioOutBuffer):
   every heap address in the words of the message or of a buffer of up to
   0x100 bytes leaves out the 256 KiB from its page on. */
#define INFLIGHT_POINTER_SPAN 0x40000u
#define INFLIGHT_SCAN_MAX 0x100u

/* True if v lies in the game's own memory while reclaims give it back
   (own-memory reclaims, o2n/giveback.h own). */
static bool own_inside(uint64_t v)
{
    return __atomic_load_n(&g_o2n_gb.own, __ATOMIC_ACQUIRE) &&
           v - g_o2n_gb.base < g_o2n_gb.size;
}

/* With own-memory reclaims: what reclaims gave back from the 256 KiB at each address
   of the game's own memory in the words of [addr, addr + size) (a small
   buffer or the message) is mapped again first, as the reclaim leaves those
   spans alone while the request is in flight. */
static uint32_t own_pointers(uint64_t addr, uint64_t size, uint32_t svc)
{
    if (!__atomic_load_n(&g_o2n_gb.own, __ATOMIC_ACQUIRE) || !size ||
        size > INFLIGHT_SCAN_MAX || (addr & 7) || !o2n_gate_readable(addr, size)) {
        return 0;
    }
    for (uint64_t p = addr; p + 8 <= addr + size; p += 8) {
        uint64_t v = o2n_rd64((const void *)(uintptr_t)p);
        if (own_inside(v)) {
            uint32_t rc = gb_ahead_ex(v & ~0xFFFull, INFLIGHT_POINTER_SPAN, svc, true, true);
            if (rc) {
                return rc;
            }
        }
    }
    return 0;
}

static void lazy_ipc_range(void *ctx, uint64_t addr, uint64_t size)
{
    LazyIpc *ipc = ctx;
    if (!ipc->rc) {
        kept_ahead(addr, size);
        /* Horizon maps IPC A/B/C/X buffers into the server only for the
           synchronous request; held_by_svc() protects them while in flight. */
        ipc->rc = lazy_map_ex(addr, size, ipc->svc, false, true);
    }
    if (!ipc->rc) {
        ipc->rc = own_pointers(addr, size, ipc->svc);
    }
}

/* A request's message when it is a user buffer. */
/* The buffers an IPC request names (X, A, B, W, C), and the message itself
   when it is a user buffer. */
static uint32_t runtime_send(void *ctx, uint32_t handle, void *msg, size_t cap);

static uint32_t lazy_ipc(uint32_t handle, uint32_t svc, const void *msg, size_t cap, bool user_buffer)
{
    LazyIpc ctx = {.svc = svc};
    if (user_buffer) {
        kept_ahead((uint64_t)(uintptr_t)msg, cap);
        ctx.rc = lazy_map_ex((uint64_t)(uintptr_t)msg, cap, svc, false, true);
        if (ctx.rc) {
            return ctx.rc;
        }
        if (!cap || !o2n_gate_readable((uint64_t)(uintptr_t)msg, cap)) {
            return RC_INVALID_CURRENT_MEMORY;
        }
    }
    if (handle && msg && cap) {
        (void)o2n_ipc_clip_file_read(handle, (void *)msg, cap, runtime_send, &svc);
    }
    if (o2n_ipc_buffers(msg, cap, lazy_ipc_range, &ctx) < 0 && g_o2n_zram.map) {
        return RC_INVALID_CURRENT_MEMORY;
    }
    if (!ctx.rc) {
        ctx.rc = own_pointers((uint64_t)(uintptr_t)msg, cap < INFLIGHT_SCAN_MAX ? cap : INFLIGHT_SCAN_MAX,
                     svc);
    }
    return ctx.rc;
}

#endif

/* --- SVCs in flight, for memory reclaims ----------------------------------
   Each game thread's SVC while the thread is in the gate: its number and
   arguments. A reclaim pass (src/runtime/reclaim.c) pauses the game's
   threads and leaves out the memory these name: what the kernel may still
   read or write for a thread blocked in an SVC (IPC buffers, the mutex word
   of a condition variable wait), and what the gate mapped for an SVC the
   thread has not entered yet. RAM compression (src/runtime/zram.c) looks at
   them while the threads run.
   A thread keeps its slot from its first SVC to its ExitThread, so only the
   first one searches for a slot and writes to memory other threads write.
   The counts of its SVCs are in its slot for the same reason: a game makes
   thousands a frame on every core. */
#define INFLIGHT_MSG 0x100u
#define INFLIGHT_NUMS 0x80u

typedef struct {
    uint64_t owner; /* the thread's TLS address; 0: free */
    uint32_t ipc_active;
    uint32_t ready; /* the thread is in the gate: svc, r and msg are written */
    uint32_t svc;
    uint64_t r[8];
    /* SVCs made with this slot, all and by number (count): written by its
       owner only, kept for the next owner. */
    uint64_t calls;
    uint32_t count[INFLIGHT_NUMS];
    uint32_t listed; /* in g_inflight_list */
    /* SendSyncRequest: the message as the game sent it. A request the runtime
       answers itself may send its own requests from the same TLS meanwhile
       (a RomFS file opened at its first read, then read into the game's
       buffer), and the TLS then no longer names the game's buffers. */
    uint8_t msg[INFLIGHT_MSG] __attribute__((aligned(16)));
} __attribute__((aligned(64))) Inflight;

static Inflight g_inflight[O2N_GATE_MAX_THREADS];
/* The slots any thread has had so far (index + 1; 0: being added), for the
   counts: most are never used. */
static uint8_t g_inflight_list[O2N_GATE_MAX_THREADS];
static uint32_t g_inflight_listed;
#ifndef O2N_THREAD_TEST
static uint32_t g_inflight_unknown; /* threads in the gate without a slot */
static uint32_t g_inflight_why;     /* O2N_GATE_REFUSED_*: the last false return */

/* Each diagnostic slot has the same exclusive writer as its inflight
   entry. Readers never follow an IPC or guest pointer. */
typedef struct {
    uint64_t sequence, tls, start, elapsed;
    uint32_t svc, result, active;
} GateWait;
static GateWait g_waits[O2N_GATE_MAX_THREADS];

void o2n_gate_wait_snapshot(char *out, size_t size)
{
    uint64_t now = armGetSystemTick();
    size_t pos = 0;
    out[0] = 0;
    for (unsigned i = 0; i < O2N_GATE_MAX_THREADS && pos + 160 < size; i++) {
        GateWait *w = &g_waits[i];
#define LOAD(field) __atomic_load_n(&w->field, __ATOMIC_ACQUIRE)
        uint64_t seq = LOAD(sequence), tls = LOAD(tls), start = LOAD(start), elapsed = LOAD(elapsed);
        unsigned svc = LOAD(svc), active = LOAD(active), result = LOAD(result);
        if (!seq || (seq & 1) || seq != LOAD(sequence) || now < start ||
            (!active && armTicksToNs(now - start) > 2000000000ull)) {
            continue;
        }
#undef LOAD
        uint64_t us = armTicksToNs(active ? now - start : elapsed) / 1000;
        pos += o2n_snprintf(out + pos, size - pos,
            "gate tls=%lx seq=%lu svc=%x %s %s_us=%lu x0=%x\n", (unsigned long)tls,
            (unsigned long)seq, svc, o2n_gate_svc_name(svc), active ? "inflight" : "returned",
            (unsigned long)us, result);
    }
}
#endif

static uint32_t inflight_first(uint64_t tls)
{
    return (uint32_t)(tls >> 9) % O2N_GATE_MAX_THREADS;
}

/* The slot of the thread with that TLS address, which may lie behind one that
   was freed since, else a free one, taken for it; NULL without any. */
static __attribute__((noinline)) Inflight *inflight_slot(uint64_t tls)
{
    const uint32_t start = inflight_first(tls);
    for (uint32_t k = 0; k < O2N_GATE_MAX_THREADS; k++) {
        Inflight *e = &g_inflight[(start + k) % O2N_GATE_MAX_THREADS];
        if (__atomic_load_n(&e->owner, __ATOMIC_RELAXED) == tls) {
            return e;
        }
    }
    for (uint32_t k = 0; k < O2N_GATE_MAX_THREADS; k++) {
        Inflight *e = &g_inflight[(start + k) % O2N_GATE_MAX_THREADS];
        uint64_t zero = 0;
        if (__atomic_load_n(&e->owner, __ATOMIC_RELAXED) == 0 &&
            __atomic_compare_exchange_n(&e->owner, &zero, tls, false, __ATOMIC_ACQ_REL,
                                        __ATOMIC_RELAXED)) {
            if (!e->listed) {
                e->listed = 1;
                uint32_t at = __atomic_fetch_add(&g_inflight_listed, 1, __ATOMIC_RELAXED);
                __atomic_store_n(&g_inflight_list[at], (uint8_t)(e - g_inflight + 1),
                                 __ATOMIC_RELAXED);
            }
            return e;
        }
    }
    return NULL;
}

static void inflight_reset(void)
{
    o2n_memset(g_inflight, 0, sizeof(g_inflight));
    o2n_memset(g_inflight_list, 0, sizeof(g_inflight_list));
    g_inflight_listed = 0;
}

/* Before the thread ends: the next thread with its TLS address is another. */
static void inflight_forget(uint64_t tls)
{
    for (uint32_t k = 0; k < O2N_GATE_MAX_THREADS; k++) {
        if (__atomic_load_n(&g_inflight[k].owner, __ATOMIC_RELAXED) == tls) {
            __atomic_store_n(&g_inflight[k].owner, 0, __ATOMIC_RELEASE);
        }
    }
}

#ifndef O2N_THREAD_TEST
static Inflight *inflight_claim(uint32_t n, const uint64_t *r)
{
    const uint64_t tls = (uint64_t)(uintptr_t)armGetTls();
    Inflight *e = &g_inflight[inflight_first(tls)];
    if (__atomic_load_n(&e->owner, __ATOMIC_RELAXED) != tls) {
        e = inflight_slot(tls);
    }
    /* In use: an SVC made inside another one, whose arguments must stay. */
    if (!e || e->ready) {
        __atomic_fetch_add(&g_inflight_unknown, 1, __ATOMIC_ACQ_REL);
        return NULL;
    }
    __atomic_store_n(&e->ipc_active, 0, __ATOMIC_RELAXED);
    e->svc = n;
    o2n_memcpy(e->r, r, sizeof(e->r));
    if (n == 0x21) {
        o2n_memcpy(e->msg, (const void *)(uintptr_t)tls, sizeof(e->msg));
    }
    /* Before the reads of what is mapped (RAM compression marks a chunk it
       takes, then looks here), so not a relaxed store. */
    __atomic_store_n(&e->ready, 1, __ATOMIC_RELEASE);
    return e;
}

static void inflight_release(Inflight *e)
{
    if (!e) {
        __atomic_fetch_sub(&g_inflight_unknown, 1, __ATOMIC_ACQ_REL);
        return;
    }
    __atomic_store_n(&e->ready, 0, __ATOMIC_RELEASE);
}
#endif

/* Counts SVC n: in the thread's slot, else (no slot, a number the Switch 1
   does not have) in the counters all threads share. */
static void svc_count(Inflight *e, uint32_t n)
{
    if (e && n < INFLIGHT_NUMS) {
        __atomic_store_n(&e->calls, e->calls + 1, __ATOMIC_RELAXED);
        __atomic_store_n(&e->count[n], e->count[n] + 1, __ATOMIC_RELAXED);
        return;
    }
    __atomic_fetch_add(&g_o2n_gate_stats.svc_calls, 1, __ATOMIC_RELAXED);
    if (n < 0x100) {
        __atomic_fetch_add(&g_o2n_gate_stats.svc_by_num[n], 1, __ATOMIC_RELAXED);
    }
}

uint64_t o2n_gate_svc_counts(const uint8_t *nums, uint32_t k, uint64_t *out)
{
    uint64_t all = __atomic_load_n(&g_o2n_gate_stats.svc_calls, __ATOMIC_RELAXED);
    for (uint32_t i = 0; i < k; i++) {
        out[i] = __atomic_load_n(&g_o2n_gate_stats.svc_by_num[nums[i]], __ATOMIC_RELAXED);
    }
    uint32_t top = __atomic_load_n(&g_inflight_listed, __ATOMIC_RELAXED);
    for (uint32_t l = 0; l < top && l < O2N_GATE_MAX_THREADS; l++) {
        uint32_t at = __atomic_load_n(&g_inflight_list[l], __ATOMIC_RELAXED);
        if (!at) {
            continue;
        }
        const Inflight *e = &g_inflight[at - 1];
        all += __atomic_load_n(&e->calls, __ATOMIC_RELAXED);
        for (uint32_t i = 0; i < k; i++) {
            if (nums[i] < INFLIGHT_NUMS) {
                out[i] += __atomic_load_n(&e->count[nums[i]], __ATOMIC_RELAXED);
            }
        }
    }
    return all;
}

uint64_t o2n_gate_svc_all(uint64_t by[0x100])
{
    uint8_t nums[0x100];
    for (uint32_t n = 0; n < 0x100; n++) {
        nums[n] = (uint8_t)n;
    }
    return o2n_gate_svc_counts(nums, 0x100, by);
}

#ifndef O2N_THREAD_TEST
typedef struct {
    O2nGateRangeFn fn;
    void *ctx;
    bool ok;
} InflightWalk;

/* Who the walk is reporting (o2n_gate_inflight_namer). */
static O2nGateNamer g_namer;

static void inflight_pointers(InflightWalk *w, uint64_t addr, uint64_t size)
{
    if (!size || size > INFLIGHT_SCAN_MAX || (addr & 7) || !o2n_gate_readable(addr, size)) {
        return;
    }
    for (uint64_t p = addr; p + 8 <= addr + size; p += 8) {
        uint64_t v = o2n_rd64((const void *)(uintptr_t)p);
        if (o2n_commit_inside(&g_o2n_commit, v) || own_inside(v)) {
            g_namer.kind = O2N_GATE_NAMED_PTR;
            w->fn(w->ctx, v & ~0xFFFull, INFLIGHT_POINTER_SPAN);
        }
    }
}

static void inflight_buffer(void *ctx, uint64_t addr, uint64_t size)
{
    InflightWalk *w = ctx;
    g_namer.kind = O2N_GATE_NAMED_BUF;
    w->fn(w->ctx, addr, size);
    inflight_pointers(w, addr, size);
}

void o2n_gate_inflight_namer(O2nGateNamer *out)
{
    *out = g_namer;
}

void o2n_gate_inflight_slots(uint32_t *taken, uint32_t *without)
{
    uint32_t n = 0;
    for (uint32_t i = 0; i < O2N_GATE_MAX_THREADS; i++) {
        n += __atomic_load_n(&g_inflight[i].ready, __ATOMIC_RELAXED) != 0;
    }
    *taken = n;
    *without = __atomic_load_n(&g_inflight_unknown, __ATOMIC_RELAXED);
}

/* The buffers of an IPC message and the pointers in it; false if it cannot
   be read (a user buffer the kernel holds during the request). */
static bool inflight_ipc(InflightWalk *w, const Inflight *e, uint64_t msg, uint64_t cap)
{
    if (e->svc == 0x21) {
        msg = (uint64_t)(uintptr_t)e->msg;
    }
    if (!cap || cap > 0x10000 || (e->svc != 0x21 && !o2n_gate_readable(msg, cap))) {
        /* Before the gate backs the buffer, no IPC can be using its
           descriptors. The reclaim still excludes the buffer itself. */
        return !__atomic_load_n(&e->ipc_active, __ATOMIC_ACQUIRE);
    }
    if (o2n_ipc_buffers((const void *)(uintptr_t)msg, (size_t)cap, inflight_buffer, w) < 0) {
        return false;
    }
    inflight_pointers(w, msg, cap < INFLIGHT_SCAN_MAX ? cap : INFLIGHT_SCAN_MAX);
    return true;
}

/* Memory a runtime thread is about to hand to the kernel (ldr:ro's image and
   bss): kept from reclaims like an SVC's arguments. */
static struct {
    uint64_t addr, size;
} g_held[2];

void o2n_gate_hold(uint64_t a, uint64_t a_size, uint64_t b, uint64_t b_size)
{
    __atomic_store_n(&g_held[0].size, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_held[1].size, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_held[0].addr, a, __ATOMIC_RELAXED);
    __atomic_store_n(&g_held[1].addr, b, __ATOMIC_RELAXED);
    __atomic_store_n(&g_held[0].size, a_size, __ATOMIC_RELEASE);
    __atomic_store_n(&g_held[1].size, b_size, __ATOMIC_RELEASE);
}

uint32_t o2n_gate_commit(uint64_t addr, uint64_t size)
{
    return g_o2n_gate.lazy ? lazy_map(addr, size, 0) : gb_ahead(addr, size, 0);
}

uint32_t o2n_gate_commit_transient(uint64_t addr, uint64_t size)
{
    return g_o2n_gate.lazy ? lazy_map_ex(addr, size, 0, false, true)
                           : gb_ahead_ex(addr, size, 0, false, true);
}

uint32_t o2n_gate_inflight_why(void)
{
    return __atomic_load_n(&g_inflight_why, __ATOMIC_ACQUIRE);
}

bool o2n_gate_inflight(O2nGateRangeFn fn, void *ctx)
{
    uint32_t why = 0;
    if (__atomic_load_n(&g_inflight_unknown, __ATOMIC_ACQUIRE)) {
        why |= O2N_GATE_REFUSED_NO_SLOT;
    }
    if (__atomic_load_n(&g_threads_full, __ATOMIC_ACQUIRE)) {
        why |= O2N_GATE_REFUSED_THREADS;
    }
    if (why) {
        __atomic_store_n(&g_inflight_why, why, __ATOMIC_RELEASE);
        return false;
    }
    g_namer = (O2nGateNamer){0, O2N_GATE_NAMED_HOLD, 0};
    for (uint32_t k = 0; k < 2; k++) {
        uint64_t size = __atomic_load_n(&g_held[k].size, __ATOMIC_ACQUIRE);
        if (size) {
            fn(ctx, __atomic_load_n(&g_held[k].addr, __ATOMIC_RELAXED), size);
        }
    }
    InflightWalk w = {fn, ctx, true};
    for (uint32_t i = 0; i < O2N_GATE_MAX_THREADS; i++) {
        const Inflight *e = &g_inflight[i];
        uint64_t owner = __atomic_load_n(&e->owner, __ATOMIC_ACQUIRE);
        if (!owner || !__atomic_load_n(&e->ready, __ATOMIC_ACQUIRE)) {
            continue; /* paused before its arguments were written: nothing mapped yet */
        }
        uint32_t n = e->svc;
        const uint64_t *r = e->r;
        g_namer = (O2nGateNamer){n, O2N_GATE_NAMED_ARG, owner};
        for (size_t k = 0; k < O2N_ARRAY_SIZE(k_lazy_args); k++) {
            const LazyArg *a = &k_lazy_args[k];
            if (a->svc == n) {
                g_namer.kind = O2N_GATE_NAMED_ARG;
                fn(ctx, r[a->addr], a->size >= 0 ? r[a->size] * a->unit : a->unit);
            }
        }
        switch (n) {
        case 0x21: /* SendSyncRequest: the message is in the thread's TLS */
        case 0x43: /* ReplyAndReceive */
            w.ok &= inflight_ipc(&w, e, owner, 0x100);
            break;
        case 0x22: /* SendSyncRequestWithUserBuffer(buf, size, handle) */
            g_namer.kind = O2N_GATE_NAMED_MSG;
            fn(ctx, r[0], r[1]);
            w.ok &= inflight_ipc(&w, e, r[0], r[1]);
            break;
        case 0x23: /* SendAsyncRequestWithUserBuffer(-, buf, size, handle) */
        case 0x44: /* ReplyAndReceiveWithUserBuffer(-, buf, size, ...) */
            g_namer.kind = O2N_GATE_NAMED_MSG;
            fn(ctx, r[1], r[2]);
            w.ok &= inflight_ipc(&w, e, r[1], r[2]);
            break;
        case 0x2C: /* MapPhysicalMemory(addr, size) */
        case 0x2D: /* UnmapPhysicalMemory(addr, size) */
            /* Hold the range through phys_call's giveback bookkeeping.
               k_lazy_args would map it ahead of the SVC. */
            fn(ctx, r[0], r[1]);
            break;
        case 0x74: /* MapProcessMemory(dst, process, src, size) */
        case 0x77: /* MapProcessCodeMemory(process, dst, src, size) */
            fn(ctx, r[2], r[3]);
            break;
        default:
            break;
        }
    }
    if (!w.ok) {
        __atomic_store_n(&g_inflight_why, O2N_GATE_REFUSED_IPC, __ATOMIC_RELEASE);
    }
    return w.ok;
}

static uint64_t gate_tick(void)
{
    return armGetSystemTick();
}

/* Only touch aligned words in the lazy heap after lazy_args has restored
   their pages. The in-flight SVC keeps reclaim away until dispatch returns. */
static uint32_t *fast_word(uint64_t addr)
{
    return !(addr & 3) && g_o2n_gate.lazy && o2n_commit_mapped(&g_o2n_commit, addr)
               ? (uint32_t *)(uintptr_t)addr : NULL;
}

/* game.ini lock_spin: svcArbitrateLock(owner, addr, tag) in r. True when the
   lock word stopped reading owner | wait bit within O2N_LOCK_SPIN_NS; then
   the call is answered with success, as the kernel answers it when it finds
   the word changed, and the SDK's lock loop tries again (o2n/lockspin.h).
   The game's SDK has just written the word, so it is mapped and readable. */
static bool lock_spin(uint64_t *r)
{
    uint64_t addr = r[1];
    if (addr & 3) {
        return false; /* the kernel answers a word that is not aligned */
    }
    static uint64_t limit;
    if (!limit) {
        limit = armNsToTicks(O2N_LOCK_SPIN_NS);
    }
    uint64_t spent = 0;
    uint32_t seen = 0;
    bool changed = o2n_lock_spin((const volatile uint32_t *)(uintptr_t)addr,
                                 (uint32_t)r[0] | O2N_LOCK_WAIT_BIT, limit, gate_tick, &spent,
                                 &seen);
    __atomic_fetch_add(&g_o2n_gate_stats.lock_spins, 1, __ATOMIC_RELAXED);
    __atomic_fetch_add(&g_o2n_gate_stats.lock_spin_ticks, spent, __ATOMIC_RELAXED);
    if (changed) {
        /* Freed (0), or another owner: the kernel handed the lock to a
           thread that waits there, or a thread took it in between. */
        __atomic_fetch_add(seen ? &g_o2n_gate_stats.lock_spin_moved
                                : &g_o2n_gate_stats.lock_spin_freed,
                           1, __ATOMIC_RELAXED);
        r[0] = 0;
    }
    return changed;
}

/* An SVC failed with a memory result while an argument points at an unmapped
   heap chunk: a row is missing above. Logged once per SVC. */
static void lazy_check(uint32_t n, const uint64_t *in, const uint64_t *out)
{
    uint32_t rc = (uint32_t)out[0];
    if (rc != 0xD401 && rc != 0xCC01 && rc != 0xE601 && rc != 0xDC01 && rc != 0x20401) {
        return; /* InvalidCurrentMemory, InvalidAddress, InvalidPointer,
                   InvalidMemoryRegion, ReceiveListBroken */
    }
    for (int k = 0; k < 6; k++) {
        if (own_inside(in[k]) && o2n_gb_is_out(&g_o2n_gb, in[k])) {
            if (n < 0x80 && take_log_slot(&g_lazy_missed_logged[n], 1)) {
                O2N_ERR("game memory: svc 0x%x (%s) failed with 0x%x and x%d = 0x%lx is in a chunk "
                        "own-memory reclaims gave back; nothing mapped it before the call",
                        n, svc_name(n), rc, k, (unsigned long)in[k]);
            }
            return;
        }
        if (o2n_commit_inside(&g_o2n_commit, in[k]) && !o2n_commit_mapped(&g_o2n_commit, in[k])) {
            if (n < 0x80 && take_log_slot(&g_lazy_missed_logged[n], 1)) {
                O2N_ERR("lazy memory: svc 0x%x (%s) failed with 0x%x and x%d = 0x%lx is an "
                        "unmapped heap chunk; nothing mapped it before the call",
                        n, svc_name(n), rc, k, (unsigned long)in[k]);
            }
            return;
        }
    }
}

/* --- the game's own physical memory (o2n/gate.h O2nGatePhys) ------------ */

O2nGatePhys g_o2n_gate_phys = {.budget.min_free = UINT64_MAX};
static uint32_t g_phys_fail_logged, g_phys_big_logged, g_phys_oom_logged;
#define PHYS_BIG_MAP (32ull << 20) /* maps this large are logged, the first ones */
#define PHYS_BIG_LOGGED 24u
#define PHYS_TRACE_MIN (64ull << 20)
static const uint32_t k_phys_marks_mib[] = {3584, 4096, 6144};
#define PHYS_MARK_COUNT (sizeof(k_phys_marks_mib) / sizeof(k_phys_marks_mib[0]))
#define PHYS_FAIL_LOGGED 8u /* then every 64th failure */

/* Snapshot of the kernel and logical mappings in a physical SVC range. */
typedef struct {
    uint64_t resident, out;
    bool known;
} PhysView;

uint32_t o2n_gate_phys_query(uint64_t addr, uint64_t *end, bool *resident)
{
    MemoryInfo mi;
    uint32_t pi;
    uint32_t rc = svcQueryMemory(&mi, &pi, addr);
    if (rc) {
        return rc;
    }
    if (mi.addr > addr || mi.size > UINT64_MAX - mi.addr || mi.addr + mi.size <= addr ||
        ((mi.addr | mi.size) & (O2N_COMMIT_PAGE - 1)) ||
        (mi.type != MemType_Heap && mi.type != MemType_Unmapped)) {
        return RC_INVALID_CURRENT_MEMORY;
    }
    *end = mi.addr + mi.size;
    *resident = mi.type == MemType_Heap;
    return 0;
}

/* Use the same lifetime and sparse teardown as guest physical maps, without
   charging the guest or deferring the probe's initial backing. Release the
   owner before NVN takes the pool epoch or tries to give pages back. */
uint32_t o2n_gate_gb_probe(uint64_t addr, uint64_t size, bool map)
{
    if (!phys_lock(500000000)) {
        return O2N_COMMIT_RC_LOCK;
    }
    uint32_t rc;
    if (map) {
        rc = o2n_commit_svc_map(addr, size);
        if (!rc) {
            o2n_phys_mapped(g_o2n_gb.life, addr, size, size);
        }
    } else {
        rc = o2n_gb_phys_unmap(&g_o2n_gb, &g_o2n_gb_keep, addr, size,
                               &k_gate_gb_ops, o2n_gate_phys_query).rc;
    }
    phys_unlock();
    return rc;
}

static PhysView phys_view(uint64_t addr, uint64_t size)
{
    PhysView v = {0};
    const uint64_t end = addr + size;
    for (uint64_t at = addr; at < end;) {
        MemoryInfo mi;
        uint32_t pi;
        if (R_FAILED(svcQueryMemory(&mi, &pi, at)) || mi.addr > at ||
            mi.addr + mi.size <= at) {
            return v;
        }
        uint64_t hi = mi.addr + mi.size < end ? mi.addr + mi.size : end;
        if (mi.type == MemType_Unmapped) {
            v.out += o2n_gb_coverage(&g_o2n_gb, at, hi - at);
        } else {
            v.resident += hi - at;
        }
        at = hi;
    }
    v.known = true;
    return v;
}

/* CreateThread (0x08) or CreateTransferMemory (0x15) with arguments args (r
   holds a copy). Both count against limits of the whole process, which boot
   raises (O2N_GATE_THREAD_LIMIT). The SDK takes the kernel's LimitReached for
   a program error and stops the game at once (its result 0x1a03); after an
   OutOfResource it tries a thread again and then tells its caller. So a call
   that meets the limit waits up to LIMIT_WAIT_NS for another thread or
   transfer memory to go, and is then answered OutOfResource. After a wait in
   vain the next calls of that kind get the answer at once for LIMIT_VAIN_NS. */
#define LIMIT_WAIT_NS 3000000000ull
#define LIMIT_VAIN_NS 10000000000ull
#define LIMIT_STEP_NS 10000000ull
#define LIMIT_LOGGED 16u
O2nGateLimits g_o2n_gate_limits;
static uint64_t g_limit_vain_at[2]; /* by kind: tick of the last wait in vain, 0: none */
static uint32_t g_limit_logged;

/* Inflight protects preparation. Hold the physical owner only around one
   memory operation and its successful pin, never across a retry sleep. */
static void invoke_memory_svc(uint32_t n, const uint64_t *args, uint64_t *r)
{
    O2nZram *z = &g_o2n_zram;
    if (g_o2n_gate.lazy && z->arena && svc_needs_pin(n)) {
        for (size_t k = 0; k < O2N_ARRAY_SIZE(k_lazy_args); k++) {
            const LazyArg *a = &k_lazy_args[k];
            if (a->svc != n) {
                continue;
            }
            /* All persistent SVCs name one byte range. */
            uint64_t addr = args[a->addr], size = args[a->size];
            if (!size || addr >= z->arena || size > UINT64_MAX - addr || addr + size <= z->base) {
                break;
            }
            if (!phys_lock(5000000)) {
                r[0] = O2N_COMMIT_RC_LOCK;
                return;
            }
            o2n_svc_invoke(r, n);
            if (!(uint32_t)r[0]) {
                o2n_zram_pin(z, addr, size);
            }
            phys_unlock();
            return;
        }
    }
    o2n_svc_invoke(r, n);
}

static void limited_call(uint32_t n, const uint64_t *args, uint64_t *r)
{
    invoke_memory_svc(n, args, r);
    if ((uint32_t)r[0] != O2N_COMMIT_RC_LIMIT) {
        return;
    }
    const uint64_t t0 = armGetSystemTick();
    uint64_t *const vain_at = &g_limit_vain_at[n == 0x15];
    const uint64_t vain = __atomic_load_n(vain_at, __ATOMIC_RELAXED);
    const bool wait = !vain || armTicksToNs(t0 - vain) >= LIMIT_VAIN_NS;
    uint64_t ns = 0;
    while (wait && ns < LIMIT_WAIT_NS &&
           ((uint32_t)r[0] == O2N_COMMIT_RC_LIMIT || (uint32_t)r[0] == O2N_COMMIT_RC_LOCK)) {
        svcSleepThread((s64)LIMIT_STEP_NS);
        for (int i = 0; i < 8; i++) {
            r[i] = args[i];
        }
        invoke_memory_svc(n, args, r);
        ns = armTicksToNs(armGetSystemTick() - t0);
    }
    const bool refused = (uint32_t)r[0] == O2N_COMMIT_RC_LIMIT;
    if ((uint32_t)r[0] && !refused) {
        return;
    }
    __atomic_add_fetch(refused ? &g_o2n_gate_limits.refused : &g_o2n_gate_limits.waited, 1,
                       __ATOMIC_RELAXED);
    if (refused) {
        if (wait) {
            __atomic_store_n(vain_at, armGetSystemTick(), __ATOMIC_RELAXED);
        }
        r[0] = RC_OUT_OF_RESOURCE;
    }
    if (__atomic_fetch_add(&g_limit_logged, 1, __ATOMIC_RELAXED) < LIMIT_LOGGED) {
        O2N_ERR("limits: the process has as many %s as the kernel allows it; %s after %lu ms",
                n == 0x08 ? "threads" : "transfer memories",
                refused ? "the game is told so" : "one went and the game got its own",
                (unsigned long)(ns / 1000000ull));
    }
}

static bool phys_free_sample(uint64_t *free)
{
    uint64_t total, used;
    if (svcGetInfo(&total, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0) ||
        svcGetInfo(&used, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0) ||
        !total || used > total) {
        return false;
    }
    *free = total - used;
    return true;
}

static uint64_t phys_free(void)
{
    uint64_t free = 0;
    phys_free_sample(&free);
    return free;
}

typedef struct {
    uint64_t changed, deferred;
    uint64_t unbacked, available, admission_need, admission_free;
    bool lazy_edges, sparse;
    uint32_t crossings;
    uint32_t undo_rc;
    bool retry_restore;
} PhysChange;

static uint32_t phys_attempt(uint32_t n, const uint64_t *in, PhysChange *change)
{
    const uint64_t addr = in[0], size = in[1], end = addr + size;
    const uint64_t mask = O2N_GB_CHUNK - 1;
    uint64_t alias = 0, alias_size = 0;
    uint32_t alias_rc = svcGetInfo(&alias, InfoType_AliasRegionAddress, CUR_PROCESS_HANDLE, 0);
    if (!alias_rc) {
        alias_rc = svcGetInfo(&alias_size, InfoType_AliasRegionSize, CUR_PROCESS_HANDLE, 0);
    }
    const bool have_alias = !alias_rc;
    const bool aligned_addr = !(addr & (O2N_COMMIT_PAGE - 1));
    const bool valid_size = size && !(size & (O2N_COMMIT_PAGE - 1));
    const bool valid_region = end > addr && (!have_alias ||
        (addr >= alias && addr - alias < alias_size && size <= alias_size - (addr - alias)));
    if (g_o2n_gate.lazy && g_o2n_gate.lazy_b != g_o2n_gate.lazy_base &&
        addr < g_o2n_gate.lazy_b + g_o2n_gate.lazy_cap && end > g_o2n_gate.lazy_b) {
        return RC_INVALID_MEMORY_REGION;
    }
    if (g_o2n_zram.arena && addr < g_o2n_gate.lazy_side && end > g_o2n_zram.arena) {
        return RC_INVALID_MEMORY_REGION;
    }
    if (n == 0x2D) {
        if (!aligned_addr) {
            return KERNELRESULT(InvalidAddress);
        }
        if (!valid_size) {
            return KERNELRESULT(InvalidSize);
        }
        if (!valid_region) {
            return RC_INVALID_MEMORY_REGION;
        }
        if (alias_rc) {
            return alias_rc;
        }
        O2nGbUnmapResult result = o2n_gb_phys_unmap(&g_o2n_gb, &g_o2n_gb_keep, addr, size,
                                                   &k_gate_gb_ops, o2n_gate_phys_query);
        change->changed = result.removed;
        return result.rc;
    }
    if (!aligned_addr || !valid_size || !valid_region) {
        /* Let the kernel return its normal argument validation result. */
        return o2n_commit_svc_map(addr, size);
    }

    PhysView v = phys_view(addr, size);
    if (!v.known) {
        return O2N_COMMIT_RC_RESTORE;
    }
    uint64_t side = g_o2n_gate.lazy_side ? g_o2n_gate.lazy_side : g_o2n_gate.lazy_b;
    O2nGbLazyMap plan;
    uint64_t need;
    uint32_t rc;
    if (have_alias && !v.resident && v.out == size) {
        return 0; /* Every requested page is already logically mapped. */
    }
    uint64_t free;
    if (!phys_free_sample(&free)) {
        return O2N_COMMIT_RC_RESTORE;
    }
    /* A short head or tail can be the only admission cost of a large
       request. Defer fresh pages too when paying it would eat the reserve.
       Never reinterpret compressed or already resident pages as zeros. */
    if (have_alias && !v.resident && !v.out && end <= side &&
        o2n_gb_defer_fresh(&g_o2n_gb, addr, size, free)) {
        change->sparse = true;
        change->admission_free = free;
        change->deferred = size;
        need = 0;
        rc = 0;
    } else if (have_alias && !v.resident && end <= side &&
        o2n_gb_lazy_plan(&g_o2n_gb, addr, size,
                         size >= O2N_GB_LAZY_MIN ? UINT64_MAX : free, &plan)) {
        /* Plan large maps independently of current headroom. If only the
           edges are short, report those instead of an eager full-map need. */
        change->lazy_edges = true;
        change->admission_need = plan.head + plan.tail;
        if (o2n_zram_trim_for_map(&g_o2n_zram, free, change->admission_need) &&
            !phys_free_sample(&free)) {
            return O2N_COMMIT_RC_RESTORE;
        }
        change->admission_free = free;
        if (!o2n_gb_phys_fits(free, change->admission_need)) {
            return O2N_COMMIT_RC_LIMIT;
        }
        need = plan.head + plan.tail;
        rc = o2n_gb_apply_lazy(&g_o2n_gb, &plan, &k_gate_gb_ops,
                               &change->deferred, &change->undo_rc);
    } else {
        /* Preserve the granularity of the out bitmap. If an eager map hits
           part of an out chunk, back the rest too in the same kernel call. */
        uint64_t lo = o2n_gb_full_out(&g_o2n_gb, addr) ? addr & ~mask : addr;
        uint64_t hi = (end & mask) && o2n_gb_full_out(&g_o2n_gb, end - 1)
                          ? (end | mask) + 1 : end;
        need = hi - lo - v.resident;
        if (o2n_zram_trim_for_map(&g_o2n_zram, free, need) && !phys_free_sample(&free)) {
            return O2N_COMMIT_RC_RESTORE;
        }
        change->admission_free = free;
        change->admission_need = need;
        if (!o2n_gb_phys_fits(free, need)) {
            return O2N_COMMIT_RC_LIMIT;
        }
        rc = o2n_zram_materialize(lo, hi - lo);
        change->retry_restore = o2n_commit_rc_retry(rc);
        if (!rc) {
            rc = o2n_commit_svc_map(lo, hi - lo);
        }
        if (!rc) {
            uint64_t backed = o2n_gb_forget(&g_o2n_gb, lo, hi - lo);
            __atomic_add_fetch(&g_o2n_gb.taken, backed, __ATOMIC_RELAXED);
        }
    }
    if (!rc) {
        change->changed = size - v.resident - v.out;
        if (free < need || free - need < O2N_GB_RECLAIM_BELOW ||
            !o2n_gb_phys_fits(free, change->changed)) {
            o2n_mem_request(O2N_WAIT_MAP);
        }
    }
    return rc;
}

/* Successful logical additions by requested size. Faults and give-backs
   also change net backing, independently of these map calls. */
static uint64_t g_phys_added[4];

/* Serialize admission and bookkeeping with other physical SVCs and
   give-back remaps. Drop the lock before asking the supervisor for memory. */
static uint32_t phys_try(uint32_t n, const uint64_t *in, PhysChange *change, uint64_t *now)
{
    O2nGatePhys *p = &g_o2n_gate_phys;
    *change = (PhysChange){0};
    if (!phys_lock(5000000)) {
        change->retry_restore = true;
        return O2N_COMMIT_RC_LOCK;
    }
    uint32_t rc = phys_attempt(n, in, change);
    if (!rc && n == 0x2C) {
        o2n_phys_mapped(g_o2n_gb.life, in[0], in[1], change->changed);
        o2n_zram_track(&g_o2n_zram, in[0], in[1]);
        *now = __atomic_add_fetch(&p->mapped, change->changed, __ATOMIC_RELAXED);
        uint64_t peak = __atomic_load_n(&p->peak, __ATOMIC_RELAXED);
        if (*now > peak) {
            __atomic_store_n(&p->peak, *now, __ATOMIC_RELAXED);
            /* Attribute each crossing to its map while serialized. Log after unlock. */
            if (*now >= ((uint64_t)k_phys_marks_mib[0] << 20)) {
                for (unsigned i = 0; i < PHYS_MARK_COUNT; i++) {
                    uint64_t mark = (uint64_t)k_phys_marks_mib[i] << 20;
                    if (peak < mark && *now >= mark) {
                        change->crossings |= 1u << i;
                    }
                }
                if (change->crossings) {
                    change->unbacked = __atomic_load_n(&g_o2n_gb.out, __ATOMIC_RELAXED);
                    change->available = phys_free();
                }
            }
        }
        __atomic_add_fetch(&p->maps, 1, __ATOMIC_RELAXED);
        if (g_o2n_gfx.diagnostics) {
            uint32_t bin = in[1] < 65536 ? 0 : in[1] < (1u << 20) ? 1 :
                           in[1] < (4u << 20) ? 2 : 3;
            __atomic_add_fetch(&g_phys_added[bin], change->changed, __ATOMIC_RELAXED);
        }
    } else if (n == 0x2D) {
        uint64_t cur = __atomic_load_n(&p->mapped, __ATOMIC_RELAXED);
        __atomic_store_n(&p->mapped, cur > change->changed ? cur - change->changed : 0,
                         __ATOMIC_RELAXED);
        if (!rc) {
            __atomic_add_fetch(&p->unmaps, 1, __ATOMIC_RELAXED);
        }
    }
    phys_unlock();
    return rc;
}

static void phys_trace(const uint64_t *in, const PhysChange *change, uint64_t now,
                       uint32_t rc, uint64_t caller, uint64_t game_fp)
{
    /* Reserve a separate sample for later size transitions. */
    static uint64_t last_size;
    static uint32_t calls, transitions;
    bool sample = false;
    if (in[1] >= PHYS_TRACE_MIN && __atomic_load_n(&transitions, __ATOMIC_RELAXED) < 24) {
        uint64_t prev = __atomic_exchange_n(&last_size, in[1], __ATOMIC_RELAXED);
        sample = take_log_slot(&calls, 24) ||
                 (prev != in[1] && take_log_slot(&transitions, 24));
    }
    if (!sample && !change->crossings) {
        return;
    }
    uint64_t tid = 0;
    svcGetThreadId(&tid, CUR_THREAD_HANDLE);
    char where[48];
    o2n_gate_describe(caller, where, sizeof(where));
    if (sample) {
        if (rc) {
            now = __atomic_load_n(&g_o2n_gate_phys.mapped, __ATOMIC_RELAXED);
        }
        O2N_INFO("MapPhysicalMemory large: request=%lu changed=%lu deferred=%lu addr=0x%lx "
                 "mapped=%lu tid=%lu rc=0x%x caller=%s",
                 (unsigned long)in[1], (unsigned long)change->changed,
                 (unsigned long)change->deferred, (unsigned long)in[0],
                 (unsigned long)now, (unsigned long)tid, rc, where);
    }
    for (unsigned i = 0; i < PHYS_MARK_COUNT; i++) {
        if (change->crossings & (1u << i)) {
            O2N_INFO("MapPhysicalMemory watermark: mark=%uMiB mapped=%lu unbacked=%lu "
                     "free=%lu tid=%lu caller=%s", k_phys_marks_mib[i], (unsigned long)now,
                     (unsigned long)change->unbacked, (unsigned long)change->available,
                     (unsigned long)tid, where);
        }
    }
    o2n_gate_log_backtrace(O2N_LOG_INFO, game_fp);
}

/* MapPhysicalMemory (0x2C) or UnmapPhysicalMemory (0x2D). */
static uint64_t g_map_wait_ticks, g_map_rounds, g_map_large_failed;

static void phys_call(uint32_t n, const uint64_t *in, uint64_t *r, uint64_t site,
                      uint64_t caller, uint64_t game_fp)
{
    O2nGatePhys *p = &g_o2n_gate_phys;
    PhysChange change = {0};
    uint64_t now = 0;
    uint32_t tries = 0;
    uint32_t empty0 = __atomic_load_n(&g_o2n_commit.oom_empty, __ATOMIC_ACQUIRE);
    bool large = n == 0x2C && in[1] >= (16ull << 20);
    if (large) {
        o2n_gpu_forecast(in[1]);
    }
    uint32_t rc = phys_try(n, in, &change, &now);
    uint64_t wait_start = o2n_commit_rc_retry(rc) ? armGetSystemTick() : 0;
    const uint64_t tls = tls_base();
    bool reserve = false;
    while (!change.undo_rc && o2n_commit_rc_retry(rc)) {
        /* Keep one deadline even if a later attempt encounters a busy
           physical owner or loses the newly freed memory to another map. */
        reserve |= n == 0x2C && rc == O2N_COMMIT_RC_LIMIT &&
                   !o2n_gb_phys_fits(change.admission_free, change.admission_need);
        uint32_t empty = __atomic_load_n(&g_o2n_commit.oom_empty, __ATOMIC_ACQUIRE) - empty0;
        if (!o2n_commit_phys_retry(&g_o2n_commit, tls, reserve,
                                   armTicksToNs(armGetSystemTick() - wait_start), tries, empty)) {
            break;
        }
        if (change.retry_restore || o2n_commit_rc_transient(rc)) {
            svcSleepThread(O2N_COMMIT_OOM_WAIT_NS);
        } else {
            /* Posts urgent MAP pressure and signals the supervisor after
               unlocking. Revalidate the full range on every wake or timeout. */
            (void)map_wait();
        }
        tries++;
        rc = phys_try(n, in, &change, &now);
    }
    r[0] = rc;
    if (n == 0x2C && (change.crossings || in[1] >= PHYS_TRACE_MIN)) {
        phys_trace(in, &change, now, rc, caller, game_fp);
    }
    if (change.sparse && g_o2n_gfx.diagnostics) {
        static uint32_t logged;
        if (large || take_log_slot(&logged, 16)) {
            O2N_INFO("map admission: deferred fragments addr=%lx bytes=%lu free=%lu waits=%u",
                     (unsigned long)in[0], (unsigned long)in[1],
                     (unsigned long)change.admission_free, tries);
        }
    }
    if (change.undo_rc) {
        O2N_ERR("game memory: could not undo the leading fragment of a failed deferred map "
                "at 0x%lx (map 0x%x, rollback 0x%x)", (unsigned long)in[0], rc, change.undo_rc);
    }
    if (n == 0x2C && (large || rc) && g_o2n_gfx.diagnostics) {
        uint64_t tid = 0;
        o2n_gate_own_priority(&tid);
        o2n_probe_map(tid, game_fp, in[0], in[1], rc);
    }
    if (large && rc) {
        __atomic_add_fetch(&g_map_large_failed, 1, __ATOMIC_RELAXED);
    }
    if (tries && n == 0x2C) {
        uint64_t ticks = armGetSystemTick() - wait_start;
        __atomic_add_fetch(&g_map_wait_ticks, ticks, __ATOMIC_RELAXED);
        __atomic_add_fetch(&g_map_rounds, tries, __ATOMIC_RELAXED);
        if ((g_o2n_gfx.diagnostics && (large || rc)) || (reserve && rc)) {
            O2N_INFO("map admission: bytes=%lu mode=%s need=%lu free=%lu waits=%u us=%lu rc=%x",
                     (unsigned long)in[1], change.retry_restore ? "restore/lock" :
                     change.sparse ? "sparse" : change.lazy_edges ? "edges" : "eager",
                     (unsigned long)change.admission_need,
                     (unsigned long)change.admission_free, tries,
                     (unsigned long)(armTicksToNs(ticks) / 1000), rc);
        }
        __atomic_add_fetch(rc ? &p->oom_failed : &p->oom_waited, 1, __ATOMIC_RELAXED);
        if (take_log_slot(&g_phys_oom_logged, PHYS_FAIL_LOGGED)) {
            char where_oom[48];
            o2n_gate_describe(site, where_oom, sizeof(where_oom));
            O2N_INFO("game memory: MapPhysicalMemory(0x%lx, %lu KiB) at %s %s after %u waits "
                     "of up to %u ms for a reclaim pass",
                     (unsigned long)in[0], (unsigned long)(in[1] >> 10), where_oom,
                     rc ? "still failed" : "succeeded", tries,
                     (unsigned)(O2N_COMMIT_OOM_WAIT_NS / 1000000u));
        }
    }
    char where[48];
    if (rc != 0) {
        if (n != 0x2C) {
            return;
        }
        uint64_t k = __atomic_add_fetch(&p->failed, 1, __ATOMIC_RELAXED);
        uint32_t zero = 0;
        __atomic_compare_exchange_n(&p->first_rc, &zero, rc, false, __ATOMIC_RELAXED,
                                    __ATOMIC_RELAXED);
        uint32_t again = __atomic_exchange_n(&p->pending, 1, __ATOMIC_RELAXED);
        if (take_log_slot(&g_phys_fail_logged, PHYS_FAIL_LOGGED) ||
            (k & 63) == 0) {
            o2n_gate_describe(site, where, sizeof(where));
            if (rc && g_o2n_gfx.diagnostics) {
                uint64_t tid = 0;
                o2n_gate_own_priority(&tid);
                O2N_INFO("diag map tid=%lu frame=%u addr=%lx bytes=%lu rc=%x", (unsigned long)tid,
                         __atomic_load_n(&g_o2n_gfx.game_frames, __ATOMIC_RELAXED),
                         (unsigned long)in[0], (unsigned long)in[1], rc);
            }
            O2N_ERR("game memory: MapPhysicalMemory(0x%lx, %lu KiB) at %s failed with 0x%x "
                    "(failure %lu%s); %lu MiB logically mapped by the game (%lu MiB without "
                    "backing), lazy heap %lu MiB; %lu MiB free in the process",
                    (unsigned long)in[0], (unsigned long)(in[1] >> 10), where, rc,
                    (unsigned long)k, again ? ", the map before failed too" : "",
                    (unsigned long)(__atomic_load_n(&p->mapped, __ATOMIC_RELAXED) >> 20),
                    (unsigned long)(__atomic_load_n(&g_o2n_gb.out, __ATOMIC_RELAXED) >> 20),
                    (unsigned long)(o2n_commit_bytes(&g_o2n_commit) >> 20),
                    (unsigned long)(phys_free() >> 20));
        }
        return;
    }
    bool after_fail = n == 0x2C && __atomic_exchange_n(&p->pending, 0, __ATOMIC_RELAXED) != 0;
    if (after_fail || (change.changed >= PHYS_BIG_MAP &&
                       take_log_slot(&g_phys_big_logged, PHYS_BIG_LOGGED))) {
        o2n_gate_describe(site, where, sizeof(where));
        if (n == 0x2C) {
            O2N_INFO("game memory: %s%lu KiB mapped at 0x%lx by %s (%lu KiB deferred); "
                     "%lu MiB logically mapped",
                     after_fail ? "after the failed map(s), " : "",
                     (unsigned long)(change.changed >> 10), (unsigned long)in[0], where,
                     (unsigned long)(change.deferred >> 10), (unsigned long)(now >> 20));
        } else {
            O2N_INFO("game memory: %lu MiB unmapped at 0x%lx by %s",
                     (unsigned long)(change.changed >> 20), (unsigned long)in[0], where);
        }
    }
}

static void budget_status(const O2nGatePhys *p, bool final)
{
    static uint64_t last7, last22, last_peak;
    const O2nBudgetStats *s = &p->budget;
    uint64_t q7 = __atomic_load_n(&s->queries_id7, __ATOMIC_RELAXED);
    uint64_t q22 = __atomic_load_n(&s->queries_id22, __ATOMIC_RELAXED);
    uint64_t peak = __atomic_load_n(&p->peak, __ATOMIC_RELAXED) >> 20;
    if (!final && q7 == last7 && q22 == last22 && peak == last_peak) {
        return;
    }
    last7 = q7;
    last22 = q22;
    last_peak = peak;
    uint64_t min = __atomic_load_n(&s->min_free, __ATOMIC_RELAXED);
    O2N_INFO("memory budget: queries_id7=%lu, queries_id22=%lu, active_clamps=%lu, "
             "shadow_clamps=%lu, peak_game_mapped=%lu MiB, min_free_bytes=%ld",
             (unsigned long)q7, (unsigned long)q22,
             (unsigned long)__atomic_load_n(&s->active_clamps, __ATOMIC_RELAXED),
             (unsigned long)__atomic_load_n(&s->shadow_clamps, __ATOMIC_RELAXED),
             (unsigned long)peak, q7 || q22 ? (long)min : -1L);
    if (g_o2n_gate.memory_budget) {
        O2N_INFO("memory budget: active_zero=%lu",
                 (unsigned long)__atomic_load_n(&s->active_zero, __ATOMIC_RELAXED));
    }
}

void o2n_gate_phys_status(bool final)
{
    static uint64_t last; /* supervisor only */
    const O2nGatePhys *p = &g_o2n_gate_phys;
    budget_status(p, final);
    uint64_t maps = __atomic_load_n(&p->maps, __ATOMIC_RELAXED),
             unmaps = __atomic_load_n(&p->unmaps, __ATOMIC_RELAXED),
             failed = __atomic_load_n(&p->failed, __ATOMIC_RELAXED);
    uint64_t calls = maps + unmaps + failed;
    if (final || (g_o2n_gfx.diagnostics && calls != last)) {
        O2N_INFO("map pressure: waits=%lu retry_ms=%lu failures=%lu large_failed=%lu",
                 (unsigned long)__atomic_load_n(&g_map_rounds, __ATOMIC_RELAXED),
                 (unsigned long)(armTicksToNs(__atomic_load_n(&g_map_wait_ticks,
                                                              __ATOMIC_RELAXED)) / 1000000),
                 (unsigned long)failed,
                 (unsigned long)__atomic_load_n(&g_map_large_failed, __ATOMIC_RELAXED));
    }
    if (g_o2n_gfx.diagnostics) {
        static int64_t prev_logical, prev_backing;
        int64_t logical = (int64_t)__atomic_load_n(&p->mapped, __ATOMIC_RELAXED);
        int64_t backing = logical - (int64_t)__atomic_load_n(&g_o2n_gb.out, __ATOMIC_RELAXED);
        if (final || logical != prev_logical || backing != prev_backing || calls != last) {
            unsigned long kib[4];
            for (unsigned i = 0; i < 4; i++) {
                kib[i] = __atomic_exchange_n(&g_phys_added[i], 0, __ATOMIC_RELAXED) >> 10;
            }
            O2N_INFO("game memory: interval KiB logical %ld backing %ld, added by request "
                     "<64K/<1M/<4M/4M+ %lu/%lu/%lu/%lu",
                     (long)((logical - prev_logical) / 1024),
                     (long)((backing - prev_backing) / 1024), kib[0], kib[1], kib[2], kib[3]);
            prev_logical = logical;
            prev_backing = backing;
        }
    }
    if (calls == 0 || (!final && calls == last)) {
        return;
    }
    last = calls;
    uint64_t mapped = __atomic_load_n(&p->mapped, __ATOMIC_RELAXED);
    uint64_t out = __atomic_load_n(&g_o2n_gb.out, __ATOMIC_RELAXED);
    O2N_INFO("game memory: %lu MiB logically mapped by the game (MapPhysicalMemory; peak %lu MiB; "
             "%lu maps, %lu unmaps, %lu failed maps%s; %lu maps waited for a reclaim pass and "
             "then succeeded); %lu MiB currently without backing, %lu MiB deferred in all; "
             "%lu MiB free in the process",
             (unsigned long)(mapped >> 20),
             (unsigned long)(__atomic_load_n(&p->peak, __ATOMIC_RELAXED) >> 20),
             (unsigned long)maps, (unsigned long)unmaps, (unsigned long)failed,
             failed ? ", see the first ones above" : "",
             (unsigned long)__atomic_load_n(&p->oom_waited, __ATOMIC_RELAXED),
             (unsigned long)(out >> 20),
             (unsigned long)(__atomic_load_n(&g_o2n_gb.deferred, __ATOMIC_RELAXED) >> 20),
             (unsigned long)(phys_free() >> 20));
}

/* The game sizes its heap from some pair of memory-size IDs. The first use
   of each is logged with the answer. */
static uint32_t g_meminfo_logged[4];

static void log_memory_info(const uint64_t *in, const uint64_t *out, const char *note)
{
    static const uint32_t ids[4] = {6, 7, 21, 22};
    for (int k = 0; k < 4; k++) {
        if ((uint32_t)in[1] == ids[k] && take_log_slot(&g_meminfo_logged[k], 1)) {
            O2N_INFO("game GetInfo %u (handle 0x%lx, sub %lu) -> 0x%x, 0x%lx (%lu MiB) %s; first "
                     "use of this ID",
                     ids[k], (unsigned long)in[2], (unsigned long)in[3], (uint32_t)out[0],
                     (unsigned long)out[1], (unsigned long)(out[1] >> 20), note);
        }
    }
}

/* Applications can have zero kernel events and no spare session slots.
   An anonymous server port with no clients never has a pending connection.
   The guest can wait on it and close it normally. No session is opened. */
static uint32_t make_idle_handle(uint32_t *out)
{
    Handle client;
    Result rc = svcCreatePort(out, &client, 1, false, NULL);
    if (!rc) {
        svcCloseHandle(client);
    }
    return rc;
}

/* The runtime's own requests made while it answers a game request (the
   aud:u bridge opening a service): sent from the same message buffer as the
   game's, with the same SVC. */
static uint32_t runtime_send(void *ctx, uint32_t handle, void *msg, size_t cap)
{
    if (*(const uint32_t *)ctx == 0x22) {
        return svcSendSyncRequestWithUserBuffer(msg, cap, handle);
    }
    return svcSendSyncRequest(handle);
}

/* A game request through svc (0x21 or 0x22): traced, renumbered if it is a
   Switch 2 command with a Switch 1 equivalent, and answered by the runtime
   instead of being sent if the service must not see it (o2n_ipc_local). */
static void ipc_active(Inflight *e)
{
    if (e) {
        __atomic_store_n(&e->ipc_active, 1, __ATOMIC_RELEASE);
    }
}

/* Keep this independent of verbose tracing and its per-object statistics. */
static void ipc_failure(const O2nIpcCall *c, uint64_t caller)
{
    static uint64_t seen[8];
    if (!c->result || !c->parsed ||
        (c->req.type == 2 && c->result == O2N_IPC_KERNEL_SESSION_CLOSED)) {
        return;
    }
    uint64_t key = c->req.cmd;
    for (const char *p = c->name; *p; p++) {
        key = key * 1099511628211ull ^ (uint8_t)*p;
    }
    key = (key * 1099511628211ull ^ c->result) | (1ull << 63);
    for (unsigned i = 0; i < 8; i++) {
        uint64_t old = 0;
        if (__atomic_compare_exchange_n(&seen[i], &old, key, false, __ATOMIC_RELAXED,
                                        __ATOMIC_RELAXED)) {
            char where[48];
            o2n_gate_describe(caller, where, sizeof(where));
            O2N_INFO("ipc: %s cmd %u failed 0x%x caller %s", c->name, c->req.cmd, c->result, where);
            break;
        }
        if (old == key) {
            break;
        }
    }
}

/* The longest request a game thread sent to a service since the last
   o2n_ipc_frame_longest, its session and command (o2n/ipc.h). The three
   are not stored together: a request that ties the longest from another
   thread may name the other one's session. */
static uint64_t g_ipc_long_ticks;
static uint32_t g_ipc_long_handle, g_ipc_long_cmd;

void o2n_ipc_frame_longest(uint64_t *ticks, uint32_t *handle, uint32_t *cmd)
{
    *handle = __atomic_load_n(&g_ipc_long_handle, __ATOMIC_RELAXED);
    *cmd = __atomic_load_n(&g_ipc_long_cmd, __ATOMIC_RELAXED);
    *ticks = __atomic_exchange_n(&g_ipc_long_ticks, 0, __ATOMIC_ACQ_REL);
}

static void ipc_long_note(uint64_t ticks, uint32_t handle, uint32_t cmd)
{
    uint64_t cur = __atomic_load_n(&g_ipc_long_ticks, __ATOMIC_RELAXED);
    while (ticks > cur) {
        if (__atomic_compare_exchange_n(&g_ipc_long_ticks, &cur, ticks, false, __ATOMIC_ACQ_REL,
                                        __ATOMIC_RELAXED)) {
            __atomic_store_n(&g_ipc_long_handle, handle, __ATOMIC_RELAXED);
            __atomic_store_n(&g_ipc_long_cmd, cmd, __ATOMIC_RELAXED);
            return;
        }
    }
}

static uint32_t g_thread_probe;

void o2n_gate_probe_threads(void)
{
    __atomic_store_n(&g_thread_probe, 6, __ATOMIC_RELEASE);
}

static void probe_thread(uint64_t caller, const char *entry, const uint64_t *in)
{
    uint32_t n = __atomic_load_n(&g_thread_probe, __ATOMIC_ACQUIRE);
    if (!n || !__atomic_compare_exchange_n(&g_thread_probe, &n, n - 1, false,
                                            __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
        return;
    }
    char where[48], fn[48] = "unknown";
    o2n_gate_describe(caller, where, sizeof(where));
    /* SDK trampoline loads the stack pair, then calls *(top - 32).
       Verify the signature and SVC stack before interpreting ThreadType. */
    uint64_t pc = in[1], arg = in[2];
    const uint8_t *code = (const uint8_t *)(uintptr_t)pc;
    const uint8_t *desc = (const uint8_t *)(uintptr_t)arg;
    if (pc && arg && !(arg & 7) && o2n_gate_readable(pc, 0x58) &&
        o2n_rd64(code + 0x48) == 0x8b080128a9452668ull &&
        o2n_rd64(code + 0x50) == 0xd63f0100f85e0108ull && o2n_gate_readable(arg, 0x70)) {
        uint64_t base = o2n_rd64(desc + 0x50), size = o2n_rd64(desc + 0x58);
        uint64_t target = o2n_rd64(desc + 0x68);
        if (size >= 32 && base <= UINT64_MAX - size && base + size - 32 == in[3] &&
            target && !(target & 3) && o2n_gate_readable(target, 4)) {
            o2n_gate_describe(target, fn, sizeof(fn));
        }
    }
    O2N_INFO("black loop: CreateThread caller %s entry %s callback %s", where, entry, fn);
}

static void send_request(uint64_t *r, uint32_t svc, uint32_t handle, void *msg, size_t cap,
                         uint64_t site, uint64_t caller, uint64_t game_fp, Inflight *e)
{
    if (g_o2n_gate.lazy) {
        uint32_t rc = lazy_ipc(handle, svc, msg, cap, svc == 0x22);
        if (rc) {
            r[0] = rc;
            return;
        }
    }
    ipc_active(e);
    O2nIpcCall c;
    o2n_ipc_begin(&c, handle, msg, cap);
    c.send = runtime_send;
    c.make_idle_handle = make_idle_handle;
    c.send_ctx = &svc;
    o2n_ipc_translate(&c, msg, cap);
    uint32_t closes[O2N_IPC_MAX_HANDLES];
    uint32_t n_close = 0, temp_rc = 0;
    if (o2n_ipc_local(&c, msg, cap, closes, &n_close)) {
        for (uint32_t k = 0; k < n_close; k++) {
            if (!svcCloseHandle(closes[k])) {
                o2n_ipc_forget(closes[k]);
            }
        }
        r[0] = c.local_kernel_rc;
    } else if (c.fs && o2n_ipc_temporary_storage(&c, msg, cap, &temp_rc)) {
        r[0] = temp_rc;
    } else if (c.fs) {
        /* The game's clones share one fsp-srv session (ipc.c, fs_clone):
           count the requests that queue behind another one. */
        bool busy = o2n_ipc_fs_enter();
        uint64_t t0 = armGetSystemTick();
        o2n_svc_invoke(r, svc);
        uint64_t dt = armGetSystemTick() - t0;
        o2n_ipc_fs_leave(busy ? (uint32_t)(armTicksToNs(dt) / 1000) : 0);
        ipc_long_note(dt, handle, c.req.cmd);
    } else {
        uint64_t t0 = armGetSystemTick();
        o2n_svc_invoke(r, svc);
        ipc_long_note(armGetSystemTick() - t0, handle, c.req.cmd);
    }
    o2n_ipc_end(&c, (uint32_t)r[0], msg, cap, g_o2n_gate.ipc_trace);
    ipc_failure(&c, caller);
    retry_check(&c, site, game_fp);
}

static void dispatch(O2nGateFrame *f, uint64_t game_fp, const uint64_t *in, Inflight *e);

/* One SVC of the presenting thread: its time by kind, and where the longest
   call since the last report came from. Runs on that game thread: tick
   reads, atomics and svcQueryMemory (for the frame chain, only when a call
   is the longest so far). The SVC wrappers are leaf functions: the caller
   of the wrapper is the first origin, game_fp's chain gives the rest. */
static void frame_svc_chain(const O2nGateFrame *f, uint64_t game_fp, uint64_t *at)
{
    at[0] = caller_of(f);
    uint64_t fp = game_fp;
    for (uint32_t i = 1; i < O2N_FW_DEPTH; i++) {
        uint64_t ret = 0;
        if (fp && !(fp & 0xF) && o2n_gate_readable(fp, 16)) {
            const volatile uint64_t *fr = (const volatile uint64_t *)(uintptr_t)fp;
            ret = fr[1];
            fp = fr[0] > fp ? fr[0] : 0;
        } else {
            fp = 0;
        }
        at[i] = ret;
    }
}

static void frame_svc_time(O2nFrameWaits *w, uint32_t n, uint64_t ticks, uint64_t x0,
                           const O2nGateFrame *f, uint64_t game_fp)
{
    uint32_t k = o2n_fw_kind(n);
    __atomic_fetch_add(&w->ticks[k], ticks, __ATOMIC_RELAXED);
    __atomic_fetch_add(&w->calls[k], 1, __ATOMIC_RELAXED);
    if (k == O2N_FW_SLEEP && ticks > __atomic_load_n(&w->sleep_longest, __ATOMIC_ACQUIRE)) {
        frame_svc_chain(f, game_fp, w->sleep_at);
        w->sleep_asked = (int64_t)x0;
        __atomic_store_n(&w->sleep_longest, ticks, __ATOMIC_RELEASE);
    }
    if (ticks <= __atomic_load_n(&w->longest, __ATOMIC_ACQUIRE)) {
        return;
    }
    frame_svc_chain(f, game_fp, w->longest_at);
    w->longest_svc = n;
    __atomic_store_n(&w->longest, ticks, __ATOMIC_RELEASE);
}

/* A game yield (r[0] is 0, -1 or -2) with yield_sleep = spinning
   (o2n/yield.h). */
static void yield_spinning(uint64_t *r)
{
    const O2nYieldTimes t = {armNsToTicks(O2N_YIELD_WORK_NS), armNsToTicks(O2N_YIELD_AWAKE_NS),
                             armNsToTicks(O2N_YIELD_STALE_NS)};
    const uint64_t now = armGetSystemTick();
    O2nYielder *y = o2n_yield_place(g_yielders, &t, tls_base(), now);
    const bool sleeps = o2n_yield_sleeps(y, &t, now);
    if (sleeps) {
        r[0] = YIELD_SLEEP_NS;
        __atomic_fetch_add(&g_o2n_gate_sleeps.slept, 1, __ATOMIC_RELAXED);
    }
    o2n_svc_invoke(r, 0x0B);
    o2n_yield_done(y, armGetSystemTick(), sleeps);
}

void o2n_gate_dispatch(O2nGateFrame *f, uint64_t game_fp)
{
    uint32_t n = (uint32_t)f->num & 0xFFFF;
    uint64_t in[8];
    o2n_memcpy(in, f->x, sizeof(in));
    /* ExitThread and ReturnFromException do not return, so their slot would
       stay in use; they name no memory. With every slot taken, each SVC
       counts as one without a slot and every reclaim pass is refused. */
    const bool track = g_o2n_gate.lazy && n != 0x0A && n != 0x28;
    Inflight *e = track ? inflight_claim(n, in) : NULL;
    svc_count(e, n);
    const uint64_t me = tls_base();
    O2nFrameWaits *const tw = me == __atomic_load_n(&g_o2n_frame_tls, __ATOMIC_RELAXED)
                                  ? &g_o2n_frame_waits
                              : me == __atomic_load_n(&g_o2n_feed_tls, __ATOMIC_RELAXED)
                                  ? &g_o2n_feed_waits
                                  : NULL;
    const uint64_t t0 = tw ? armGetSystemTick() : 0;
    O2nSchedEv *const se = __atomic_load_n(&g_o2n_sched_on, __ATOMIC_RELAXED)
                               ? o2n_sched_call(n, in, caller_of(f), game_fp)
                               : NULL;
    GateWait *w = g_o2n_gfx.diagnostics && e &&
                  (n == 0x0b || n == 0x18 || n == 0x1a || n == 0x1c ||
                   n == 0x21 || n == 0x34) ? &g_waits[e - g_inflight] : NULL;
    if (w) {
        __atomic_add_fetch(&w->sequence, 1, __ATOMIC_ACQ_REL);
        __atomic_store_n(&w->tls, me, __ATOMIC_RELAXED);
        __atomic_store_n(&w->svc, n, __ATOMIC_RELAXED);
        __atomic_store_n(&w->start, armGetSystemTick(), __ATOMIC_RELAXED);
        __atomic_store_n(&w->active, 1, __ATOMIC_RELAXED);
        __atomic_store_n(&w->result, 0, __ATOMIC_RELAXED);
        __atomic_add_fetch(&w->sequence, 1, __ATOMIC_RELEASE);
    }
    dispatch(f, game_fp, in, e);
    if (w) {
        __atomic_add_fetch(&w->sequence, 1, __ATOMIC_ACQ_REL);
        uint64_t elapsed = armGetSystemTick() - __atomic_load_n(&w->start, __ATOMIC_RELAXED);
        __atomic_store_n(&w->elapsed, elapsed, __ATOMIC_RELAXED);
        __atomic_store_n(&w->active, 0, __ATOMIC_RELAXED);
        __atomic_store_n(&w->result, (uint32_t)f->x[0], __ATOMIC_RELAXED);
        __atomic_add_fetch(&w->sequence, 1, __ATOMIC_RELEASE);
    }
    if (se) {
        o2n_sched_done(se);
    }
    if (tw) {
        frame_svc_time(tw, n, armGetSystemTick() - t0, in[0], f, game_fp);
    }
    if (track) {
        inflight_release(e);
    }
}

static void dispatch(O2nGateFrame *f, uint64_t game_fp, const uint64_t *in, Inflight *e)
{
    uint32_t n = (uint32_t)f->num & 0xFFFF;
    uint64_t *r = f->x;
    const char *note = "";

    if (__atomic_load_n(&g_o2n_stop.reason, __ATOMIC_ACQUIRE) != O2N_STOP_NONE) {
        /* The game is stopped. The runtime closes the game's sessions and
           opens its own, which can reuse the same handle numbers: no game
           SVC may run from here on. */
        o2n_gate_park();
    }

    if (!allowed(n)) {
        char where[48];
        o2n_gate_describe(site_of(f), where, sizeof(where));
        O2N_ERR("svc 0x%x at %s is not permitted by the game's NPDM; the real kernel would "
                "raise an exception here",
                n, where);
        o2n_gate_stop(O2N_STOP_BAD_SVC, n, 0, 0, site_of(f));
        o2n_gate_park();
    }

    if (g_o2n_gate.lazy) {
        uint32_t rc = lazy_args(n, r);
        if (rc) {
            r[0] = rc;
            return;
        }
    }

    switch (n) {
    case 0x01: { /* SetHeapSize */
        uint64_t want = r[1];
        if (want > (1ULL << 40)) {
            r[0] = RC_INVALID_SIZE;
            r[1] = 0;
            break;
        }
        if (g_o2n_gate.lazy) {
            note = "(lazy heap)";
            uint64_t old = __atomic_load_n(&g_o2n_commit.limit, __ATOMIC_ACQUIRE);
            if (want & ((2ULL << 20) - 1)) {
                r[0] = RC_INVALID_SIZE;
                r[1] = 0;
                break;
            }
            if (want > g_o2n_gate.lazy_cap) {
                O2N_ERR("game SetHeapSize(0x%lx): larger than the lazy heap range (0x%lx); "
                        "returning OutOfMemory",
                        (unsigned long)want, (unsigned long)g_o2n_gate.lazy_cap);
                r[0] = RC_OUT_OF_MEMORY;
                r[1] = 0;
                break;
            }
            __atomic_store_n(&g_o2n_commit.limit, want, __ATOMIC_RELEASE);
            O2N_INFO("game SetHeapSize(0x%lx): lazy heap at 0x%lx (was 0x%lx), %lu MiB mapped%s",
                     (unsigned long)want, (unsigned long)g_o2n_gate.lazy_base,
                     (unsigned long)old, (unsigned long)(o2n_commit_bytes(&g_o2n_commit) >> 20),
                     want < old ? "; chunks above the new size stay mapped (not released)" : "");
            r[0] = 0;
            r[1] = g_o2n_gate.lazy_base;
            break;
        }
        /* The real heap must end at launcher base + reserve + want, so that
           the game owns exactly [base + reserve, +want). The kernel computes
           the end from its heap region start, which can lie 2 MiB below the
           base the launcher was given: ask again with the corrected size
           until the end is right. */
        note = "(virtualized)";
        uint64_t base = g_o2n_gate.heap_base, game = game_heap_start();
        uint64_t target_end = game + want;
        uint64_t region_before = raw_info(4);
        uint64_t size = g_o2n_gate.heap_reserve + want, start = 0;
        uint32_t rc = 0;
        int tries = 0;
        for (; tries < 3; tries++) {
            uint64_t q[8];
            o2n_memset(q, 0, sizeof(q)); /* not an initializer: GCC would call newlib memset */
            q[1] = size;
            o2n_svc_invoke(q, 0x01);
            rc = (uint32_t)q[0];
            start = q[1];
            if (rc != 0 || start + size == target_end || start > base) {
                break;
            }
            size = target_end - start;
        }
        O2N_INFO("game SetHeapSize(0x%lx): kernel heap start 0x%lx (region 0x%lx before the "
                 "call), launcher base 0x%lx, real size 0x%lx after %d call(s) -> 0x%x",
                 (unsigned long)want, (unsigned long)start, (unsigned long)region_before,
                 (unsigned long)base, (unsigned long)size, tries + 1, rc);
        if (rc != 0) {
            r[0] = rc;
            r[1] = 0;
            break;
        }
        MemoryInfo mi;
        if (start + size != target_end || start > base ||
            (want && !heap_usable(game, want, &mi))) {
            O2N_ERR("heap: cannot use game range [0x%lx, 0x%lx) in kernel heap [0x%lx, 0x%lx)",
                    (unsigned long)game, (unsigned long)target_end, (unsigned long)start,
                    (unsigned long)(start + size));
            r[0] = RC_INVALID_CURRENT_MEMORY;
            r[1] = 0;
            break;
        }
        r[0] = 0;
        r[1] = game;
        break;
    }
    case 0x06: /* QueryMemory */
    case 0x76: { /* QueryProcessMemory */
        bool own = n == 0x06 || own_process((uint32_t)in[2]);
        if (own) {
            uint32_t rc = zram_materialize_only(in[n == 0x06 ? 2 : 3], 1);
            if (rc) {
                r[0] = rc;
                break;
            }
            if (!phys_lock(500000000)) {
                r[0] = O2N_COMMIT_RC_LOCK;
                break;
            }
        }
        o2n_svc_invoke(r, n);
        if (own) {
            if ((uint32_t)r[0] == 0) {
                fix_meminfo((MemoryInfo *)(uintptr_t)in[0], in[n == 0x06 ? 2 : 3]);
            }
            phys_unlock();
        }
        break;
    }
    case 0x07: { /* ExitProcess */
        char where[48];
        o2n_gate_describe(caller_of(f), where, sizeof(where));
        O2N_INFO("game called svcExitProcess (caller %s); backtrace:", where);
        o2n_gate_log_backtrace(O2N_LOG_INFO, game_fp);
        o2n_gate_stop(O2N_STOP_EXIT, 0, 0, 0, site_of(f));
        o2n_gate_park();
    }
    case 0x08: { /* CreateThread */
        /* MapMemory stack sources are pinned by lazy_args. For a direct
           alias-region SP the SVC supplies no length. Walk down through
           contiguous logical backing, including any out chunks. */
        uint64_t top = in[3], low = top;
        if (top > g_o2n_zram.base && top <= g_o2n_zram.arena) {
            while (low > g_o2n_zram.base) {
                MemoryInfo mi;
                uint32_t pi;
                uint32_t rc = svcQueryMemory(&mi, &pi, low - 1);
                if (rc) {
                    r[0] = rc;
                    return;
                }
                if (mi.type == MemType_Heap) {
                    low = mi.addr;
                } else if (mi.type == MemType_Unmapped && o2n_gb_is_out(&g_o2n_gb, low - 1)) {
                    uint64_t start = mi.addr, end = low;
                    if (!o2n_gb_query(&g_o2n_gb, low - 1, &start, &end)) {
                        break;
                    }
                    low = start;
                } else {
                    break;
                }
            }
            uint32_t rc = o2n_zram_before(low, top - low);
            if (rc) {
                r[0] = rc;
                return;
            }
        }
        int32_t core = (int32_t)r[5];
        int32_t prio = (int32_t)in[4];
        int32_t sent = core >= 3 ? fold_core(core, (int32_t)in[4]) : core;
        r[5] = (uint32_t)sent;
        /* Count concurrent creates until their handles have been published.
           If a new thread could exceed pause coverage, drain before creation. */
        static uint32_t creating;
        uint32_t pending = __atomic_add_fetch(&creating, 1, __ATOMIC_ACQ_REL);
        if (g_o2n_zram.arena || o2n_lzram_requested() ||
            __atomic_load_n(&g_o2n_commit.zrec, __ATOMIC_ACQUIRE)) {
            for (unsigned i = 0; i < O2N_GATE_MAX_THREADS; i++) {
                pending += __atomic_load_n(&g_threads[i], __ATOMIC_ACQUIRE) != 0;
            }
            if (pending > O2N_GATE_MAX_THREADS) {
                uint32_t rc = drain_zram();
                if (rc) {
                    __atomic_sub_fetch(&creating, 1, __ATOMIC_RELEASE);
                    r[0] = rc;
                    return;
                }
            }
        }
        o2n_svc_invoke(r, 0x08);
        __atomic_fetch_add(&g_o2n_gate_stats.threads_created, 1, __ATOMIC_RELAXED);
        char entry[48];
        o2n_gate_describe(in[1], entry, sizeof(entry));
        probe_thread(caller_of(f), entry, in);
        u64 tid = 0;
        const char *how = sent != core ? " (folded)" : "";
        if (r[0] == 0) {
            svcGetThreadId(&tid, (Handle)r[1]);
            note_thread((uint32_t)r[1], tid, (uint32_t)core, prio, true);
            if (core >= 3) {
                far_set((uint32_t)r[1], core);
            }
            /* -2: the process's default core, which the kernel makes the
               thread's only core. The game's main thread is pinned there
               too, and the kernel never switches between threads of one
               priority on a core, so a busy worker of the main thread's
               priority can hold that core for seconds. All application
               cores let the kernel move such a worker to a core that goes
               idle. It still starts on the default core, and a mask the
               game sets later replaces this one. */
            if (core == -2) {
                how = R_SUCCEEDED(set_core_mask((Handle)r[1], -3, APP_CORES))
                          ? " (any core)"
                          : " (any core refused)";
            } else if (sent != core) {
                uint64_t mask = o2n_gate_fold_mask(prio, g_o2n_gate.main_core, g_o2n_gate.main_prio);
                how = R_SUCCEEDED(svcSetThreadCoreMask((Handle)r[1], -3, mask))
                          ? " (folded, mask widened)"
                          : " (folded, wider mask refused)";
            }
        }
        __atomic_sub_fetch(&creating, 1, __ATOMIC_RELEASE);
        O2N_INFO("game thread: entry %s prio %d core %d%s -> 0x%x handle 0x%x id %lu", entry,
                 prio, core, how, (uint32_t)r[0], (uint32_t)r[1], (unsigned long)tid);
        break;
    }
    case 0x09: /* StartThread */
        start_thread(r);
        break;
    case 0x0A: { /* ExitThread does not return. */
        vcore_end();
        inflight_forget(tls_base());
        o2n_svc_invoke(r, 0x0A);
        break;
    }
    case 0x0B: /* SleepThread */
        /* 0, -1 and -2 are yields, which hand the core only to threads of
           the same priority. The game spins on locks with yields (its
           nn::os::YieldThread), sized for more cores than the three a
           Switch 1 application has: a spinning thread can starve a
           lower-priority lock holder on its core for good. A short sleep
           lets every thread on the core run. */
        if ((int64_t)r[0] <= 0) {
            __atomic_fetch_add(&g_o2n_gate_sleeps.yields, 1, __ATOMIC_RELAXED);
            if (__atomic_load_n(&g_o2n_yield_spinning, __ATOMIC_RELAXED)) {
                yield_spinning(r);
                break;
            }
            if (__atomic_exchange_n(&g_yield_told, true, __ATOMIC_RELAXED) == false) {
                O2N_INFO("game yields (svcSleepThread %ld) become %u us sleeps, so a spinning "
                         "thread cannot starve lower-priority threads on its core",
                         (long)(int64_t)r[0], (unsigned)(YIELD_SLEEP_NS / 1000));
            }
            r[0] = YIELD_SLEEP_NS;
            note = "(yield made a short sleep)";
            __atomic_fetch_add(&g_o2n_gate_sleeps.slept, 1, __ATOMIC_RELAXED);
        } else {
            __atomic_fetch_add(&g_o2n_gate_sleeps.sleeps, 1, __ATOMIC_RELAXED);
            __atomic_fetch_add(&g_o2n_gate_sleeps.sleep_ns, r[0], __ATOMIC_RELAXED);
        }
        if (!event_sleep(r)) {
            o2n_svc_invoke(r, 0x0B);
        }
        break;
    case 0x0C: /* GetThreadPriority */
    case 0x0E: /* GetThreadCoreMask */
        o2n_svc_invoke(r, n);
        if (g_o2n_far_mode != O2N_FAR_CORES_PINNED && (uint32_t)r[0] == 0) {
            far_answer(n, (uint32_t)in[n == 0x0C ? 1 : 2], r);
        }
        break;
    case 0x0D: /* SetThreadPriority */
        set_thread_priority(r);
        break;
    case 0x0F: { /* SetThreadCoreMask */
        O2nGateAffinity affinity = {(int32_t)r[1], r[2]};
        bool current = o2n_gate_affinity_needs_current(g_o2n_gate.scale_ticks, affinity);
        bool fold = affinity.core >= 3 || (affinity.mask >> 3) != 0;
        int32_t prio = -1;
        u64 current_mask = 0;
        if (current) {
            s32 current_core;
            if (R_FAILED(svcGetThreadCoreMask(&current_core, &current_mask, (Handle)in[0]))) {
                current_mask = 0;
            }
        } else if (fold) {
            prio = given_prio((uint32_t)in[0]);
        }
        if (fold) {
            affinity.core = fold_core(affinity.core, prio);
            affinity.mask = fold_mask(affinity.mask, prio);
            if (affinity.core >= 0) {
                affinity.mask |= 1ull << affinity.core;
            }
        } else {
            affinity = o2n_gate_adapt_affinity(affinity, g_o2n_gate.scale_ticks, current_mask, prio,
                                           g_o2n_gate.main_core, g_o2n_gate.main_prio);
        }
        if (fold) {
            note = "(cores folded)";
        }
        if (current && affinity.mask) {
            static bool told;
            if (!__atomic_exchange_n(&told, true, __ATOMIC_RELAXED)) {
                O2N_INFO("game SetThreadCoreMask(-1, 0x0): keeping the thread's allowed mask 0x%lx",
                         (unsigned long)affinity.mask);
            }
        }
        if (fold || (current && affinity.mask)) {
            r[1] = (uint32_t)affinity.core;
            r[2] = affinity.mask;
        }
        {
            int32_t sent_core = (int32_t)r[1];
            uint64_t sent_mask = r[2];
            o2n_svc_invoke(r, 0x0F);
            if ((uint32_t)r[0] == 0) {
                if (!current) {
                    vcore_set((uint32_t)in[0], in[2]);
                    far_set((uint32_t)in[0],
                            in[2] && !(in[2] & (in[2] - 1)) ? __builtin_ctzll(in[2]) : -1);
                }
            }
            if (g_o2n_gfx.diagnostics) {
                u64 tid = 0;
                svcGetThreadId(&tid, (Handle)in[0]);
                O2N_INFO("game thread %lu: core mask 0x%lx, ideal core %d -> mask 0x%lx, ideal %d: "
                         "0x%x",
                         (unsigned long)tid, (unsigned long)in[2], (int32_t)in[1],
                         (unsigned long)sent_mask, sent_core, (uint32_t)r[0]);
            }
        }
        break;
    }
    case 0x10: { /* GetCurrentProcessorNumber */
        o2n_svc_invoke(r, 0x10);
        uint32_t physical = (uint32_t)r[0];
        int32_t logical = vcore_get();
        r[0] = logical < 0 ? physical : (uint32_t)logical;
        if (r[0] != physical) {
            note = "(guest core)";
        }
        break;
    }
    case 0x12: /* ClearEvent */
    case 0x17: { /* ResetSignal */
        uint32_t rc;
        if (o2n_opus_clear((uint32_t)r[0], n == 0x17, &rc)) {
            r[0] = rc;
        } else {
            o2n_svc_invoke(r, n);
        }
        break;
    }
    case 0x15: /* CreateTransferMemory */
        limited_call(n, in, r);
        if (!r[0] && in[3] == 3) {
            o2n_opus_transfer((uint32_t)r[1], in[1], in[2]);
        }
        break;
    case 0x16: { /* CloseHandle */
        /* Only the last game reference closes a shared FSP or BSD session. */
        if (o2n_ipc_release_alias((uint32_t)r[0])) {
            r[0] = 0;
            break;
        }
        uint32_t handle = (uint32_t)in[0];
        uint64_t tid = tracked_thread_id(handle);
        bool live = live_tracked_thread(handle);
        if (live && (g_o2n_zram.arena || o2n_lzram_requested() ||
                     __atomic_load_n(&g_o2n_commit.zrec, __ATOMIC_ACQUIRE))) {
            uint32_t rc = drain_zram();
            if (rc) {
                r[0] = rc;
                break;
            }
        }
        o2n_svc_invoke(r, 0x16);
        if ((uint32_t)r[0] == 0) {
            if (live) {
                /* A successful close removes pause coverage even if the
                   thread keeps running. Reject future incomplete snapshots. */
                __atomic_store_n(&g_threads_full, 1, __ATOMIC_RELEASE);
            }
            o2n_ipc_forget(handle);
            o2n_corenum_set(&g_corenum, tid, -1);
            forget_thread(handle);
        }
        break;
    }
    case 0x1A: /* ArbitrateLock(owner, addr, tag) */
        if (o2n_gate_lock_changed(fast_word(r[1]), (uint32_t)r[0])) {
            __atomic_fetch_add(&g_o2n_gate_stats.fast_lock, 1, __ATOMIC_RELAXED);
            r[0] = 0;
            break;
        }
        if (__atomic_load_n(&g_o2n_lock_spin_on, __ATOMIC_RELAXED) && lock_spin(r)) {
            note = "(the lock was freed while the gate checked it)";
            break;
        }
        o2n_svc_invoke(r, 0x1A);
        break;
    case 0x1B: /* ArbitrateUnlock */
        o2n_svc_invoke(r, n);
        break;
    case 0x34: /* WaitForAddress */
    case 0x35: /* SignalToAddress */
        if (o2n_gate_address_mismatch(fast_word(r[0]), n == 0x35, r[1], r[2])) {
            __atomic_fetch_add(n == 0x35 ? &g_o2n_gate_stats.fast_signal
                                         : &g_o2n_gate_stats.fast_wait, 1, __ATOMIC_RELAXED);
            r[0] = 0xfa01; /* InvalidState */
        } else {
            o2n_svc_invoke(r, n);
        }
        break;
    case 0x1E: /* GetSystemTick */
        o2n_svc_invoke(r, 0x1E);
        if (g_o2n_gate.scale_ticks) {
            r[0] = scale_tick(r[0]);
        }
        break;
    case 0x1F: { /* ConnectToNamedPort */
        char name[16];
        copy_name(name, sizeof(name), in[1], 12);
        /* The launcher closes its own sm: session just before the game
           starts, and the slot comes back only once sm closes its end too
           (o2n_sm_reopen in loader.c): the game's connect waits for that,
           5 ms a try, up to 1 s, instead of failing with LimitReached. */
        int tries = 0;
        for (;;) {
            o2n_memcpy(r, in, 8 * sizeof(uint64_t));
            o2n_svc_invoke(r, 0x1F);
            if ((uint32_t)r[0] != 0x10801 || o2n_strcmp(name, "sm:") != 0 || ++tries >= 200) {
                break;
            }
            svcSleepThread(5000000LL);
        }
        if (tries) {
            O2N_INFO("game ConnectToNamedPort(\"%s\"): waited %d ms for a session slot", name,
                     tries * 5);
        }
        if ((uint32_t)r[0] == 0) {
            o2n_ipc_name_handle((uint32_t)r[1], name);
        }
        O2N_INFO("game ConnectToNamedPort(\"%s\") -> 0x%x", name, (uint32_t)r[0]);
        break;
    }
    case 0x21: /* SendSyncRequest */
        send_request(r, 0x21, (uint32_t)r[0], (void *)(uintptr_t)tls_base(), 0x100, site_of(f),
                     caller_of(f), game_fp, e);
        break;
    case 0x22: /* SendSyncRequestWithUserBuffer */
        send_request(r, 0x22, (uint32_t)r[2], (void *)(uintptr_t)r[0], (size_t)r[1],
                     site_of(f), caller_of(f), game_fp, e);
        break;
    case 0x23: { /* SendAsyncRequestWithUserBuffer: response arrives later */
        char name[O2N_IPC_NAME_MAX];
        o2n_ipc_handle_name((uint32_t)r[3], name, sizeof(name));
        if (g_o2n_gate.lazy) {
            uint32_t rc = lazy_ipc(0, 0x23, (const void *)(uintptr_t)r[1], (size_t)r[2], true);
            if (rc) {
                r[0] = rc;
                break;
            }
        }
        ipc_active(e);
        o2n_svc_invoke(r, 0x23);
        O2N_INFO("ipc %s: async request -> 0x%x (response not traced)", name, (uint32_t)r[0]);
        break;
    }
    case 0x43: /* ReplyAndReceive */
    case 0x44: { /* ReplyAndReceiveWithUserBuffer */
        bool user = n == 0x44;
        if (g_o2n_gate.lazy) {
            uint32_t rc = lazy_ipc(0, n, (const void *)(uintptr_t)(user ? r[1] : tls_base()),
                                   user ? (size_t)r[2] : 0x100, user);
            if (rc) {
                r[0] = rc;
                break;
            }
        }
        ipc_active(e);
        o2n_svc_invoke(r, n);
        break;
    }
    case 0x26: { /* Break */
        uint32_t reason = (uint32_t)r[0];
        uint64_t addr = r[1], size = r[2], word = 0;
        if (addr && size >= 4 && size <= 0x1000 && o2n_gate_readable(addr, size)) {
            word = size >= 8 ? o2n_rd64((const void *)(uintptr_t)addr)
                             : o2n_rd32((const void *)(uintptr_t)addr);
        }
        char where[48], caller[48];
        o2n_gate_describe(site_of(f), where, sizeof(where));
        o2n_gate_describe(caller_of(f), caller, sizeof(caller));
        if (reason & 0x80000000u) {
            O2N_INFO("game svcBreak notification 0x%x (buf 0x%lx size 0x%lx) at %s", reason,
                     (unsigned long)addr, (unsigned long)size, where);
            r[0] = 0;
            break;
        }
        O2N_ERR("game called svcBreak(reason 0x%x, buf 0x%lx, size 0x%lx, first word 0x%lx) "
                "at %s, caller %s",
                reason, (unsigned long)addr, (unsigned long)size, (unsigned long)word, where,
                caller);
        /* x29 belongs to the svcBreak wrapper's caller (the wrapper is a
           leaf), so the chain starts at that caller's caller. */
        o2n_gate_log_backtrace(O2N_LOG_ERROR, game_fp);
        o2n_nvn_fault_report_wait(5000);
        o2n_gate_stop(O2N_STOP_BREAK, reason, word, size, site_of(f));
        o2n_gate_park();
    }
    case 0x27: { /* OutputDebugString */
        uint64_t s = r[0], len = r[1];
        if (len > 200) {
            len = 200;
        }
        if (len && o2n_gate_readable(s, len)) {
            const char *p = (const char *)(uintptr_t)s;
            while (len && (p[len - 1] == '\n' || p[len - 1] == '\r')) {
                len--;
            }
            O2N_INFO("game: %.*s", (int)len, p);
        }
        r[0] = 0;
        break;
    }
    case 0x29: /* GetInfo */
        svc_get_info(r, &note);
        log_memory_info(in, r, note);
        break;
    case 0x13: /* MapSharedMemory(handle, addr, size, perm) */
    case 0x51: /* MapTransferMemory(handle, addr, size, perm) */
        /* The SDK maps these at an address it picks at random among the
           ranges it thinks are free, and picks again only on
           InvalidCurrentMemory. Anything else aborts the game. A range in
           a region the game is not told of is refused with
           InvalidMemoryRegion (shared and transfer memory may not lie in
           the heap or alias region), so it is answered as in use. Stacks
           are mapped at random too, but the SDK picks again on any error
           there. */
        o2n_svc_invoke(r, n);
        if (n == 0x13 && (uint32_t)r[0] == 0 && in[2] == O2N_HID_SHMEM_SIZE) {
            uint64_t none = 0;
            __atomic_compare_exchange_n(&g_o2n_hid_shmem, &none, in[1], false, __ATOMIC_RELEASE,
                                        __ATOMIC_RELAXED);
        }
        if ((uint32_t)r[0] == RC_INVALID_MEMORY_REGION && in_untold_region(in[1], in[2])) {
            r[0] = RC_INVALID_CURRENT_MEMORY;
            note = "(in a region the game is not told of: answered as in use)";
            if (take_log_slot(&g_untold_logged, 4)) {
                O2N_INFO("svc 0x%x at 0x%lx+0x%lx: in the kernel's heap or alias region, which "
                         "the game is not told of; answered InvalidCurrentMemory so that it "
                         "picks another address",
                         n, (unsigned long)in[1], (unsigned long)in[2]);
            }
        }
        break;
    case 0x14: /* UnmapSharedMemory(handle, addr, size) */
        if (in[1] && __atomic_load_n(&g_o2n_hid_shmem, __ATOMIC_RELAXED) == in[1]) {
            __atomic_store_n(&g_o2n_hid_shmem, 0, __ATOMIC_RELEASE); /* before the unmap */
        }
        o2n_svc_invoke(r, n);
        break;
    case 0x2C: /* MapPhysicalMemory(addr, size) */
    case 0x2D: /* UnmapPhysicalMemory(addr, size) */
        if (n == 0x2D) {
            r[0] = o2n_nvn_unmap_begin(in[0], in[1]);
            if (!r[0]) {
                phys_call(n, in, r, site_of(f), 0, 0);
            }
            o2n_nvn_unmap_end();
        } else {
            phys_call(n, in, r, site_of(f), caller_of(f), game_fp);
        }
        break;
    case 0x74: /* MapProcessMemory(dst, process, src, size) */
    case 0x77: /* MapProcessCodeMemory(process, dst, src, size) */
        if (g_o2n_gate.lazy && own_process((uint32_t)in[n == 0x74 ? 1 : 0])) {
            uint32_t rc = lazy_map(in[2], in[3], n);
            if (rc) {
                r[0] = rc;
                break;
            }
        }
        o2n_svc_invoke(r, n);
        break;
    default:
        if (n >= 0x80) {
            if (n < 0x100 && take_log_slot(&g_unimpl_logged[n - 0x80], 1)) {
                char where[48];
                o2n_gate_describe(site_of(f), where, sizeof(where));
                O2N_ERR("svc 0x%x at %s has no Switch 1 equivalent; returning 0x%x "
                        "(NotImplemented)",
                        n, where, RC_NOT_IMPLEMENTED);
            }
            r[0] = RC_NOT_IMPLEMENTED;
            note = "(not implemented)";
        } else {
            invoke_memory_svc(n, in, r);
        }
        break;
    }
    if (g_o2n_gate.lazy) {
        lazy_check(n, in, r);
    }
    trace(n, in, r, site_of(f), note);
}
#endif
