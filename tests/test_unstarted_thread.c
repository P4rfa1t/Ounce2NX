/* gcc -std=c11 -Wall -Wextra -Werror -Iinclude tests/test_unstarted_thread.c */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "o2n/corenum.h"
#include "../src/runtime/gate_affinity.h"

/* Run the runtime helpers against deterministic kernel and clock substitutes. */
#define O2N_THREAD_TEST
typedef uint32_t Handle, Result, u32;
typedef uint64_t u64;
typedef int32_t s32;
#define CUR_THREAD_HANDLE UINT32_MAX
#define ThreadActivity_Runnable 0
#define ThreadActivity_Paused 1
#define InvalidHandle 0xe401u
#define InvalidState 0xfa01u
#define KERNELRESULT(x) (x)
#define R_SUCCEEDED(x) ((x) == 0)
#define R_FAILED(x) ((x) != 0)
#define O2N_INFO(...) ((void)0)
#define o2n_memset memset

O2nGateConfig g_o2n_gate = {.main_prio = 44};
O2nGateStats g_o2n_gate_stats;
uint64_t g_o2n_frame_tls = 1;
static uint64_t current = 1, ticks;
static int32_t effective, change_on_restore;
static unsigned steps, change_at, flushes, attempts;
static uint32_t word, retry_rc, priority_rc;
static bool concurrent_start, exited;
static unsigned resumes[4], fail_count, stops;
static Result resume_error;

void o2n_gate_stop_what(int reason, uint64_t code, uint64_t peer, uint64_t site,
                        const char *what)
{
    assert(reason == O2N_STOP_RESUME && code == resume_error && peer == 2 && !site && what);
    assert(resumes[3] == 1); /* still visited after the live peer failed */
    stops++;
}

static uint64_t tls_base(void) { return current; }
static uint64_t armGetSystemTick(void) { return ticks; }
static uint64_t armTicksToNs(uint64_t t) { return t; }

static void flush_event(volatile uint32_t *p)
{
    assert(p == &word);
    flushes++;
}

static Result svcGetThreadId(u64 *id, Handle h)
{
    *id = h == CUR_THREAD_HANDLE ? current : h;
    return 0;
}

static Result svcGetThreadPriority(s32 *out, Handle h)
{
    (void)h;
    *out = effective;
    return 0;
}

static Result svcSetThreadPriority(Handle h, u32 priority);
static Result svcSetThreadActivity(Handle h, int activity);
static Result svcWaitSynchronization(s32 *idx, Handle *h, int n, int timeout)
{
    (void)idx;
    assert(*h == 2 && n == 1 && timeout == 0);
    return exited ? 0 : 1;
}

#include "../src/runtime/gate.c"
#include "../src/runtime/gfx.c"

/* This harness tracks ordinary cores only. Treat an unexpected far-core
 * operation as a test failure instead of silently accepting it. */
void o2n_corenum_set(O2nCoreNums *t, uint64_t id, int32_t core)
{
    (void)t;
    (void)id;
    (void)core;
    assert(false);
}

static void far_lock(void) { assert(false); }
static void far_unlock(void) { assert(false); }
static void far_apply(uint32_t at, uint32_t handle)
{
    (void)at;
    (void)handle;
    assert(false);
}

static int32_t far_prio(uint32_t at)
{
    assert(!g_far[at]);
    return __atomic_load_n(&g_thread_own_prio[at], __ATOMIC_ACQUIRE);
}

void o2n_svc_invoke(uint64_t r[8], uint32_t svc)
{
    switch (svc) {
    case 0x09:
        assert(!o2n_gate_thread_unstarted((Handle)r[0]));
        break;
    case 0x0B:
        assert(r[0] && r[0] <= O2N_EVENT_SLEEP_STEP_NS);
        ticks += r[0];
        if (++steps == change_at) {
            word++;
        }
        break;
    case 0x0D:
        assert(o2n_gate_own_priority(NULL) == (int32_t)r[1]);
        r[0] = priority_rc;
        break;
    default:
        assert(false);
    }
}

