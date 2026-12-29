#include "o2n/gfx.h"

typedef struct {
    int32_t before, target;
} CallerBoost;

#ifndef O2N_THREAD_TEST
#include "o2n/s2only.h"
#include "vi_frame.h"
#include "output.h"

#include <switch/types.h>
#include <switch/arm/counter.h>
#include <switch/kernel/svc.h>
#include <switch/result.h>

#include "o2n/gate.h"
#include "o2n/ipc.h"
#include "o2n/log.h"
#include "o2n/util.h"

/*
 * The SDK graphics functions the runtime replaces. Runs on game threads (see
 * GAME_THREAD_OBJS): no libnx state and no newlib; anything that needs libnx
 * goes to the service thread through o2n_gfx_call.
 *
 * Signatures follow the mangled names. Results are nn::Result, a 32-bit value
 * returned in w0. Errors use libnx's result codes, because libnx is what
 * implements the functions here.
 */

O2nGfxRuntime g_o2n_gfx;

#define RC_BAD_INPUT MAKERESULT(Module_Libnx, LibnxError_BadInput)
#define RC_NOT_INITIALIZED MAKERESULT(Module_Libnx, LibnxError_NotInitialized)
/* A second layer: the runtime has one, the application's default layer. */
#define RC_ONE_LAYER MAKERESULT(Module_Libnx, LibnxError_AlreadyInitialized)
/* The service thread did not finish an operation in time. */
#define RC_TIMED_OUT MAKERESULT(Module_Kernel, KernelError_TimedOut)

/* --- locks and the service mailbox ---------------------------------------- */

static void wait_while(uint32_t *addr, uint32_t value)
{
    svcWaitForAddress(addr, ArbitrationType_WaitIfEqual, (s32)value, -1);
}

static void wake(uint32_t *addr, s32 count)
{
    svcSignalToAddress(addr, SignalType_Signal, 0, count);
}

static void lock(uint32_t *l)
{
    for (;;) {
        uint32_t free_ = 0;
        if (__atomic_compare_exchange_n(l, &free_, 1, false, __ATOMIC_ACQUIRE,
                                        __ATOMIC_RELAXED)) {
            return;
        }
        wait_while(l, 1);
    }
}

/* A hard fault cannot be cleared by recovery from a scoped timeout. */
enum { GFX_READY, GFX_STUCK_SOFT, GFX_STUCK_HARD };
static uint32_t g_stuck;

static bool stuck(void)
{
    return __atomic_load_n(&g_stuck, __ATOMIC_ACQUIRE) != GFX_READY;
}

static CallerBoost boost_caller(void);

/* Boost once across contention for the mailbox and the service reply. */
static bool lock_mailbox(uint32_t *l, CallerBoost *boosted)
{
    for (;;) {
        if (stuck()) {
            return false;
        }
        uint32_t free_ = 0;
        if (__atomic_compare_exchange_n(l, &free_, 1, false, __ATOMIC_ACQUIRE,
                                        __ATOMIC_RELAXED)) {
            return true;
        }
        if (boosted->before < 0) {
            *boosted = boost_caller();
        }
        wait_while(l, 1);
    }
}

static void unlock(uint32_t *l)
{
    __atomic_store_n(l, 0, __ATOMIC_RELEASE);
    wake(l, 1);
}

enum { MB_IDLE = 0, MB_REQUEST, MB_DONE };

typedef struct {
    uint32_t lock;
    uint32_t state;
    uint32_t op;
    uint32_t result;
    uint64_t arg[2];
    uint32_t seq; /* requests so far (o2n_gfx_peek) */
    u64 deadline; /* the tick the caller gives up at */
} Mailbox;

static Mailbox g_mb __attribute__((aligned(64)));

static void mark_stuck_soft(void)
{
    uint32_t ready = GFX_READY;
    __atomic_compare_exchange_n(&g_stuck, &ready, GFX_STUCK_SOFT, false,
                                __ATOMIC_RELEASE, __ATOMIC_RELAXED);
    /* Change the wait word before waking a contender about to sleep. */
    __atomic_store_n(&g_mb.lock, 2, __ATOMIC_RELEASE);
    wake(&g_mb.lock, -1);
}

void o2n_gfx_mark_stuck(void)
{
    __atomic_store_n(&g_stuck, GFX_STUCK_HARD, __ATOMIC_RELEASE);
    mark_stuck_soft();
}

/* The service thread's doorbell: every request and every piece of queued
   NVN work (nvn.c, posted queue work) adds one and wakes it. The service
   thread reads it before it looks for work and sleeps only while it is
   unchanged, so neither kind of wake-up can be lost. */
static uint32_t g_bell __attribute__((aligned(64)));

static void ring_bell(void)
{
    __atomic_add_fetch(&g_bell, 1, __ATOMIC_SEQ_CST);
    wake(&g_bell, -1);
}

/* How long a caller polls for the service thread's answer before it blocks. */
#define CALL_SPIN_NS 20000ULL
/* Then it waits in slices of this, and a gap between two looks longer than
   a slice and this was a pause of the whole process (not counted). */
#define CALL_WAIT_SLICE_NS 500000000ULL
#define CALL_PAUSED_GAP_NS 1000000000ULL

/*
 * A caller that blocks in o2n_gfx_call gives up its core, which the console
 * never makes it do: there the NVN call runs in the calling thread. Woken, it
 * queues behind any busy thread of its own priority on its core, and Horizon
 * time-slices only priority 59 (mesosphere KScheduler), so it can wait until
 * that thread blocks: a game's main thread stays woken but not running while
 * a loading worker of the same priority on its core runs. So the caller waits
 * one priority step higher: its wake-up preempts such a thread, and back at its
 * own priority while running it keeps the core (a running thread whose
 * priority changes stays at the front of its queue, KPriorityQueue::
 * ChangePriority). The kernel reports the effective priority, which
 * can be inherited. Restore the game's requested priority when known.
 */
#endif
static bool g_own_prio = true;

void o2n_gfx_set_caller_priority(bool own)
{
    g_own_prio = own;
}

/* The highest priority number a caller waits at with caller_priority = own:
   one step above the game's main thread. */
static int32_t wait_floor(void)
{
    return g_o2n_gate.main_prio > 1 ? g_o2n_gate.main_prio - 1 : INT32_MAX;
}

static CallerBoost boost_to(int32_t floor)
{
    static bool told;
    static int32_t g_boost_min;
    s32 prio = -1;
    if (R_FAILED(svcGetThreadPriority(&prio, CUR_THREAD_HANDLE)) || prio <= 0) {
        return (CallerBoost){-1, -1};
    }
    s32 to = prio - 1 < floor ? prio - 1 : floor;
    int32_t min_prio = __atomic_load_n(&g_boost_min, __ATOMIC_RELAXED);
    if (to < min_prio) {
        to = min_prio;
    }
    if (to >= prio) {
        return (CallerBoost){-1, -1};
    }
    Result rc = svcSetThreadPriority(CUR_THREAD_HANDLE, (u32)to);
    if (R_FAILED(rc)) {
        if (rc == 0xe001u && to + 1 > min_prio) {
            __atomic_store_n(&g_boost_min, to + 1, __ATOMIC_RELAXED);
        }
        if (!__atomic_exchange_n(&told, true, __ATOMIC_RELAXED)) {
            O2N_INFO("gfx: a caller waiting for the service thread keeps priority %d (raising it "
                     "failed: 0x%x)", (int)prio, (unsigned)rc);
        }
        return (CallerBoost){-1, -1};
    }
    return (CallerBoost){prio, to};
}

static CallerBoost boost_caller(void)
{
    return boost_to(g_own_prio && o2n_gate_own_priority(NULL) >= 0 ? wait_floor() : INT32_MAX);
}

/* Raise low-priority workers before they can hold up mailbox waiters. */
static CallerBoost boost_low(void)
{
    if (!g_own_prio || g_o2n_gate.main_prio <= 1) {
        return (CallerBoost){-1, -1};
    }
    int32_t own = o2n_gate_own_priority(NULL);
    return own > g_o2n_gate.main_prio + 1
               ? boost_to(wait_floor()) : (CallerBoost){-1, -1};
}

static void unboost_caller(CallerBoost boost)
{
    int32_t prio = boost.before;
    if (prio < 0) {
        return;
    }
    int32_t own = g_own_prio ? o2n_gate_own_priority(NULL) : -1;
    if (own >= 0) {
        /* A game SetThreadPriority may race the restore. Bound the retries. */
        for (unsigned i = 0; own >= 0 && i < 4; i++) {
            svcSetThreadPriority(CUR_THREAD_HANDLE, (u32)own);
            int32_t again = o2n_gate_own_priority(NULL);
            if (again == own) {
                break;
            }
            own = again;
        }
        return;
    }
    /* The handle may have closed during the wait. Undo only our exact boost. */
    s32 now = -1;
    if (R_SUCCEEDED(svcGetThreadPriority(&now, CUR_THREAD_HANDLE)) && now == boost.target) {
        svcSetThreadPriority(CUR_THREAD_HANDLE, (u32)prio);
    }
}

#ifndef O2N_THREAD_TEST
/* A call that takes longer than this is logged (SLOW_CALL_LINES at most):
   the wait for the mailbox and for the answer, to tell a busy service
   thread from a caller that did not get its core back. */
