/* Called under g_o2n_phys_owner. Never wait for a pause lock while holding
   the kernel's single user exception slot. MapPhysicalMemory publishes RW
   immediately, so peers must stay stopped through the entire copy. */
#include <switch.h>
#include "o2n/gate.h"
#include "o2n/commit_boot.h"
#include "o2n/mem_wait.h"
#include "o2n/commit.h"
#include "o2n/reclaim.h"
#include "o2n/zram.h"

_Alignas(16) uint8_t g_o2n_fault_stack[16384];

uint16_t o2n_zram_seconds(void)
{
    return armGetSystemTick() / 19200000ull;
}

_Static_assert(offsetof(O2nCommit, zrec) == 4296, "lazy dispatch offset");

typedef enum {
    RESTORE_MEMORY = O2N_WAIT_MAP,
    RESTORE_CARD = O2N_WAIT_CARD,
    RESTORE_BUSY = O2N_WAIT_LOCK,
    RESTORE_THREADS = O2N_WAIT_THREADS,
    RESTORE_OWNER = O2N_WAIT_RESTORE << 1,
} RestoreReason;

/* Count attempts, not unique chunks. No logging on the exception stack. */
static void note_retry(RestoreReason reason)
{
    O2nZram *z = &g_o2n_zram;
    uint64_t *counter = reason == RESTORE_CARD ? &z->wait_card :
                        reason == RESTORE_MEMORY ? &z->wait_memory : &z->wait_busy;
    __atomic_add_fetch(counter, 1, __ATOMIC_RELAXED);
}

static uint32_t restore_flags(RestoreReason why)
{
    return (why == RESTORE_OWNER ? O2N_WAIT_LOCK : why) | O2N_WAIT_RESTORE;
}

static uint64_t g_restore_last;

bool o2n_restore_lock_wanted(void)
{
    uint64_t last = __atomic_load_n(&g_restore_last, __ATOMIC_ACQUIRE);
    return o2n_restore_recent(last, armGetSystemTick());
}