static Result svcSetThreadActivity(Handle h, int activity)
{
    if (activity == ThreadActivity_Runnable) {
        assert(h == 2 || h == 3);
        return ++resumes[h] <= fail_count && h == 2 ? resume_error : 0;
    }
    assert(activity == ThreadActivity_Paused);
    if (h == 2) {
        return ++attempts == 1 ? InvalidState : retry_rc;
    }
    assert(h == 3);
    if (concurrent_start) {
        uint64_t r[8] = {2};
        start_thread(r);
    }
    return 0;
}

static void request_priority(int32_t priority)
{
    uint64_t r[8] = {CUR_THREAD_HANDLE, (uint32_t)priority};
    set_thread_priority(r);
}

static Result svcSetThreadPriority(Handle h, u32 priority)
{
    assert(h == CUR_THREAD_HANDLE);
    effective = (int32_t)priority;
    if (change_on_restore) {
        request_priority(change_on_restore);
        change_on_restore = 0;
    }
    return 0;
}

static void check_pause(bool start, Result second, bool signalled, bool allow_self)
{
    uint32_t handles[] = {2, 3, 1}, stopped[3], n;
    note_thread(2, 2, 0, 56, true);
    assert(o2n_gate_thread_unstarted(2));
    attempts = 0;
    concurrent_start = start;
    retry_rc = second;
    exited = signalled;
    assert(live_tracked_thread(2) == !signalled);
    assert(!live_tracked_thread(4));
    uint32_t peer = UINT32_MAX;
    Result rc = o2n_gate_pause_threads_detail(handles, allow_self ? 3 : 2, allow_self,
                                              stopped, &n, &peer);
    assert(peer == (rc ? 2u : 0u));
    assert(rc == (second == InvalidState && !signalled ? InvalidState : 0));
    assert(attempts == (start ? 2u : 1u));
    assert(n == (start && !second ? 2u : 1u));
    assert(stopped[0] == 3 && (n == 1 || stopped[1] == 2));
    forget_thread(2);
    assert(!o2n_gate_thread_unstarted(2));
}

static void check_resume(Result error, unsigned failures, bool ended, unsigned calls, bool fatal)
{
    uint32_t stopped[] = {3, 2};
    resumes[2] = resumes[3] = stops = 0;
    fail_count = failures;
    resume_error = error;
    exited = ended;
    assert(!o2n_gate_resume_threads(NULL, 0));
    assert(o2n_gate_resume_threads(stopped, 2) == (fatal ? error : 0));
    assert(resumes[2] == calls && resumes[3] == 1 && stops == (unsigned)fatal);
}

static void check_priority(void)
{
    uint64_t tid;
    current = 2;
    effective = 51;
    assert(o2n_gate_own_priority(&tid) == -1 && tid == 2);
    assert(boost_low().before == -1);
    CallerBoost saved = boost_caller();
    assert(effective == 50);
    unboost_caller(saved);
    assert(effective == 51);
    saved = boost_caller();
    effective = 43;
    unboost_caller(saved);
    assert(effective == 43);

    note_thread(2, 2, 0, 56, false);
    effective = 48; /* inherited */
    saved = boost_low();
    assert(saved.before == 48 && effective == 43);
    unboost_caller(saved);
    assert(effective == 56);
    priority_rc = InvalidState;
    request_priority(50);
    assert(o2n_gate_own_priority(NULL) == 56);
    priority_rc = 0;
    saved = boost_low();
    request_priority(53);
    change_on_restore = 52;
    unboost_caller(saved);
    assert(effective == 52);
    o2n_gfx_set_caller_priority(false);
    assert(boost_low().before == -1);
    o2n_gfx_set_caller_priority(true);
    saved = boost_low();
    assert(effective == 43);
    forget_thread(2);
    unboost_caller(saved);
    assert(effective == 52);
    assert(o2n_gate_own_priority(NULL) == -1);
}