#define SLOW_CALL_MS 100u
#define SLOW_CALL_LINES 32u

static void note_slow_call(uint32_t op, u64 t0, u64 t_locked, u64 t_done, int32_t boosted)
{
    static uint32_t lines;
    uint64_t total = armTicksToNs(t_done - t0) / 1000000ull;
    if (total < SLOW_CALL_MS || __atomic_fetch_add(&lines, 1, __ATOMIC_RELAXED) >= SLOW_CALL_LINES) {
        return;
    }
    u64 tid = 0;
    s32 prio = -1;
    svcGetThreadId(&tid, CUR_THREAD_HANDLE);
    svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
    O2N_INFO("gfx: a service call took %lu ms: %lu ms waiting for the mailbox, %lu ms for the "
             "answer (operation %u, thread %lu, priority %d%s)",
             (unsigned long)total, (unsigned long)(armTicksToNs(t_locked - t0) / 1000000ull),
             (unsigned long)(armTicksToNs(t_done - t_locked) / 1000000ull), op,
             (unsigned long)tid, (int)prio, boosted >= 0 ? ", raised while waiting" : "");
}

static uint32_t gfx_call(uint32_t op, uint64_t arg0, uint64_t arg1, uint32_t timeout_ms,
                         bool scoped)
{
    if (op == O2N_GFX_OP_RUN && !arg0) {
        return RC_BAD_INPUT;
    }
    if (!__atomic_load_n(&g_o2n_gfx.ready, __ATOMIC_ACQUIRE)) {
        return RC_NOT_INITIALIZED;
    }
    u64 t0 = armGetSystemTick();
    CallerBoost boosted = boost_low();
    if (!lock_mailbox(&g_mb.lock, &boosted)) {
        unboost_caller(boosted);
        return RC_TIMED_OUT;
    }
    g_mb.op = op;
    g_mb.arg[0] = arg0;
    g_mb.arg[1] = arg1;
    g_mb.seq++;
    u64 start = armGetSystemTick();
    u64 deadline = start + armNsToTicks((u64)timeout_ms * 1000000ULL);
    g_mb.deadline = deadline;
    __atomic_store_n(&g_mb.state, MB_REQUEST, __ATOMIC_RELEASE);
    ring_bell();
    u64 spin_end = start + armNsToTicks(CALL_SPIN_NS);
    u64 slice = armNsToTicks(CALL_WAIT_SLICE_NS);
    u64 last = start;
    bool blocked = boosted.before >= 0;
    bool timed_out = false;
    uint32_t s;
    while ((s = __atomic_load_n(&g_mb.state, __ATOMIC_ACQUIRE)) != MB_DONE) {
        u64 now = armGetSystemTick();
        /* A wait lasts one slice at most: a much longer gap is time the
           process did not run (paused at the HOME menu or in sleep mode),
           which does not count against the timeout. */
        if (now - last > slice + armNsToTicks(CALL_PAUSED_GAP_NS)) {
            deadline += now - last;
        }
        last = now;
        if (!timed_out && now >= deadline) {
            /* The mailbox stays locked; waiters see the flag and give up. */
            mark_stuck_soft();
            O2N_ERR("gfx: operation %u did not finish in %u ms (%u frames presented so far); "
                    "presenting is stuck, later graphics service calls fail",
                    op, timeout_ms, __atomic_load_n(&g_o2n_gfx.frames, __ATOMIC_RELAXED));
            if (!scoped) {
                unboost_caller(boosted);
                return RC_TIMED_OUT;
            }
            timed_out = true;
        }
        if (!timed_out && now < spin_end) {
            __asm__ volatile("yield");
            continue;
        }
        if (!blocked) {
            blocked = true;
            boosted = boost_caller();
        }
        u64 left = deadline - now;
        svcWaitForAddress(&g_mb.state, ArbitrationType_WaitIfEqual, (s32)s,
                          timed_out ? -1 : (s64)armTicksToNs(left < slice ? left : slice));
    }
    uint32_t rc = g_mb.result;
    __atomic_store_n(&g_mb.state, MB_IDLE, __ATOMIC_RELAXED);
    uint32_t soft = GFX_STUCK_SOFT;
    if (timed_out && __atomic_compare_exchange_n(&g_stuck, &soft, GFX_READY, false,
                                                  __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        /* Only a soft timeout can be recovered. */
        __atomic_store_n(&g_mb.lock, 0, __ATOMIC_RELEASE);
        wake(&g_mb.lock, -1);
        O2N_INFO("gfx: operation %u completed after timeout; graphics service recovered", op);
        timed_out = false;
    } else if (!stuck()) {
        unlock(&g_mb.lock);
    }
    unboost_caller(boosted);
    note_slow_call(op, t0, start, armGetSystemTick(), boosted.before);
    return timed_out ? RC_TIMED_OUT : rc;
}

uint32_t o2n_gfx_call(uint32_t op, uint64_t arg0, uint64_t arg1, uint32_t timeout_ms)
{
    return gfx_call(op, arg0, arg1, timeout_ms, op == O2N_GFX_OP_RUN && arg1 != 0);
}

bool o2n_gfx_stuck(void)
{
    return stuck();
}

int32_t o2n_gfx_boost(void)
{
    CallerBoost boost = boost_caller();
    /* Keep both priorities in the waiter's token for an exact restore. */
    return boost.before < 0 ? -1 : boost.before | (boost.target << 8);
}

void o2n_gfx_unboost(int32_t prio)
{
    if (prio >= 0) {
        unboost_caller((CallerBoost){prio & 255, prio >> 8});
    }
}

bool o2n_gfx_busy(uint32_t *op)
{
    *op = __atomic_load_n(&g_mb.op, __ATOMIC_RELAXED);
    return stuck() || __atomic_load_n(&g_mb.lock, __ATOMIC_ACQUIRE) != 0 || o2n_nvn_post_busy();
}

uint32_t o2n_gfx_run(O2nGfxFn fn, void *ctx, uint32_t timeout_ms)
{
    return gfx_call(O2N_GFX_OP_RUN, (uint64_t)(uintptr_t)fn, (uint64_t)(uintptr_t)ctx,
                    timeout_ms, ctx != NULL);
}

uint32_t o2n_gfx_run_scoped(O2nGfxFn fn, void *ctx, uint32_t timeout_ms)
{
    return gfx_call(O2N_GFX_OP_RUN, (uint64_t)(uintptr_t)fn, (uint64_t)(uintptr_t)ctx,
                    timeout_ms, true);
}

void o2n_gfx_kick(void)
{
    ring_bell();
}

uint32_t o2n_gfx_bell(void)
{
    return __atomic_load_n(&g_bell, __ATOMIC_SEQ_CST);
}

bool o2n_gfx_wait_bell(uint32_t seen, uint64_t timeout_ns)
{
    if (__atomic_load_n(&g_bell, __ATOMIC_SEQ_CST) != seen) {
        return true;
    }
    Result rc = svcWaitForAddress(&g_bell, ArbitrationType_WaitIfEqual, (s32)seen,
                                  timeout_ns == UINT64_MAX ? -1 : (s64)timeout_ns);
    return rc != RC_TIMED_OUT;
}

uint32_t o2n_gfx_peek(uint64_t arg[2], uint32_t *seq)
{
    if (!arg || !seq || __atomic_load_n(&g_mb.state, __ATOMIC_ACQUIRE) != MB_REQUEST) {
        return O2N_GFX_OP_NONE;
    }
    arg[0] = g_mb.arg[0];
    arg[1] = g_mb.arg[1];
    *seq = g_mb.seq;
    return g_mb.op;
}

uint64_t o2n_gfx_call_left_ns(void)
{
    if (__atomic_load_n(&g_mb.state, __ATOMIC_ACQUIRE) != MB_REQUEST) {
        return UINT64_MAX;
    }
    const u64 now = armGetSystemTick();
    return now < g_mb.deadline ? armTicksToNs(g_mb.deadline - now) : 0;
}

void o2n_gfx_serve_done(uint32_t result)
{
    g_mb.result = result;
    __atomic_store_n(&g_mb.state, MB_DONE, __ATOMIC_RELEASE);
    wake(&g_mb.state, -1);
}

/* --- first-call log -------------------------------------------------------- */

enum {
    H_INIT_GRAPHICS,
    H_SET_ALLOCATOR,
    H_NVN_BOOTSTRAP,
    H_VI_INITIALIZE,
    H_VI_FINALIZE,
    H_VI_OPEN_DEFAULT_DISPLAY,
    H_VI_CLOSE_DISPLAY,
    H_VI_CREATE_LAYER,
    H_VI_DESTROY_LAYER,
    H_VI_GET_NATIVE_WINDOW,
    H_VI_SET_VRR,
    H_VI_HDR_EXTENDED,
    H_VI_HDR_STANDARD,
    H_VI_HDR_GAMUT,
    H_VI_HDR_GAMUT_CLEAR,
    H_VI_HDR_TONE,
    H_VI_HDR_TONE_CLEAR,
    H_VI_SWAP_EXT_CLEAR,
    H_VI_HDR_STATUS,
    H_VI_VRR_SUPPORTED,
    H_NV_INIT_CHECK,
    H_VI_BUFFER_MAX,
    H_VI_SWAP_EXT,
    H_VI_HDR_PAPER_WHITE,
    H_VI_VSYNC_EVENT,
    H_VI_LATEST_FRAME,
    H_VI_FRAME_HISTORY,
    H_VI_CREATE_LAYER_SIZE,
    H_VI_CREATE_LAYER_SETTINGS,
    H_CHAT_GSV_INITIALIZE,
    H_IMPLEMENTED,
    H_OUTPUT_ERROR = O2N_HOOK_TABLE_MAX - 3,
    H_OUTPUT_STATS,
    H_OUTPUT_GAIN,
};

static uint64_t g_called[(O2N_HOOK_TABLE_MAX + 63) / 64];

static bool first_call(uint32_t idx)
{
    uint64_t bit = 1ULL << (idx % 64);
    return !(__atomic_fetch_or(&g_called[idx / 64], bit, __ATOMIC_RELAXED) & bit);
}

/* Logs who called hook idx the first time. fp is the hook's own frame, whose
   record holds the game caller's return address. */
static void note_first(uint32_t idx, uint64_t fp)
{
    O2N_INFO("gfx: first call of %s; backtrace:", g_o2n_gfx_hooks[idx].name);
    o2n_gate_log_backtrace(O2N_LOG_INFO, fp);
}

#define FIRST_CALL(idx)                                                                            \
    do {                                                                                           \
        if (first_call(idx)) {                                                                     \
            note_first(idx, (uint64_t)(uintptr_t)__builtin_frame_address(0));                      \
        }                                                                                          \
    } while (0)

/* The game's layer, created at the first graphics call that needs it. */
static uint32_t open_layer(const char *from)
{
    uint32_t rc = o2n_gfx_call(O2N_GFX_OP_OPEN_LAYER, 0, 0, O2N_GFX_OPEN_TIMEOUT_MS);
    if (rc) {
        O2N_ERR("gfx: opening the game layer (for %s): 0x%x", from, rc);
    }
    return rc;
}

/* --- nv -------------------------------------------------------------------- */

static struct {
    void *(*alloc)(size_t size, size_t align, void *user);
    void (*free)(void *p, void *user);
    void *(*realloc)(void *p, size_t size, void *user);
    void *user;
} g_allocator;

static bool g_nv_initialized; /* the game called nv::InitializeGraphics */

/* nv::InitializeGraphics(void*, unsigned long). On Switch 1 the memory
   becomes the nv service's transfer memory. The runtime opened nvdrv at boot
   with its own transfer memory, so the block is only recorded. */
static void hk_initialize_graphics(void *mem, size_t size)
{
    FIRST_CALL(H_INIT_GRAPHICS);
    __atomic_store_n(&g_nv_initialized, true, __ATOMIC_RELEASE);
    O2N_INFO("nv::InitializeGraphics(0x%lx, 0x%lx): %s", (unsigned long)(uintptr_t)mem,
             (unsigned long)size,
             g_o2n_gfx.ready ? "graphics run on the Switch 1 nv service, open since boot"
                             : "graphics did NOT start at boot (see above); calls will fail");
}

/* nv::InitCheck(). The SDK stops the game unless nv::InitializeGraphics has
   set the SDK's graphics state, which the hook above replaces and so never
   sets. The Switch 2 movie library calls it before each video decoder. The
   check passes when the game called nv::InitializeGraphics and the
   runtime's graphics started at boot; otherwise the game stops, as with the
   SDK, and the log says why. */
static void hk_nv_init_check(void)
{
    FIRST_CALL(H_NV_INIT_CHECK);
    bool init = __atomic_load_n(&g_nv_initialized, __ATOMIC_ACQUIRE);
    if (init && g_o2n_gfx.ready) {
        return;
    }
    uint64_t fp = (uint64_t)(uintptr_t)__builtin_frame_address(0);
    uint64_t lr = (uint64_t)(uintptr_t)__builtin_return_address(0);
    char where[48];
    o2n_gate_describe(lr, where, sizeof(where));
    O2N_ERR("nv::InitCheck from %s: %s; the SDK stops the game here, and so does the runtime",
            where,
            !init ? "the game has not called nv::InitializeGraphics"
                  : "the runtime's graphics did not start at boot (see above)");
    o2n_gate_log_backtrace(O2N_LOG_ERROR, fp);
    o2n_gate_stop_what(O2N_STOP_BREAK, 0, H_NV_INIT_CHECK, lr, "nv::InitCheck");
    o2n_gate_park();
}

/* nv::SetGraphicsAllocator(alloc, free, realloc, user). Recorded only: these
   are game functions and expect the game's thread state, so the service
   thread never calls them. */
static void hk_set_graphics_allocator(void *(*a)(size_t, size_t, void *),
                                      void (*f)(void *, void *),
                                      void *(*r)(void *, size_t, void *), void *user)
{
    FIRST_CALL(H_SET_ALLOCATOR);
    g_allocator.alloc = a;
    g_allocator.free = f;
    g_allocator.realloc = r;
    g_allocator.user = user;
    O2N_INFO("nv::SetGraphicsAllocator: recorded (not used yet)");
}

/* --- NVN ------------------------------------------------------------------- */

#define NVN_NAME_MAX 64

static char g_nvn_names[O2N_NVN_STUBS][NVN_NAME_MAX];
static uint32_t g_nvn_count;
static uint32_t g_nvn_lock;
static bool g_nvn_full_logged;

/* The function pointer the game gets for an NVN name: the runtime's function
   (o2n_nvn_lookup), or else a stub of its own, which names the function and
   stops the game when it is called. */
static void *hk_nvn_get_proc_address(const void *device, const char *name);
static uint32_t g_nvn_real;

static void *nvn_proc(const char *name)
{
    void *fn = o2n_nvn_lookup(name);
    if (fn) {
        __atomic_add_fetch(&g_nvn_real, 1, __ATOMIC_RELAXED);
        return fn;
    }
    if (o2n_strcmp(name, "nvnDeviceGetProcAddress") == 0) {
        return (void *)(uintptr_t)&hk_nvn_get_proc_address;
    }
    size_t len = o2n_strlen(name);
    if (len == 0 || len >= NVN_NAME_MAX) {
        O2N_ERR("NVN: refusing a function name of %u bytes", (unsigned)len);
        return NULL;
    }
    lock(&g_nvn_lock);
    uint32_t i;
    for (i = 0; i < g_nvn_count; i++) {
        if (o2n_strcmp(g_nvn_names[i], name) == 0) {
            break;
        }
    }
    if (i == g_nvn_count) {
        if (g_nvn_count == O2N_NVN_STUBS) {
            unlock(&g_nvn_lock);
            if (!g_nvn_full_logged) {
                g_nvn_full_logged = true;
                O2N_ERR("NVN: more than %u function names; %s gets NULL", O2N_NVN_STUBS, name);
            }
            return NULL;
        }
        o2n_strlcpy(g_nvn_names[i], name, NVN_NAME_MAX);
        g_nvn_count++;
        O2N_DEBUG("NVN: %s -> stub %u", name, i);
    }
    unlock(&g_nvn_lock);
    return (void *)(uintptr_t)(o2n_nvn_missing_stubs + i * O2N_NVN_STUB_BYTES);
}

static void *hk_nvn_get_proc_address(const void *device, const char *name)
{
    (void)device;
    return name ? nvn_proc(name) : NULL;
}

/* nvnBootstrapLoader(const char*): the game's way into NVN. */
static void *hk_nvn_bootstrap_loader(const char *name)
{
    FIRST_CALL(H_NVN_BOOTSTRAP);
    O2N_INFO("nvnBootstrapLoader(\"%.63s\")", name ? name : "(null)");
    if (!__atomic_load_n(&g_o2n_gfx.window, __ATOMIC_ACQUIRE)) {
        open_layer("nvnBootstrapLoader");
    }
    if (!name) {
        return NULL;
    }
    if (o2n_strcmp(name, "nvnDeviceGetProcAddress") == 0) {
        return (void *)(uintptr_t)&hk_nvn_get_proc_address;
    }
    return o2n_strncmp(name, "nvn", 3) == 0 ? nvn_proc(name) : NULL;
}

void o2n_nvn_missing(uint32_t idx, uint64_t lr, uint64_t fp) __attribute__((noreturn));
void o2n_nvn_missing(uint32_t idx, uint64_t lr, uint64_t fp)
{
    const char *name = idx < __atomic_load_n(&g_nvn_count, __ATOMIC_ACQUIRE) ? g_nvn_names[idx]
                                                                             : "?";
    char where[48];
    o2n_gate_describe(lr, where, sizeof(where));
    O2N_ERR("NVN: the game called %s, which is not implemented yet (it looked up %u NVN "
            "functions the runtime does not have, and got %u implemented ones); called from %s",
            name, g_nvn_count, __atomic_load_n(&g_nvn_real, __ATOMIC_RELAXED), where);
    o2n_gate_log_backtrace(O2N_LOG_ERROR, fp);
    /* The looked-up names, in lookup order: the NVN surface this game uses. */
    char line[160];
    size_t len = 0;
    uint32_t n = __atomic_load_n(&g_nvn_count, __ATOMIC_ACQUIRE);
    for (uint32_t i = 0; i < n; i++) {
        size_t w = o2n_strlen(g_nvn_names[i]);
        if (len && len + 1 + w >= sizeof(line)) {
            O2N_INFO("NVN looked up:%s", line);
            len = 0;
        }
        len += (size_t)o2n_snprintf(line + len, sizeof(line) - len, " %s", g_nvn_names[i]);
    }
    if (len) {
        O2N_INFO("NVN looked up:%s", line);
    }
    o2n_gate_stop_what(O2N_STOP_UNIMPLEMENTED, 2, idx, lr, name);
    o2n_gate_park();
}

/* --- nn::vi ---------------------------------------------------------------- */

/* Handles the game holds. Opaque to it; only these hooks look inside. */
typedef struct {
    uint32_t magic;
} Handle_;

static Handle_ g_display = {0x4F32444Fu};
static Handle_ g_layer = {0x4F32434Cu};
static uint32_t g_vi_users, g_display_opens;
static bool g_layer_taken;
static O2nViHistory g_history;

static void hk_vi_initialize(void)
{
    FIRST_CALL(H_VI_INITIALIZE);
    uint32_t n = __atomic_add_fetch(&g_vi_users, 1, __ATOMIC_RELAXED);
    O2N_INFO("nn::vi::Initialize (users %u): the vi session is open since boot", n);
}

static void hk_vi_finalize(void)
{
    FIRST_CALL(H_VI_FINALIZE);
    uint32_t n = g_vi_users ? __atomic_sub_fetch(&g_vi_users, 1, __ATOMIC_RELAXED) : 0;
    O2N_INFO("nn::vi::Finalize (users %u)", n);
}

static uint32_t hk_vi_open_default_display(void **out)
{
    FIRST_CALL(H_VI_OPEN_DEFAULT_DISPLAY);
    if (!out) {
        return RC_BAD_INPUT;
    }
    if (!g_o2n_gfx.ready) {
        O2N_ERR("nn::vi::OpenDefaultDisplay: graphics did not start at boot");
        return RC_NOT_INITIALIZED;
    }
    __atomic_add_fetch(&g_display_opens, 1, __ATOMIC_RELAXED);
    *out = &g_display;
    O2N_INFO("nn::vi::OpenDefaultDisplay: the application's Switch 1 display");
    return 0;
}

/* nn::vi::QueryDisplayBufferMaxResolution(BufferMaxResolution *, const
   Display *). The SDK answers only for its own default display and returns
   0x272 for any other, so with the runtime's display a game cannot learn
   the largest buffer the screen takes. The answer is the picture the
   runtime presents: 1280x720, or 1920x1080 docked with docked_output =
   1080. The values (0 for 1280x720, 1 for 1920x1080; 2 and 3 for
   2560x1440 and 3840x2160) are those a game's frame size code compares
   against; it caps its frame size to the answer. */
static uint32_t hk_vi_buffer_max(uint32_t *out, const void *display)
{
    FIRST_CALL(H_VI_BUFFER_MAX);
    if (!out) {
        return RC_BAD_INPUT;
    }
    if (display != &g_display) {
        return 0x272; /* the SDK's answer for a display that is not its default one */
    }
    bool big = o2n_ipc_operation_mode() == 1 && g_o2n_gfx.docked_output == 1080;
    uint32_t v = big ? 1 : 0;
    static uint32_t last = ~0u;
    if (__atomic_exchange_n(&last, v, __ATOMIC_RELAXED) != v) {
        O2N_INFO("nn::vi::QueryDisplayBufferMaxResolution: %s (the picture the runtime "
                 "presents)",
                 big ? "1920x1080" : "1280x720");
    }
    *out = v;
    return 0;
}

/* nn::vi::GetDisplayVsyncEvent(SystemEventType *, Display *). The SDK
   answers 0xc72 for any display but its own default one, leaving the event
   unset, and a game may then wait on it whenever its frame interval is not
   2 (60 fps). The runtime gets the default display's vsync event from vi and
   attaches it to the game's event as the Switch 1 SDK does (AutoClear); the
   runtime keeps the handle (not managed), so it is the same for every call. */
typedef void (*AttachEventFn)(void *ev, uint32_t handle, bool managed, int clear_mode);
static uint64_t g_attach_event;

void o2n_gfx_set_attach_event(uint64_t fn)
{
    g_attach_event = fn;
}

static uint32_t hk_vi_vsync_event(void *ev, const void *display)
{
    FIRST_CALL(H_VI_VSYNC_EVENT);
    if (display != &g_display) {
        return 0xc72; /* the SDK's answer for a display that is not its default one */
    }
    if (!ev || !g_attach_event) {
        O2N_ERR("nn::vi::GetDisplayVsyncEvent: %s",
                ev ? "the game has no nn::os::AttachReadableHandleToSystemEvent" : "no event");
        return RC_BAD_INPUT;
    }
    uint32_t handle = 0;
    uint32_t rc = o2n_gfx_run(o2n_gfx_vsync_handle, &handle, O2N_GFX_OPEN_TIMEOUT_MS);
    if (rc) {
        O2N_ERR("nn::vi::GetDisplayVsyncEvent: no vsync event from vi (0x%x)", rc);
        return rc;
    }
    ((AttachEventFn)(uintptr_t)g_attach_event)(ev, handle, false, 1);
    O2N_INFO("nn::vi::GetDisplayVsyncEvent: the display's vsync event");
    return 0;
}

/* A single hardware output with an optional, independently paced virtual
   companion (no second speaker endpoint on this machine). The SDK writes
   planar float frames. Keep all libnx calls and DMA buffers on the service
   side. Never pass a guest buffer or a stack request through the mailbox. */
typedef struct {
    void *owner, *event;
    unsigned state, channels, capacity;
    uint64_t until;
} OutputStream;

static OutputStream g_primary, g_aux;
static uint64_t g_destroy_event;
static O2nOutputRequest g_output;
static bool g_output_busy;

void o2n_gfx_enable_audio(uint64_t destroy_event)
{
    g_destroy_event = destroy_event;
}

static OutputStream *output_find(void *owner)
{
    if (!owner) {
        return NULL;
    }
    if (__atomic_load_n(&g_primary.owner, __ATOMIC_ACQUIRE) == owner) {
        return &g_primary;
    }
    return __atomic_load_n(&g_aux.owner, __ATOMIC_ACQUIRE) == owner ? &g_aux : NULL;
}

static bool output_enter(void)
{
    /* A timed-out request can still be executing on the service thread. */
    if (o2n_gfx_stuck()) {
        return false;
    }
    return !__atomic_exchange_n(&g_output_busy, true, __ATOMIC_ACQUIRE);
}

static void output_leave(void)
{
    if (!o2n_gfx_stuck()) {
        __atomic_store_n(&g_output_busy, false, __ATOMIC_RELEASE);
    }
}

static uint32_t output_call(O2nOutputOp op)
{
    g_output.op = op;
    uint32_t rc = o2n_gfx_run(o2n_output_service, &g_output, O2N_GFX_OPEN_TIMEOUT_MS);
    if (rc && first_call(H_OUTPUT_ERROR)) {
        O2N_ERR("audio: audout operation %u failed (0x%x)", op, rc);
    }
    return rc;
}

static uint32_t output_open_event(void **owner, void *ev, void *work, uint64_t bytes,
                                  const char *name, const O2nOutputFormat *f, int n, int threshold)
{
    (void)name;
    if (!g_destroy_event || !g_attach_event || !owner || !ev || !work || !bytes ||
        !o2n_output_supported(f, n) || threshold < 0 || threshold > n || !output_enter()) {
        return o2n_s2_audio_open_stream();
    }
    uint32_t rc = 0xa99;
    if (!g_primary.owner && !output_find(owner)) {
        g_output.capacity = n;
        rc = output_call(O2N_OUT_OPEN);
        if (!rc) {
            ((AttachEventFn)(uintptr_t)g_attach_event)(ev, g_output.event, true, 1);
            g_primary.event = ev;
            g_primary.capacity = n;
            g_primary.channels = f->channels;
            g_primary.state = 1;
            *owner = work;
            __atomic_store_n(&g_primary.owner, owner, __ATOMIC_RELEASE);
            O2N_INFO("audio: audout stereo, %u input channels, %d frames, threshold %d",
                     f->channels, n, threshold);
        }
    }
    output_leave();
    return rc;
}

static uint32_t output_open(void **owner, void *work, uint64_t bytes, const char *name,
                            const O2nOutputFormat *f, int n)
{
    (void)name;
    if (!g_destroy_event || !owner || !work || !bytes || !o2n_output_supported(f, n) ||
        !output_enter()) {
        return o2n_s2_audio_open_stream();
    }
    uint32_t rc = 0xa99;
    if (g_primary.owner && !g_aux.owner && !output_find(owner)) {
        g_aux.capacity = n;
        g_aux.channels = f->channels;
        g_aux.until = 0;
        g_aux.state = 1;
        *owner = work;
        __atomic_store_n(&g_aux.owner, owner, __ATOMIC_RELEASE);
        O2N_INFO("audio: auxiliary virtual output timed without playback");
        rc = 0;
    }
    output_leave();
    return rc;
}

static unsigned output_state(void *owner)
{
    OutputStream *s = output_find(owner);
    return s ? __atomic_load_n(&s->state, __ATOMIC_ACQUIRE) : 0;
}

static void output_control(void **owner, O2nOutputOp op)
{
    if (!output_enter()) {
        return;
    }
    OutputStream *s = output_find(owner);
    if (s && (s == &g_aux || !output_call(op))) {
        if (op == O2N_OUT_CLOSE) {
            if (s->event) {
                ((void (*)(void *))(uintptr_t)g_destroy_event)(s->event);
            }
            *owner = NULL;
            __atomic_store_n(&s->owner, NULL, __ATOMIC_RELEASE);
        } else if (op == O2N_OUT_PURGE) {
            s->until = 0;
        } else {
            __atomic_store_n(&s->state, op == O2N_OUT_START ? 2 : 1, __ATOMIC_RELEASE);
        }
    }
    output_leave();
}

static void output_start(void **owner) { output_control(owner, O2N_OUT_START); }
static void output_stop(void **owner) { output_control(owner, O2N_OUT_STOP); }
static void output_close(void **owner) { output_control(owner, O2N_OUT_CLOSE); }
static void output_purge(void **owner) { output_control(owner, O2N_OUT_PURGE); }

static unsigned output_free(void *owner)
{
    if (!output_enter()) {
        return 0;
    }
    OutputStream *s = output_find(owner);
    unsigned free_frames = 0;
    if (s == &g_aux) {
        uint64_t now = armGetSystemTick();
        uint64_t used = s->until > now ? (s->until - now + 399) / 400 : 0;
        free_frames = used < s->capacity ? s->capacity - used : 0;
    } else if (s && !output_call(O2N_OUT_QUERY)) {
        free_frames = g_output.free_frames;
    }
    output_leave();
    return free_frames;
}

static int output_write(void *owner, const uint32_t *src, int n)
{
    if (!src || n <= 0 || n > O2N_OUTPUT_FRAMES || !output_enter()) {
        return 0;
    }
    OutputStream *s = output_find(owner);
    int written = 0;
    if (s == &g_aux) {
        uint64_t now = armGetSystemTick();
        uint64_t end = (s->until > now ? s->until : now) + 400u * n;
        if (end <= now + 400u * s->capacity) {
            s->until = end;
            written = n;
        }
    } else if (s) {
        o2n_output_convert(g_output.samples, src, n, s->channels);
        g_output.count = n;
        if (!output_call(O2N_OUT_WRITE)) {
            written = n;
        }
    }
    output_leave();
    return written;
}

/* The volume argument lives in s0. Keep unity gain and leave FP untouched. */
static void output_gain(void)
{
    if (first_call(H_OUTPUT_GAIN)) {
        O2N_INFO("audio: virtual stream gain fixed at unity");
    }
}

typedef struct {
    uint64_t counters[3];
} OutputStats;

static OutputStats output_stats(void)
{
    if (first_call(H_OUTPUT_STATS)) {
        O2N_INFO("audio: virtual stream statistics unavailable");
    }
    return (OutputStats){0};
}

static void hk_vi_close_display(void *display)
{
    FIRST_CALL(H_VI_CLOSE_DISPLAY);
    if (display != &g_display || !g_display_opens) {
        O2N_ERR("nn::vi::CloseDisplay(0x%lx): not an open display",
                (unsigned long)(uintptr_t)display);
        return;
    }
    __atomic_sub_fetch(&g_display_opens, 1, __ATOMIC_RELAXED);
    O2N_INFO("nn::vi::CloseDisplay");
}

/* The game's layer, the application's Switch 1 layer, for every CreateLayer
   overload: one at a time. from names the overload in the log. */
static uint32_t create_layer(void **out, void *display, const char *from)
{
    if (!out || display != &g_display) {
        return RC_BAD_INPUT;
    }
    if (!g_o2n_gfx.ready) {
        return RC_NOT_INITIALIZED;
    }
    bool expected = false;
    if (!__atomic_compare_exchange_n(&g_layer_taken, &expected, true, false, __ATOMIC_ACQ_REL,
                                     __ATOMIC_ACQUIRE)) {
        O2N_ERR("%s: a second layer; the runtime has one (the application's)", from);
        return RC_ONE_LAYER;
    }
    o2n_vi_publish(&g_history, 0, 0);
    uint32_t rc = open_layer(from);
    if (rc) {
        __atomic_store_n(&g_layer_taken, false, __ATOMIC_RELEASE);
        return rc;
    }
    O2N_INFO("%s: the application's Switch 1 layer", from);
    *out = &g_layer;
    return 0;
}

static uint32_t hk_vi_create_layer(void **out, void *display)
{
    FIRST_CALL(H_VI_CREATE_LAYER);
    return create_layer(out, display, "nn::vi::CreateLayer");
}

/* nn::vi::CreateLayer(Layer**, Display*, int, int): a layer for buffers of
   that size (SDL's window). The Switch 2 SDK's own code checks the display
   against its own, so the runtime's display fails there. The Switch 1
   layer keeps the runtime's size; the game draws into its own window
   textures, which NVN's window takes. */
static uint32_t hk_vi_create_layer_size(void **out, void *display, int width, int height)
{
    FIRST_CALL(H_VI_CREATE_LAYER_SIZE);
    O2N_INFO("nn::vi::CreateLayer: asked for %dx%d", width, height);
    return create_layer(out, display, "nn::vi::CreateLayer (with a size)");
}

/* nn::vi::CreateLayer(Layer**, Display*, const LayerCreationSettings*): as
   above, with the size and flags in a settings block. */
static uint32_t hk_vi_create_layer_settings(void **out, void *display, const uint32_t *settings)
{
    FIRST_CALL(H_VI_CREATE_LAYER_SETTINGS);
    if (settings) {
        O2N_INFO("nn::vi::CreateLayer: settings 0x%x 0x%x 0x%x", settings[0], settings[1],
                 settings[2]);
    }
    return create_layer(out, display, "nn::vi::CreateLayer (with settings)");
}

static void hk_vi_destroy_layer(void *layer)
{
    FIRST_CALL(H_VI_DESTROY_LAYER);
    if (layer != &g_layer) {
        O2N_ERR("nn::vi::DestroyLayer(0x%lx): not a layer", (unsigned long)(uintptr_t)layer);
        return;
    }
    /* Release the guest's layer token. NVN may still own the producer, and
       AM reuses this managed layer across guest CreateLayer/DestroyLayer. */
    __atomic_store_n(&g_layer_taken, false, __ATOMIC_RELEASE);
    O2N_INFO("nn::vi::DestroyLayer");
}

/* nn::vi::GetNativeWindow(void**, Layer*): the window handle the game passes
   to NVN's window builder. It is the runtime's NWindow. */
static uint32_t hk_vi_get_native_window(void **out, void *layer)
{
    FIRST_CALL(H_VI_GET_NATIVE_WINDOW);
    if (!out || layer != &g_layer || !g_layer_taken) {
        return RC_BAD_INPUT;
    }
    *out = __atomic_load_n(&g_o2n_gfx.window, __ATOMIC_ACQUIRE);
    if (!*out) {
        return RC_NOT_INITIALIZED;
    }
    O2N_INFO("nn::vi::GetNativeWindow: 0x%lx", (unsigned long)(uintptr_t)*out);
    return 0;
}

/* The SDK normally delegates these queries to vi2. Its dispatch table
   stays empty when the runtime owns the application layer. */
static uint32_t hk_vi_latest_frame(uint64_t *out, const void *layer)
{
    FIRST_CALL(H_VI_LATEST_FRAME);
    return o2n_vi_latest_frame(out, layer, &g_layer,
                               __atomic_load_n(&g_layer_taken, __ATOMIC_ACQUIRE),
                               __atomic_load_n(&g_o2n_gfx.game_frames, __ATOMIC_RELAXED),
                               RC_BAD_INPUT);
}

void o2n_gfx_vi_present(uint32_t number, uint64_t ticks)
{
    o2n_vi_publish(&g_history, number, ticks);
}

static int hk_vi_frame_history(void *out, int capacity, const void *layer)
{
    FIRST_CALL(H_VI_FRAME_HISTORY);
    return o2n_vi_history(&g_history, out, capacity, layer, &g_layer,
                          __atomic_load_n(&g_layer_taken, __ATOMIC_ACQUIRE));
}

/* The game declares that it can use variable refresh rate. The Switch 1 has
   no VRR, so there is nothing to set; the game does not read a result. */
static void hk_vi_set_vrr(void *display, bool enable)
{
    (void)display;
    if (first_call(H_VI_SET_VRR)) {
        O2N_INFO("nn::vi::SetDisplayVrrCapability(%d): no Switch 1 counterpart (no VRR); "
                 "ignored",
                 enable);
    }
}

/* nn::vi::SetLayerExtendedSwapInterval(Layer *, int, int): the Switch 2's
   present rate of a layer. A game calls it when its frame rate changes,
   with 1 and the new rate. Unhooked, the game's own SDK code would use the
   runtime's layer as an SDK layer. The runtime paces presents itself
   (fps_limit), so the call only logs its values (the first 8) and
   succeeds. */
static uint32_t hk_vi_swap_ext(void *layer, int32_t a, int32_t b)
{
    static uint32_t told;
    if (__atomic_fetch_add(&told, 1, __ATOMIC_RELAXED) < 8) {
        O2N_INFO("nn::vi::SetLayerExtendedSwapInterval(%s, %d, %d): the runtime paces "
                 "presents (fps_limit); logged only",
                 layer == (void *)&g_layer ? "the game's layer" : "another layer", a, b);
    }
    return 0;
}

/* nn::vi::ClearLayerExtendedSwapInterval(Layer *): back to the layer's
   normal present rate. The SDK's version jumps through a pointer that is
   0 on the Switch 1; the runtime paces presents itself (fps_limit), so it
   only logs. */
static void hk_vi_swap_ext_clear(void *layer)
{
    if (first_call(H_VI_SWAP_EXT_CLEAR)) {
        O2N_INFO("nn::vi::ClearLayerExtendedSwapInterval(%s): the runtime paces presents "
                 "(fps_limit); logged only",
                 layer == (void *)&g_layer ? "the game's layer" : "another layer");
    }
}

/* nn::vi::QueryDisplayHdrStatus(bool *, HdrOutputFormat *, uint16_t *, const
   Display *) and QueryDisplayVrrSupported(bool *, const Display *). The SDK
   answers only for its own display (0x272 for the runtime's). The Switch 1
   puts out neither HDR nor VRR: both answer no. The format and the third
   value are left as the game set them (no HDR output to describe). */
static uint32_t hk_vi_hdr_status(bool *on, void *format, uint16_t *value, const void *display)
{
    (void)format;
    (void)value;
    (void)display;
    if (!on) {
        return RC_BAD_INPUT;
    }
    *on = false;
    if (first_call(H_VI_HDR_STATUS)) {
        O2N_INFO("nn::vi::QueryDisplayHdrStatus: no HDR output on the Switch 1");
    }
    return 0;
}

static uint32_t hk_vi_vrr_supported(bool *out, const void *display)
{
    (void)display;
    if (!out) {
        return RC_BAD_INPUT;
    }
    *out = false;
    if (first_call(H_VI_VRR_SUPPORTED)) {
        O2N_INFO("nn::vi::QueryDisplayVrrSupported: no VRR on the Switch 1");
    }
    return 0;
}

/* HDR luminance metadata for the next frame. The Switch 1 has no HDR output,
   so there is nothing to set; the game does not read a result. */
static void hk_vi_hdr_extended(void *layer, uint16_t a, uint16_t b)
{
    (void)layer;
    if (first_call(H_VI_HDR_EXTENDED)) {
        O2N_INFO("nn::vi::SetLayerNextHdrExtendedContentLuminanceRangeMetadata(%u, %u): no "
                 "Switch 1 counterpart (no HDR); ignored",
                 a, b);
    }
}

static void hk_vi_hdr_standard(void *layer, uint16_t a, uint16_t b)
{
    (void)layer;
    if (first_call(H_VI_HDR_STANDARD)) {
        O2N_INFO("nn::vi::SetLayerNextHdrStandardContentLuminanceRangeMetadata(%u, %u): no "
                 "Switch 1 counterpart (no HDR); ignored",
                 a, b);
    }
}

static uint32_t hk_vi_hdr_paper_white(uint16_t *nits, const void *display)
{
    (void)display;
    if (nits) {
        *nits = 203; /* SDR reference white (ITU-R BT.2408). */
    }
    if (first_call(H_VI_HDR_PAPER_WHITE)) {
        O2N_INFO("nn::vi::QueryDisplayHdrPaperWhite: 203 nits");
    }
    return 0;
}

/* The rest of the Switch 2's per-frame HDR metadata (content gamut, HDR to
   SDR tone mapping). The SDK's versions go through the Switch 2 graphics
   supervisor, which the runtime replaces: unhooked, they jump to address
   0. */
static void hk_vi_hdr_gamut(void *layer, int gamut)
{
    (void)layer;
    if (first_call(H_VI_HDR_GAMUT)) {
        O2N_INFO("nn::vi::SetLayerNextHdrContentGamutMetadata(%d): no Switch 1 counterpart (no "
                 "HDR); ignored",
                 gamut);
    }
}

static void hk_vi_hdr_gamut_clear(void *layer)
{
    (void)layer;
    if (first_call(H_VI_HDR_GAMUT_CLEAR)) {
        O2N_INFO("nn::vi::ClearLayerNextHdrContentGamutMetadata: no Switch 1 counterpart (no "
                 "HDR); ignored");
    }
}

static void hk_vi_hdr_tone(void *layer, int mapping)
{
    (void)layer;
    if (first_call(H_VI_HDR_TONE)) {
        O2N_INFO("nn::vi::SetLayerNextHdrToSdrToneMappingMetadata(%d): no Switch 1 counterpart "
                 "(no HDR); ignored",
                 mapping);
    }
}

static void hk_vi_hdr_tone_clear(void *layer)
{
    (void)layer;
    if (first_call(H_VI_HDR_TONE_CLEAR)) {
        O2N_INFO("nn::vi::ClearLayerNextHdrToSdrToneMappingMetadata: no Switch 1 counterpart "
                 "(no HDR); ignored");
    }
}

/* --- not implemented ------------------------------------------------------- */

void o2n_hook_missing(uint32_t idx, uint64_t lr, uint64_t fp) __attribute__((noreturn));
void o2n_hook_missing(uint32_t idx, uint64_t lr, uint64_t fp)
{
    const char *name = idx < g_o2n_gfx_hook_count ? g_o2n_gfx_hooks[idx].name : "?";
    char where[48];
    o2n_gate_describe(lr, where, sizeof(where));
    O2N_ERR("%s is not implemented (the SDK's version needs the Switch 2 graphics "
            "supervisor); called from %s",
            name, where);
    o2n_gate_log_backtrace(O2N_LOG_ERROR, fp);
    o2n_gate_stop_what(O2N_STOP_UNIMPLEMENTED, 1, idx, lr, name);
    o2n_gate_park();
}

/* --- the hook table -------------------------------------------------------- */

#define FN(f) ((uint64_t)(uintptr_t)&(f))
#define MISSING FN(o2n_hook_missing_entry)

const O2nHookDef g_o2n_gfx_hooks[] = {
    [H_INIT_GRAPHICS] = {"_ZN2nv18InitializeGraphicsEPvm", FN(hk_initialize_graphics)},
    [H_SET_ALLOCATOR] = {"_ZN2nv20SetGraphicsAllocatorEPFPvmmS0_EPFvS0_S0_EPFS0_S0_mS0_ES0_",
                         FN(hk_set_graphics_allocator)},
    [H_NVN_BOOTSTRAP] = {"nvnBootstrapLoader", FN(hk_nvn_bootstrap_loader)},
    [H_VI_INITIALIZE] = {"_ZN2nn2vi10InitializeEv", FN(hk_vi_initialize)},
    [H_VI_FINALIZE] = {"_ZN2nn2vi8FinalizeEv", FN(hk_vi_finalize)},
    [H_VI_OPEN_DEFAULT_DISPLAY] = {"_ZN2nn2vi18OpenDefaultDisplayEPPNS0_7DisplayE",
                                   FN(hk_vi_open_default_display)},
    [H_VI_CLOSE_DISPLAY] = {"_ZN2nn2vi12CloseDisplayEPNS0_7DisplayE", FN(hk_vi_close_display)},
    [H_VI_CREATE_LAYER] = {"_ZN2nn2vi11CreateLayerEPPNS0_5LayerEPNS0_7DisplayE",
                           FN(hk_vi_create_layer)},
    [H_VI_DESTROY_LAYER] = {"_ZN2nn2vi12DestroyLayerEPNS0_5LayerE", FN(hk_vi_destroy_layer)},
    [H_VI_GET_NATIVE_WINDOW] = {"_ZN2nn2vi15GetNativeWindowEPPvPNS0_5LayerE",
                                FN(hk_vi_get_native_window)},
    [H_VI_SET_VRR] = {"_ZN2nn2vi23SetDisplayVrrCapabilityEPNS0_7DisplayEb", FN(hk_vi_set_vrr)},
    [H_VI_HDR_EXTENDED] = {"_ZN2nn2vi52SetLayerNextHdrExtendedContentLuminanceRangeMetadataEP"
                           "NS0_5LayerEtt",
                           FN(hk_vi_hdr_extended)},
    [H_VI_HDR_STANDARD] = {"_ZN2nn2vi52SetLayerNextHdrStandardContentLuminanceRangeMetadataEP"
                           "NS0_5LayerEtt",
                           FN(hk_vi_hdr_standard)},
    [H_VI_HDR_GAMUT] = {"_ZN2nn2vi35SetLayerNextHdrContentGamutMetadataEPNS0_5LayerENS0_15"
                        "HdrContentGamutE",
                        FN(hk_vi_hdr_gamut)},
    [H_VI_HDR_GAMUT_CLEAR] = {"_ZN2nn2vi37ClearLayerNextHdrContentGamutMetadataEPNS0_5LayerE",
                              FN(hk_vi_hdr_gamut_clear)},
    [H_VI_HDR_TONE] = {"_ZN2nn2vi39SetLayerNextHdrToSdrToneMappingMetadataEPNS0_5LayerENS0_14"
                       "HdrToneMappingE",
                       FN(hk_vi_hdr_tone)},
    [H_VI_HDR_TONE_CLEAR] = {"_ZN2nn2vi41ClearLayerNextHdrToSdrToneMappingMetadataEPNS0_5LayerE",
                             FN(hk_vi_hdr_tone_clear)},
    [H_VI_SWAP_EXT_CLEAR] = {"_ZN2nn2vi30ClearLayerExtendedSwapIntervalEPNS0_5LayerE",
                             FN(hk_vi_swap_ext_clear)},
    [H_VI_HDR_STATUS] = {"_ZN2nn2vi21QueryDisplayHdrStatusEPbPNS0_15HdrOutputFormatEPtPKNS0_7"
                         "DisplayE",
                         FN(hk_vi_hdr_status)},
    [H_VI_VRR_SUPPORTED] = {"_ZN2nn2vi24QueryDisplayVrrSupportedEPbPKNS0_7DisplayE",
                            FN(hk_vi_vrr_supported)},
    [H_NV_INIT_CHECK] = {"_ZN2nv9InitCheckEv", FN(hk_nv_init_check)},
    [H_VI_BUFFER_MAX] = {"_ZN2nn2vi31QueryDisplayBufferMaxResolutionEPNS0_19BufferMaxResolutionEP"
                         "KNS0_7DisplayE",
                         FN(hk_vi_buffer_max)},
    [H_VI_SWAP_EXT] = {"_ZN2nn2vi28SetLayerExtendedSwapIntervalEPNS0_5LayerEii",
                       FN(hk_vi_swap_ext)},
    [H_VI_HDR_PAPER_WHITE] = {"_ZN2nn2vi25QueryDisplayHdrPaperWhiteEPtPKNS0_7DisplayE",
                             FN(hk_vi_hdr_paper_white)},
    [H_VI_VSYNC_EVENT] = {"_ZN2nn2vi20GetDisplayVsyncEventEPNS_2os15SystemEventTypeEPNS0_7"
                          "DisplayE",
                          FN(hk_vi_vsync_event)},
    [H_VI_LATEST_FRAME] = {"_ZN2nn2vi20GetLatestFrameNumberEPmPKNS0_5LayerE",
                           FN(hk_vi_latest_frame)},
    [H_VI_FRAME_HISTORY] = {"_ZN2nn2vi16ListFrameHistoryEPNS0_9FrameInfoEiPKNS0_5LayerE",
                            FN(hk_vi_frame_history)},

    [H_VI_CREATE_LAYER_SIZE] = {"_ZN2nn2vi11CreateLayerEPPNS0_5LayerEPNS0_7DisplayEii",
                                FN(hk_vi_create_layer_size)},
    [H_VI_CREATE_LAYER_SETTINGS] = {"_ZN2nn2vi11CreateLayerEPPNS0_5LayerEPNS0_7DisplayEPKNS0_21"
                                    "LayerCreationSettingsE",
                                    FN(hk_vi_create_layer_settings)},

    [H_CHAT_GSV_INITIALIZE] = {"_ZN2nn4chat3gsv10InitializeEv", FN(o2n_s2_chat_gsv_initialize)},
    {"_ZN2nn4chat3gsv18OpenVirtualDisplayEPNS1_18VirtualDisplayTypeEPKc",
     FN(o2n_s2_chat_display_open)},
    {"_ZN2nn4chat3gsv19CloseVirtualDisplayEPNS1_18VirtualDisplayTypeE",
     FN(o2n_s2_chat_display_close)},

    {"_ZN2nn5audio29GetDefaultVirtualOutputDeviceEPNS0_15AudioDeviceNameE",
     FN(o2n_s2_audio_default_device)},
    {"_ZN2nn5audio24ListVirtualOutputDevicesEPNS0_15AudioDeviceNameEi",
     FN(o2n_s2_audio_list_devices)},
#define O2N_STREAM "_ZN2nn5audio16OpenOutputStreamEPNS0_16OutputStreamTypeE"
#define O2N_EVENT "PNS_2os11SystemEventE"
#define O2N_FORMAT "PvmRKNS0_15AudioDeviceNameERKNS0_12StreamFormatEi"
#define O2N_FLAGS "NS_4util10BitFlagSetILi32ENS0_16OutputStreamFlagEEE"
    {O2N_STREAM O2N_FORMAT, FN(output_open)},
    {O2N_STREAM O2N_FORMAT O2N_FLAGS, FN(output_open)},
    {O2N_STREAM O2N_EVENT O2N_FORMAT "i", FN(output_open_event)},
    {O2N_STREAM O2N_EVENT O2N_FORMAT "i" O2N_FLAGS, FN(output_open_event)},
#undef O2N_FLAGS
#undef O2N_FORMAT
#undef O2N_EVENT
#undef O2N_STREAM

    /* Switch 2 SDK features with no Switch 1 service (s2only.c): no GameShare
       guest, no Joy-Con 2 mouse sensor. Unhooked, their SDK code waits forever
       in sm for a service that is never registered, or sends hid commands
       the Switch 1 lacks. Opening a matchmaking session ends with no guest;
       the calls that need an open session (and the connection event, which
       needs an SDK SystemEvent) stop the game and name themselves. */
    {"_ZN2nn10streamplay21GetRequiredMemorySizeENS0_14StreamPlayTypeENS0_13StreamingModeEi",
     FN(o2n_s2_stpl_memory_size)},
    {"_ZN2nn10streamplay10InitializeENS0_14StreamPlayTypeENS0_13StreamingModeEPvm",
     FN(o2n_s2_stpl_initialize)},
    {"_ZN2nn10streamplay8FinalizeEv", FN(o2n_s2_stpl_finalize)},
    {"_ZN2nn10streamplay24CreateIndividualDisplaysEi", FN(o2n_s2_stpl_create_displays)},
    {"_ZN2nn10streamplay21GetNativeWindowHandleENS0_7GuestIdE", FN(o2n_s2_stpl_native_window)},
    {"_ZN2nn10streamplay18GetConnectionStateEPNS0_15ConnectionStateE",
     FN(o2n_s2_stpl_connection_state)},
    {"_ZN2nn10streamplay29SetSupportedGuestNpadStyleSetENS_4util10BitFlagSetILi32ENS_3hid12"
     "NpadStyleTagEEE",
     FN(o2n_s2_stpl_set_styles)},
    {"_ZN2nn10streamplay23SetGuestNpadJoyHoldTypeENS_3hid15NpadJoyHoldTypeE",
     FN(o2n_s2_stpl_set_hold)},
    {"_ZN2nn10streamplay25SetSupportedHidFeatureSetENS_4util10BitFlagSetILi32ENS0_13"
     "HidFeatureTagEEE",
     FN(o2n_s2_stpl_set_features)},
    {"_ZN2nn10streamplay19GetGuestPadStyleSetERKNS0_10GuestPadIdE", FN(o2n_s2_stpl_pad_styles)},
    {"_ZN2nn10streamplay17GetGuestPadStatesEPNS0_13GuestPadStateINS_3hid16NpadFullKeyStateEEEiRKN"
     "S0_10GuestPadIdE",
     FN(o2n_s2_stpl_pad_states)},
    {"_ZN2nn10streamplay17GetGuestPadStatesEPNS0_13GuestPadStateINS_3hid17NpadHandheldStateEEEiRK"
     "NS0_10GuestPadIdE",
     FN(o2n_s2_stpl_pad_states)},
    {"_ZN2nn10streamplay31OpenSessionWithMatchmakeSupportEPNS0_11SessionInfoERKNS0_15Matchmake"
     "ConfigE",
     FN(o2n_s2_stpl_open_matchmake)},
    {"_ZN2nn10streamplay12CloseSessionEv", FN(o2n_s2_stpl_close_session)},
    {"_ZN2nn10streamplay23GetGuestNpadJoyHoldTypeEv", FN(o2n_s2_stpl_guest_hold)},
    {"_ZN2nn10streamplay14StartStreamingEv", MISSING},
    {"_ZN2nn10streamplay13GetGuestNsaIdEPNS_7account23NetworkServiceAccountIdENS0_7GuestIdE",
     MISSING},
    {"_ZN2nn10streamplay16GetGuestNicknameEPNS_7account8NicknameENS0_7GuestIdE", MISSING},
    {"_ZN2nn10streamplay21WriteGuestAudioStreamENS0_7GuestIdEPKvi", MISSING},
    {"_ZN2nn10streamplay30GetConnectionStateChangedEventEv", MISSING},
    {"_ZN2nn3hid14InitializeJcmsEPvm", FN(o2n_s2_jcms_initialize)},
    {"_ZN2nn3hid12FinalizeJcmsEv", FN(o2n_s2_jcms_finalize)},
    {"_ZN2nn3hid13GetJcmsHandleERKjRKNS0_8JcmsTypeE", FN(o2n_s2_jcms_handle)},
    {"_ZN2nn3hid9StartJcmsERKNS0_10JcmsHandleE", FN(o2n_s2_jcms_start)},
    {"_ZN2nn3hid12GetJcmsStateEPNS0_9JcmsStateERKNS0_10JcmsHandleE", FN(o2n_s2_jcms_state)},
    {"_ZN2nn3hid13GetJcmsStatesEPNS0_9JcmsStateEiRKNS0_10JcmsHandleE", FN(o2n_s2_jcms_states)},
    {"_ZN2nn3hid8StopJcmsERKNS0_10JcmsHandleE", FN(o2n_s2_jcms_stop)},
    {"_ZN2nn3hid16InitializeNmouseEPvmii", FN(o2n_s2_nmouse_initialize)},
    {"_ZN2nn3hid14FinalizeNmouseEv", FN(o2n_s2_nmouse_finalize)},
    {"_ZN2nn3hid26SetMergedNmouseSourceTypesENS_4util10BitFlagSetILi32ENS0_10NmouseTypeEEE",
     FN(o2n_s2_nmouse_sources)},
    {"_ZN2nn3hid21GetMergedNmouseHandleEPNS0_12NmouseHandleE", FN(o2n_s2_nmouse_merged)},
    {"_ZN2nn3hid16GetNmouseHandlesEPNS0_12NmouseHandleEij", FN(o2n_s2_nmouse_handles)},
    {"_ZN2nn3hid16GetNmouseTypeSetEPNS_4util10BitFlagSetILi32ENS0_10NmouseTypeEEENS0_12"
     "NmouseHandleE",
     FN(o2n_s2_nmouse_types)},
    {"_ZN2nn3hid15GetNmouseStatesEPiPNS0_11NmouseStateEiNS0_12NmouseHandleE",
     FN(o2n_s2_nmouse_states)},
    {"_ZN2nn3hid32SetNmouseButtonConfigJoyLeftJcmsERKNS0_29NmouseButtonConfigJoyLeftJcmsE",
     FN(o2n_s2_nmouse_config)},
    {"_ZN2nn3hid33SetNmouseButtonConfigJoyRightJcmsERKNS0_30NmouseButtonConfigJoyRightJcmsE",
     FN(o2n_s2_nmouse_config)},
    {"_ZN2nn3hid34SetNmouseButtonConfigStandardMouseERKNS0_31NmouseButtonConfigStandardMouseE",
     FN(o2n_s2_nmouse_config)},
    {"_ZN2nn3hid16InitializeNmouseEPvmiiNS0_17NmousePointerTypeE",
     FN(o2n_s2_nmouse_initialize_type)},
    {"_ZN2nn3hid22SetNmousePointerRangesEii", FN(o2n_s2_nmouse_set_ranges)},
    {"_ZN2nn3hid22GetNmousePointerRangesEPiS1_", FN(o2n_s2_nmouse_get_ranges)},
    {"_ZN2nn3hid21RestrictNmousePointerEffff", FN(o2n_s2_nmouse_restrict)},
    {"_ZN2nn3hid28SetNmousePointerMovementAreaEiiii", FN(o2n_s2_nmouse_area)},
    {"_ZN2nn3hid28GetStandardMouseNmouseHandleEPNS0_12NmouseHandleE",
     FN(o2n_s2_nmouse_standard)},
    {"_ZN2nn3hid13GetNpadIdTypeEPjNS0_12NmouseHandleE", FN(o2n_s2_nmouse_npad_id)},
    {"_ZN2nn3hid14GetNmouseStateEPNS0_11NmouseStateENS0_12NmouseHandleE",
     FN(o2n_s2_nmouse_state)},
    {"_ZN2nn3hid19EnableNmousePointerENS0_12NmouseHandleEb", FN(o2n_s2_nmouse_enable)},
    {"_ZN2nn3hid24SetNmousePointerPositionENS0_12NmouseHandleEii", FN(o2n_s2_nmouse_position)},
    /* Sends Switch 2 IGeneralService command 101, which Switch 1 nifm lacks
       (s2only.c); GetCurrentProxySetting calls it. */
    {"_ZN2nn4nifm24GetCurrentNetworkProfileEPNS0_20NetworkProfileDataV2E",
     FN(o2n_s2_nifm_current_profile)},
    /* The Switch 1's fonts for Switch 2 games (s2only.c): loading them needs
       pl:u command 2100, which a Switch 1 lacks. */
    {"_ZN2nn2pl17RequestLoadNxFontEPvm", FN(o2n_s2_pl_request_load_nx_font)},
    {"_ZN2nn2pl18GetBuiltInFontDataEPNS0_17BuiltInFontDataNxENS0_17BuiltInFontTypeNxEb",
     FN(o2n_s2_pl_get_builtin_font_nx)},
    {"_ZN2nn2pl21GetBuiltInFontDataSetEPiPNS0_17BuiltInFontDataNxEPKNS0_17BuiltInFontTypeNxEiNS_"
     "8settings12LanguageCodeEb",
     FN(o2n_s2_pl_get_builtin_font_set_nx)},

    /* SDK exports that a game module imports and whose SDK code reaches
       nn::gsv::GetUserSession (the Switch 2 graphics supervisor), found with a
       static call graph of the SDK. Indirect calls are not in that graph, so
       the list may be incomplete. Calling one stops the game and names it.
       The decoder's entries step aside when the runtime's nn::codec decoder
       is installed (vdec.c; boot.c). */
    {"_ZN2nn5codec5video10InitializeEv", MISSING},
    {"_ZN2nn5codec5video8FinalizeEv", MISSING},
    {"_ZN2nn5codec31CalculateDecoderImagePoolBufferEPmS1_RKNS0_27VideoDecoderImagePreferenceEj",
     MISSING},
    {"_ZN2nn5codec31CalculateEncoderImagePoolBufferEPmS1_RKNS0_27VideoEncoderImagePreferenceEj",
     MISSING},
    {"_ZN2nn5codec24FinalizeDecoderImagePoolEPNS0_25VideoDecoderImagePoolTypeE", MISSING},
    {"_ZN2nn5codec24FinalizeEncoderImagePoolEPNS0_25VideoEncoderImagePoolTypeE", MISSING},
    /* Legacy initializer only. boot.c skips this fallback when vdec matches
       either pool ABI, including SDKs that only export the no-mode form. */
    {"_ZN2nn5codec26InitializeDecoderImagePoolEPNS0_25VideoDecoderImagePoolTypeEPvmRKNS0_"
     "27VideoDecoderImagePreferenceEjNS0_9CodecModeE",
     MISSING},
    {"_ZN2nn5codec26InitializeEncoderImagePoolEPNS0_25VideoEncoderImagePoolTypeEPvmRKNS0_"
     "27VideoEncoderImagePreferenceEj",
     MISSING},
    {"_ZN2nn5codec26ReadDecoderOutputImageNv12EPKNS0_25VideoDecoderImagePoolTypeEjttttPvmmS4_mm",
     MISSING},
    {"_ZN2nn5codec26ReadDecoderOutputImageRgbaEPKNS0_25VideoDecoderImagePoolTypeEjttttPvmm",
     MISSING},
    {"_ZN2nn5codec26WriteEncoderInputImageNv12EPKNS0_25VideoEncoderImagePoolTypeEjPKvmmS5_mmtttt",
     MISSING},
    {"_Z24nvnNativeImageInitializeP14NVNnativeImagePK21NVNnativeImageBuilder",
     FN(o2n_nvn_native_image_initialize)},
    {"_Z22nvnNativeImageFinalizeP14NVNnativeImage", FN(o2n_nvn_native_image_finalize)},
    {"_Z35nvnTextureInitializeFromNativeImageP10NVNtextureP14NVNnativeImage",
     FN(o2n_nvn_texture_initialize_from_native_image)},
    /* Optional stream consumers must stay last. Keep the SDK's original
       functions for profiles which only need the discovery/open stubs. */
#define O2N_OUT "PNS0_16OutputStreamTypeE"
    {"_ZN2nn5audio17StartOutputStreamE" O2N_OUT, FN(output_start)},
    {"_ZN2nn5audio16StopOutputStreamE" O2N_OUT, FN(output_stop)},
    {"_ZN2nn5audio17CloseOutputStreamE" O2N_OUT, FN(output_close)},
    {"_ZN2nn5audio17PurgeOutputStreamE" O2N_OUT, FN(output_purge)},
    {"_ZN2nn5audio20GetOutputStreamStateEPKNS0_16OutputStreamTypeE", FN(output_state)},
    {"_ZN2nn5audio29GetOutputStreamFreeFrameCountEPKNS0_16OutputStreamTypeE", FN(output_free)},
    {"_ZN2nn5audio17WriteOutputStreamE" O2N_OUT "PKvi", FN(output_write)},
    {"_ZN2nn5audio19SetOutputStreamGainE" O2N_OUT "fNS_8TimeSpanE", FN(output_gain)},
    {"_ZN2nn5audio25GetOutputStreamStatisticsE" O2N_OUT "b", FN(output_stats)},
#undef O2N_OUT
};

const uint32_t g_o2n_gfx_hook_count = O2N_ARRAY_SIZE(g_o2n_gfx_hooks);

uint32_t o2n_gfx_hook_count(bool audio)
{
    if (!audio) {
        for (uint32_t i = 0; i < g_o2n_gfx_hook_count; i++) {
            if (g_o2n_gfx_hooks[i].target == FN(output_start)) {
                return i;
            }
        }
    }
    return g_o2n_gfx_hook_count;
}

_Static_assert(O2N_ARRAY_SIZE(g_o2n_gfx_hooks) <= H_OUTPUT_ERROR,
               "graphics hooks must fit in the module installation table");
#endif