static uint32_t restore(uint64_t a, bool fault, bool lazy, bool ipc_small,
                        O2nPoolStats *pool, RestoreReason *why)
{
    if (why) {
        *why = RESTORE_MEMORY;
    }
    /* A live alias publish owns this chunk until it publishes the copy or
       shows it again. Retry from the aside stack without pausing peers. */
    if (lazy && o2n_commit_zrec(&g_o2n_commit, a) == O2N_ZREC_BUSY) {
        if (why) {
            *why = RESTORE_BUSY;
        }
        return O2N_COMMIT_RC_LOCK;
    }
    /* Publish before the reserve check and before stopping any peers.
       The caller must drop phys_owner before waiting for the reader. */
    if ((!lazy && o2n_zram_card_request(&g_o2n_zram, a)) ||
        (lazy && o2n_lzram_card_wait(a))) {
        if (why) {
            *why = RESTORE_CARD;
        }
        return O2N_COMMIT_RC_CARD;
    }
    if (!fault) {
        O2nZram *z = &g_o2n_zram;
        u64 used, total;
        if (svcGetInfo(&used, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0) ||
            svcGetInfo(&total, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0) ||
            !total || used > total) {
            if (!lazy) {
                z->last_failure = O2N_POOL_INFO;
            }
            if (why) {
                *why = RESTORE_BUSY;
            }
            return O2N_COMMIT_RC_RESTORE;
        }
        uint64_t left = used < total ? total - used : 0;
        bool trimmed = false;
        if (pool && !o2n_gb_phys_fits(left, O2N_GB_CHUNK)) {
            trimmed = o2n_zram_trim_pool(z, left, pool->need_bytes) != 0;
        } else if (!pool && !lazy && left) {
            trimmed = o2n_zram_trim_normal(z, left);
        }
        if (trimmed) {
            if (svcGetInfo(&used, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0) || used > total) {
                z->last_failure = O2N_POOL_INFO;
                if (why) {
                    *why = RESTORE_BUSY;
                }
                return O2N_COMMIT_RC_RESTORE;
            }
            left = used < total ? total - used : 0;
        }
        if (pool) {
            pool->free_bytes = left;
        }
        if (pool ? !o2n_zram_pool_fits(pool) : !o2n_zram_materialize_fits(left, ipc_small)) {
            if (!lazy) {
                z->last_failure = O2N_POOL_RESERVE;
            }
            return O2N_COMMIT_RC_LIMIT;
        }
    }
    if (!o2n_pause_try()) {
        __atomic_add_fetch(&g_o2n_zram.wait_pause_lock, 1, __ATOMIC_RELAXED);
        if (!lazy) {
            o2n_restore_mark(&g_restore_last, armGetSystemTick());
        }
        if (why) {
            *why = RESTORE_BUSY;
        }
        return O2N_COMMIT_RC_LOCK;
    }
    uint32_t handles[O2N_GATE_MAX_THREADS], again[O2N_GATE_MAX_THREADS];
    uint32_t stopped[O2N_GATE_MAX_THREADS], n = 0;
    uint32_t count = o2n_gate_threads(handles, O2N_GATE_MAX_THREADS);
    uint32_t peer;
    uint32_t failure = o2n_gate_pause_threads_detail(handles, count, true, stopped, &n, &peer);
    bool paused = !failure;
    if (!paused) {
        __atomic_store_n(&g_o2n_zram.last_peer, ((uint64_t)peer << 32) | failure, __ATOMIC_RELEASE);
        __atomic_add_fetch(&g_o2n_zram.wait_peer_pause, 1, __ATOMIC_RELEASE);
        if (!lazy) {
            o2n_restore_mark(&g_restore_last, armGetSystemTick());
        }
    }
    bool ok = paused;
    ok = ok && o2n_gate_threads_complete() &&
         count == o2n_gate_threads(again, O2N_GATE_MAX_THREADS);
    for (uint32_t i = 0; ok && i < count; i++) {
        ok = handles[i] == again[i];
    }
    uint32_t rc = paused ? O2N_COMMIT_RC_THREADS : O2N_COMMIT_RC_LOCK;
    if (!ok && why) {
        *why = paused ? RESTORE_THREADS : RESTORE_BUSY;
    }
    if (ok) {
        rc = lazy ? o2n_lzram_resume(a)
                  : o2n_zram_restore(&g_o2n_zram, a, o2n_zram_seconds(), fault);
        /* The inner restore can independently discover a missing staged
           read or a record changed after the initial checks. */
        if (why && o2n_commit_rc_transient(rc)) {
            *why = rc == O2N_COMMIT_RC_CARD ? RESTORE_CARD : RESTORE_BUSY;
        }
        if (!rc && !lazy && g_o2n_zram.audit) {
            o2n_zram_before_resume(&g_o2n_zram, a);
        }
    }
    /* A resume failure requests a fatal stop, not another map. Preserve
       the actual result so the caller can finish physical accounting. */
    o2n_gate_resume_threads(stopped, n);
    o2n_pause_unlock();
    return rc;
}

/* Serialize the freeze with the last supervisor publication, but never
   hold pause or the physical owner while waiting for an SD completion.
   A failed drain keeps the thread tracked. Retrying resumes from live records. */
uint32_t o2n_lzram_drain(void)
{
    O2nCommit *c = &g_o2n_commit;
    if (!o2n_pause_try()) {
        return O2N_COMMIT_RC_LOCK;
    }
    o2n_lzram_freeze();
    uint32_t *records = __atomic_load_n(&c->zrec, __ATOMIC_ACQUIRE);
    o2n_pause_unlock();
    if (!records) {
        return 0;
    }
    uint64_t start = armGetSystemTick();
    uint64_t count = __atomic_load_n(&c->limit, __ATOMIC_ACQUIRE) >> c->shift;
    for (uint64_t idx = 0; idx < count; ++idx) {
        while (__atomic_load_n(&records[idx], __ATOMIC_ACQUIRE)) {
            if (armTicksToNs(armGetSystemTick() - start) >= 500000000ull) {
                return O2N_COMMIT_RC_RESTORE;
            }
            RestoreReason why;
            uint32_t rc = restore(idx, false, true, false, NULL, &why);
            if (rc && !o2n_commit_rc_retry(rc)) {
                return rc;
            }
            if (rc) {
                o2n_mem_request(restore_flags(why));
                svcSleepThread(O2N_PHYS_POLL_NS);
            }
        }
    }
    return 0;
}

