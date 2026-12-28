/* The schedule trace, see o2n/sched.h. */

#include "o2n/sched.h"

#include <switch.h>

#include <stdlib.h>
#include <string.h>

#include "o2n/boot.h"
#include "o2n/diagfile.h"
#include "o2n/gate.h"
#include "o2n/log.h"
#include "o2n/util.h"

#define EVENTS 12288u /* four frames of some 1,400 calls, twice over */
#define IDS 128u      /* power of two, more than the game has threads */
#define DEPTH 12u     /* frame records looked at for the game's own code */

uint32_t g_o2n_sched_on;

static O2nSchedEv *g_ev;
static uint32_t g_n;     /* records claimed */
static uint32_t g_state; /* 0 free, 1 recording, 2 over: to be posted */
static O2nSchedHead g_head;
static O2nSchedThread g_threads[O2N_GATE_MAX_THREADS];
static O2nDiagFile g_file;
static O2nDiagSeg g_seg[3];
static uint32_t g_files;
/* Thread ids by thread-local base: asked for once a thread and trace. */
static struct {
    uint64_t tls;
    uint32_t tid;
} g_id[IDS];

void o2n_sched_init(void)
{
    g_ev = malloc(EVENTS * sizeof(*g_ev));
    if (!g_ev) {
        O2N_ERR("schedule trace: no memory for its records");
    }
}

static uint32_t own_id(void)
{
    const uint64_t me = (uint64_t)(uintptr_t)armGetTls();
    for (uint32_t i = 0, k = (uint32_t)(me >> 9); i < IDS; i++, k++) {
        uint64_t *slot = &g_id[k % IDS].tls;
        uint64_t was = __atomic_load_n(slot, __ATOMIC_ACQUIRE);
        if (was == me) {
            return g_id[k % IDS].tid;
        }
        if (!was) {
            u64 tid = 0;
            svcGetThreadId(&tid, CUR_THREAD_HANDLE);
            if (__atomic_compare_exchange_n(slot, &was, me, false, __ATOMIC_ACQ_REL,
                                            __ATOMIC_ACQUIRE)) {
                /* Only this thread looks for its own base. */
                g_id[k % IDS].tid = (uint32_t)tid;
            } else {
                continue;
            }
            return (uint32_t)tid;
        }
    }
    return 0;
}

/* The two innermost return addresses in the game's main module. One look at
   the stack's mapping: its frame records lie in the same one. */
static void find_sites(O2nSchedEv *e, uint64_t lr, uint64_t fp)
{
    uint64_t start = 0, end = 0;
    for (uint32_t k = 0; k < g_o2n_gate.module_count; k++) {
        if (strcmp(g_o2n_gate.modules[k].name, "main") == 0) {
            start = g_o2n_gate.modules[k].start;
            end = g_o2n_gate.modules[k].end;
        }
    }
    MemoryInfo mi;
    u32 pi;
    if (!fp || R_FAILED(svcQueryMemory(&mi, &pi, fp)) || (mi.perm & Perm_R) == 0) {
        mi.addr = mi.size = 0;
    }
    uint32_t *to = &e->site;
    for (uint32_t i = 0; i < DEPTH; i++) {
        if (lr >= start && lr < end) {
            *to = (uint32_t)(lr - start);
            if (to == &e->outer) {
                return;
            }
            to = &e->outer;
        }
        if ((fp & 15) || fp < mi.addr || fp + 16 > mi.addr + mi.size) {
            return;
        }
        const volatile uint64_t *r = (const volatile uint64_t *)(uintptr_t)fp;
        lr = r[1];
        fp = r[0] > fp ? r[0] : 0;
    }
}

/* Not in one of the SDK's critical sections, nor at the end of one: with the
   thread's count (TLS+0x100) or the kernel's flag next to it set, the kernel
   refuses every call but SynchronizePreemptionState, which ends the section
   (o2n/pinfault.h). A refused call is an exception the thread never gets out
   of: it keeps its core, and a pause of it never completes. */
static bool may_call(void)
{
    return *(const volatile uint32_t *)((const uint8_t *)armGetTls() + 0x100) == 0;
}