static void check_sleep(void)
{
    uint64_t r[8] = {1000000};
    g_o2n_gate.gpu_event_wake = true;
    o2n_gate_event_read(&word, word, true); /* non-presenter */
    current = 1;
    assert(!event_sleep(r));
    o2n_gate_event_read(&word, word, true);
    g_o2n_gate.gpu_event_wake = false;
    assert(!event_sleep(r) && !steps);
    g_o2n_gate.gpu_event_wake = true;
    current = 2;
    assert(!event_sleep(r));
    current = 1;
    change_at = 3;
    assert(event_sleep(r) && steps == 3 && flushes == 3);
    r[0] = 1000000;
    assert(!event_sleep(r)); /* consumed */
    o2n_gate_event_read(&word, word, false);
    ticks += 200001;
    assert(!event_sleep(r));
    o2n_gate_event_read(&word, word, false);
    r[0] = O2N_EVENT_SLEEP_STEP_NS;
    assert(!event_sleep(r));
    r[0] = O2N_EVENT_SLEEP_MAX_NS + 1;
    assert(!event_sleep(r));
    r[0] = 250000;
    uint64_t start = ticks;
    assert(event_sleep(r) && ticks - start == 250000 && flushes == 3);
}

static void check_svc_counts(void)
{
    assert(o2n_gate_svc_calls_total() == 0);
    for (unsigned i = 0; i < O2N_GATE_MAX_THREADS; i++) {
        Inflight *e = inflight_slot(0x10000 + 0x200 * i);
        assert(e && (uintptr_t)e % 64 == 0);
        svc_count(e, 0);
        svc_count(e, INFLIGHT_NUMS - 1);
        svc_count(e, O2N_GATE_SVC_COUNT - 1);
        assert(e->calls == 2);
    }
    assert(g_inflight_listed == O2N_GATE_MAX_THREADS);
    assert(!inflight_slot(0x80000));
    svc_count(NULL, 0);
    svc_count(NULL, O2N_GATE_SVC_COUNT);
    svc_count(NULL, UINT32_MAX);
    assert(o2n_gate_svc_calls_total() == 3 * O2N_GATE_MAX_THREADS + 3);
    assert(o2n_gate_svc_by_num_total(0) == O2N_GATE_MAX_THREADS + 1);
    assert(o2n_gate_svc_by_num_total(INFLIGHT_NUMS - 1) == O2N_GATE_MAX_THREADS);
    assert(o2n_gate_svc_by_num_total(O2N_GATE_SVC_COUNT - 1) == O2N_GATE_MAX_THREADS);
    assert(o2n_gate_svc_by_num_total(O2N_GATE_SVC_COUNT) == 0);
    assert(o2n_gate_svc_by_num_total(UINT32_MAX) == 0);
    Inflight *old = inflight_slot(0x10000);
    inflight_forget(0x10000);
    assert(inflight_slot(0x80000) == old);
    svc_count(old, 0);
    assert(g_inflight_listed == O2N_GATE_MAX_THREADS);
    assert(o2n_gate_svc_calls_total() == 3 * O2N_GATE_MAX_THREADS + 4);
    assert(o2n_gate_svc_by_num_total(0) == O2N_GATE_MAX_THREADS + 2);
    inflight_reset();
    memset(&g_o2n_gate_stats, 0, sizeof(g_o2n_gate_stats));
    assert(o2n_gate_svc_calls_total() == 0);
    for (unsigned n = 0; n < O2N_GATE_SVC_COUNT; n++) {
        assert(o2n_gate_svc_by_num_total(n) == 0);
    }
}

int main(void)
{
    for (int self = 0; self <= 1; self++) {
        check_pause(false, 0, false, self);
        check_pause(true, 0, false, self);
        check_pause(true, InvalidState, false, self);
        check_pause(true, InvalidState, true, self);
        check_pause(true, InvalidHandle, false, self);
    }
    uint32_t self = 1, stopped, n;
    assert(o2n_gate_pause_threads(&self, 1, false, &stopped, &n) && !n);
    check_resume(0, 0, false, 1, false);
    check_resume(InvalidHandle, 3, false, 1, false);
    check_resume(InvalidState, 3, true, 1, false);
    check_resume(InvalidState, 2, false, 3, false);
    check_resume(InvalidState, 3, false, 3, true);
    check_priority();
    check_sleep();
    check_svc_counts();
    puts("thread pause, priority restoration, event sleep and SVC counts passed");
    return 0;
}