static uint32_t restore_physical(uint64_t a, bool ipc_small, O2nPoolStats *pool)
{
    RestoreReason why;
    /* Only used by o2n_zram_back under the physical owner. */
    O2nZram *z = &g_o2n_zram;
    z->last_failure = O2N_POOL_RESTORE;
    uint32_t rc = restore(a, false, false, ipc_small, pool, &why);
    if (why == RESTORE_CARD) {
        z->last_failure = O2N_POOL_CARD;
    } else if (why == RESTORE_BUSY && z->last_failure != O2N_POOL_INFO) {
        z->last_failure = O2N_POOL_PAUSE;
    } else if (why == RESTORE_THREADS) {
        z->last_failure = O2N_POOL_THREADS;
    }
    /* Pool reserve waits post a sized request after dropping the owner. */
    if (o2n_commit_rc_retry(rc) && !(pool && z->last_failure == O2N_POOL_RESERVE)) {
        o2n_mem_request(why | O2N_WAIT_RESTORE);
    }
    return rc;
}

static uint32_t fault_map(uint64_t a, RestoreReason *why)
{
    if (why) {
        *why = RESTORE_MEMORY;
    }
    if (o2n_zram_out(&g_o2n_zram, a)) {
        return restore(a, true, false, false, NULL, why);
    }
    uint32_t rc = svcMapPhysicalMemory((void *)(uintptr_t)a, O2N_GB_CHUNK);
    if (o2n_commit_rc_waits(rc) && g_o2n_zram.spares) {
        o2n_zram_trim(&g_o2n_zram);
        rc = svcMapPhysicalMemory((void *)(uintptr_t)a, O2N_GB_CHUNK);
    }
    if (!rc) {
        o2n_gb_event(a, O2N_GB_CHUNK, O2N_GB_REMAP);
    }
    return rc;
}

/* The assembly caller clears the out bit and updates fault accounting.
   A failed pause is also retryable, but only after releasing phys_owner. */
static const O2nGbOps fragment_ops = {.map = o2n_commit_svc_map};

uint32_t o2n_zram_fault(uint64_t far)
{
    uint64_t a = far & ~(O2N_GB_CHUNK - 1);
    RestoreReason why = RESTORE_MEMORY;
    uint32_t rc = o2n_gb_full_out(&g_o2n_gb, a) ? fault_map(a, &why) :
                  o2n_gb_fragment_fault(&g_o2n_gb, far, &fragment_ops);
    if (o2n_commit_rc_retry(rc)) {
        note_retry(why);
        o2n_mem_request(why | (o2n_zram_out(&g_o2n_zram, a) ? O2N_WAIT_RESTORE : 0));
    }
    return rc;
}