O2nSchedEv *o2n_sched_call(uint32_t svc, const uint64_t *x, uint64_t lr, uint64_t fp)
{
    if (!may_call()) {
        return NULL;
    }
    const uint64_t t0 = armGetSystemTick();
    const uint32_t i = __atomic_fetch_add(&g_n, 1, __ATOMIC_RELAXED);
    if (i >= EVENTS) {
        return NULL;
    }
    O2nSchedEv *e = &g_ev[i];
    memset(e, 0, sizeof(*e));
    u64 cpu = 0;
    svcGetInfo(&cpu, InfoType_ThreadTickCount, CUR_THREAD_HANDLE, UINT64_MAX);
    e->cpu = (uint32_t)cpu;
    e->tid = (uint16_t)own_id();
    e->core = (uint8_t)svcGetCurrentProcessorNumber();
    e->svc = (uint8_t)svc;
    if (x) {
        /* ArbitrateLock: the lock is its second argument. */
        e->arg = (uint32_t)(svc == 0x1A ? x[1] : x[0]);
        e->val = (uint32_t)(svc == 0x1A ? x[0] : svc == 0x34 || svc == 0x35 ? x[2] : x[1]);
        find_sites(e, lr, fp);
    }
    __atomic_store_n(&e->t0, t0, __ATOMIC_RELEASE);
    return e;
}

void o2n_sched_done(O2nSchedEv *e)
{
    /* The call may return after its trace: then the record is left alone. */
    if (e && __atomic_load_n(&g_o2n_sched_on, __ATOMIC_ACQUIRE)) {
        const uint64_t t0 = __atomic_load_n(&e->t0, __ATOMIC_ACQUIRE);
        const uint64_t d = armGetSystemTick() - t0;
        e->dt = !t0 || d >= UINT32_MAX ? 0 : d ? (uint32_t)d : 1u;
    }
}

void o2n_sched_begin(uint32_t present)
{
    if (!g_ev || __atomic_load_n(&g_state, __ATOMIC_ACQUIRE) != 0 ||
        o2n_diagfile_busy(&g_file)) {
        return;
    }
    memset(g_id, 0, sizeof(g_id));
    g_head.present = present;
    g_head.begin = armGetSystemTick();
    __atomic_store_n(&g_n, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&g_state, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&g_o2n_sched_on, 1, __ATOMIC_RELEASE);
}

void o2n_sched_end(void)
{
    if (__atomic_load_n(&g_state, __ATOMIC_ACQUIRE) != 1) {
        return;
    }
    __atomic_store_n(&g_o2n_sched_on, 0, __ATOMIC_RELEASE);
    g_head.end = armGetSystemTick();
    __atomic_store_n(&g_state, 2, __ATOMIC_RELEASE);
}

static void posted(O2nDiagFile *d, bool ok)
{
    O2N_INFO("schedule trace: %u system calls of %u threads from present %u on%s %s",
             g_head.events, g_head.threads, g_head.present, ok ? " are in" : ": could not write",
             d->path);
}

void o2n_sched_post(void)
{
    if (__atomic_load_n(&g_state, __ATOMIC_ACQUIRE) != 2) {
        return;
    }
    uint32_t h[O2N_GATE_MAX_THREADS];
    const uint32_t n = o2n_gate_threads(h, O2N_GATE_MAX_THREADS);
    uint32_t k = 0;
    for (uint32_t i = 0; i < n; i++) {
        u64 tid = 0, mask = 0;
        s32 prio = -1, core = -1;
        if (R_FAILED(svcGetThreadId(&tid, h[i])) || R_FAILED(svcGetThreadPriority(&prio, h[i])) ||
            R_FAILED(svcGetThreadCoreMask(&core, &mask, h[i]))) {
            continue;
        }
        g_threads[k++] = (O2nSchedThread){(uint32_t)tid, prio, (uint32_t)mask,
                                          o2n_gate_vcore_of(tid)};
    }
    u64 me = 0;
    svcGetThreadId(&me, CUR_THREAD_HANDLE);
    const uint32_t claimed = __atomic_load_n(&g_n, __ATOMIC_ACQUIRE);
    memcpy(g_head.magic, "O2NSCHD1", 8);
    g_head.threads = k;
    g_head.events = claimed < EVENTS ? claimed : EVENTS;
    g_head.lost = claimed - g_head.events;
    g_head.freq = armGetSystemTickFreq();
    g_head.service = (uint32_t)me;
    g_seg[0] = (O2nDiagSeg){&g_head, sizeof(g_head)};
    g_seg[1] = (O2nDiagSeg){g_threads, k * sizeof(g_threads[0])};
    g_seg[2] = (O2nDiagSeg){g_ev, g_head.events * sizeof(g_ev[0])};
    O2nDiagFile *d = &g_file;
    o2n_snprintf(d->path, sizeof(d->path), "%s/sched-%u.bin", o2n_log_dir(), ++g_files);
    d->size = g_seg[0].size + g_seg[1].size + g_seg[2].size;
    d->fill = NULL;
    d->segs = g_seg;
    d->nsegs = 3;
    d->done = posted;
    d->ctx = NULL;
    if (!o2n_diagfile_post(d)) {
        O2N_ERR("schedule trace: the diagnostic file queue is full; %s is left out", d->path);
    }
    __atomic_store_n(&g_state, 0, __ATOMIC_RELEASE);
}