static uint32_t aside_map(uint64_t far, uint64_t tls, RestoreReason *why)
{
    if (why) {
        *why = RESTORE_MEMORY;
    }
    O2nCommit *c = &g_o2n_commit;
    if (!far || !tls) {
        return UINT32_MAX;
    }
    if (far - c->base < __atomic_load_n(&c->limit, __ATOMIC_ACQUIRE)) {
        uint64_t idx = (far - c->base) >> c->shift;
        if (o2n_commit_zrec(c, idx)) {
            return restore(idx, true, true, false, NULL, why);
        }
        if (!c->map || !c->bitmap) {
            return UINT32_MAX;
        }
        uint32_t rc = c->map(c->base + (idx << c->shift), 1ull << c->shift);
        if (rc == O2N_COMMIT_RC_AGAIN) {
            /* The record changed between the load and the map's claim. */
            if (why) {
                *why = RESTORE_BUSY;
            }
            return O2N_COMMIT_RC_LOCK;
        }
        if (!rc && o2n_commit_mark(c, idx)) {
            __atomic_add_fetch(&c->faults, 1, __ATOMIC_RELAXED);
        }
        return rc;
    }

    uint64_t a = far & ~(O2N_GB_CHUNK - 1);
    uint64_t owner = 0;
    bool acquired = __atomic_compare_exchange_n(&g_o2n_phys_owner, &owner, tls, false,
                                                __ATOMIC_ACQUIRE, __ATOMIC_RELAXED);
    if (!acquired && owner != tls) {
        __atomic_add_fetch(&g_o2n_zram.wait_phys_owner, 1, __ATOMIC_RELAXED);
        if (why) {
            *why = RESTORE_OWNER;
        }
        return O2N_COMMIT_RC_LOCK;
    }
    uint32_t rc = 0;
    if (o2n_gb_full_out(&g_o2n_gb, a)) {
        rc = fault_map(a, why);
        if (!rc) {
            uint64_t bytes = o2n_gb_forget(&g_o2n_gb, a, O2N_GB_CHUNK);
            __atomic_add_fetch(&g_o2n_gb.taken, bytes, __ATOMIC_RELAXED);
            __atomic_add_fetch(&g_o2n_gb.faults, 1, __ATOMIC_RELAXED);
        }
    } else if (o2n_gb_is_out(&g_o2n_gb, far)) {
        rc = o2n_gb_fragment_fault(&g_o2n_gb, far, &fragment_ops);
    }
    if (acquired) {
        o2n_phys_released();
    }
    return rc;
}

/* Publish the same failure details the in-exception map paths report. */
static void note_aside_failure(O2nCommit *c, uint64_t far, bool lazy, bool restoring, uint32_t rc)
{
    if (restoring && o2n_commit_rc_retry(rc)) {
        __atomic_store_n(&c->restore_fail_far, far, __ATOMIC_RELAXED);
        __atomic_add_fetch(&c->restore_gave_up, 1, __ATOMIC_RELAXED);
    }
    if (!lazy) {
        __atomic_store_n(&g_o2n_gb.fail_addr, far & ~(O2N_GB_CHUNK - 1), __ATOMIC_RELAXED);
        __atomic_store_n(&g_o2n_gb.fail_rc, rc, __ATOMIC_RELAXED);
    } else if (!restoring) {
        uint64_t chunk = c->base + (((far - c->base) >> c->shift) << c->shift);
        o2n_commit_note_fail(c, chunk, rc);
    }
}

/* Called on a private stack after ReturnFromException, with preemption
   enabled. Priority 25 sits between the supervisor and graphics service.
   The terminal result belongs to the current slot until its return trap. */
bool o2n_commit_aside_fault(uint64_t far, uint32_t reason, uint32_t *terminal_rc)
{
    O2nCommit *c = &g_o2n_commit;
    uint64_t tls = (uint64_t)(uintptr_t)armGetTls();
    if (reason == O2N_COMMIT_ASIDE_PROBE) { /* Before supervision and game threads. */
        svcSleepThread(O2N_COMMIT_OOM_WAIT_NS);
        return !aside_map(far, tls, NULL);
    }
    if (tls == c->sup_tls || !__atomic_load_n(&g_o2n_reclaim_supervised, __ATOMIC_ACQUIRE)) {
        *terminal_rc = o2n_commit_aside_terminal_rc(c, reason, UINT32_MAX);
        return false;
    }
    int32_t own = o2n_gate_own_priority(NULL);
    s32 now;
    bool raised = own > 25 && !svcGetThreadPriority(&now, CUR_THREAD_HANDLE) && now == own &&
                  !svcSetThreadPriority(CUR_THREAD_HANDLE, 25);
    /* A preemption-disabled access has not attempted its map yet. A repeat
       needs only a delay (a transient permission change or IPC mapping). */
    uint32_t rc = 0;
    if (reason == O2N_COMMIT_ASIDE_REPEAT) {
        svcSleepThread(1000000);
    } else {
        RestoreReason why;
        O2nZramCard *card = g_o2n_zram.card;
        uint32_t seq = card ? __atomic_load_n(&card->result_seq, __ATOMIC_ACQUIRE) : 0;
        bool lazy = o2n_commit_inside(c, far);
        bool restoring = !lazy || o2n_commit_zrec(c, (far - c->base) >> c->shift);
        uint64_t started = armGetSystemTick();
        rc = aside_map(far, tls, &why);
        if (o2n_commit_rc_waits(rc) &&
            o2n_reclaim_release_reserve(0)) {
            rc = aside_map(far, tls, &why);
        }
        while (o2n_commit_rc_retry(rc)) {
            uint64_t elapsed = armTicksToNs(armGetSystemTick() - started);
            uint64_t wait_ns = o2n_commit_aside_wait_ns(c, elapsed);
            if (!wait_ns || __atomic_load_n(&g_o2n_phys_owner, __ATOMIC_RELAXED) == tls) {
                break;
            }
            note_retry(why);
            o2n_mem_request(restore_flags(why));
            if (o2n_commit_rc_waits(rc)) {
                __atomic_add_fetch(&c->oom_waits, 1, __ATOMIC_RELAXED);
            }
            /* Snapshot before the attempt to cover a result that arrives
               after submission but before WaitForAddress parks this thread. */
            if (why == RESTORE_OWNER) {
                o2n_phys_wait(tls, wait_ns);
            } else if (why == RESTORE_CARD && card) {
                svcWaitForAddress(&card->result_seq, ArbitrationType_WaitIfEqual, (s32)seq, wait_ns);
            } else {
                svcSleepThread(wait_ns);
            }
            if (card) {
                seq = __atomic_load_n(&card->result_seq, __ATOMIC_ACQUIRE);
            }
            rc = aside_map(far, tls, &why);
        }
        if (o2n_commit_rc_retry(rc)) {
            if (!c->oom_tries && why == RESTORE_OWNER) {
                /* Legacy retries can give the owner a short handoff. A
                   configured fault must not start another wait after its deadline. */
                o2n_phys_wait(tls, O2N_PHYS_POLL_NS);
                rc = aside_map(far, tls, &why);
            } else if (restoring && !c->oom_tries) {
                /* Pinned restores have no in-exception sleep. Yield for
                   reclaim between bounded single attempts. */
                o2n_mem_request(restore_flags(why));
                svcSleepThread(1000000);
            }
            if (o2n_commit_rc_retry(rc)) {
                __atomic_add_fetch(&g_o2n_zram.wait_exhausted, 1, __ATOMIC_RELAXED);
            }
        }
        *terminal_rc = o2n_commit_aside_terminal_rc(c, reason, rc);
        if (*terminal_rc) {
            note_aside_failure(c, far, lazy, restoring, rc);
        }
    }
    if (raised) {
        for (unsigned i = 0; i < 4 && own >= 0; i++) {
            svcSetThreadPriority(CUR_THREAD_HANDLE, own);
            int32_t next = o2n_gate_own_priority(NULL);
            if (next == own) {
                break;
            }
            own = next;
        }
    }
    return !rc;
}

static uint32_t restore_pool(uint64_t addr, O2nPoolStats *pool)
{
    return restore_physical(addr, false, pool);
}

uint32_t o2n_zram_materialize_pool(uint64_t addr, uint64_t size, O2nPoolStats *pool)
{
    return o2n_zram_back_pool(&g_o2n_zram, &g_o2n_gb, addr, size, restore_pool, pool);
}

static uint32_t restore_range(uint64_t addr, bool ipc_small)
{
    return restore_physical(addr, ipc_small, NULL);
}

uint32_t o2n_zram_materialize(uint64_t addr, uint64_t size)
{
    return o2n_zram_materialize_ex(addr, size, false);
}

uint32_t o2n_zram_materialize_ex(uint64_t addr, uint64_t size, bool ipc_small)
{
    return o2n_zram_back_ex(&g_o2n_zram, &g_o2n_gb, addr, size, restore_range, ipc_small);
}
