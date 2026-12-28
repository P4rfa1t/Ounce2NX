/* CPU time for the frame pacing report (o2n/cpuload.h). */

#include "o2n/cpuload.h"

uint32_t o2n_fw_kind(uint32_t svc)
{
    switch (svc) {
    case 0x1C:
        return O2N_FW_CONDVAR;
    case 0x1A:
        return O2N_FW_LOCK;
    case 0x18:
        return O2N_FW_SYNC;
    case 0x34:
        return O2N_FW_ADDRESS;
    case 0x0B:
        return O2N_FW_SLEEP;
    case 0x21: /* SendSyncRequest */
    case 0x22: /* SendSyncRequestWithUserBuffer */
    case 0x23: /* SendAsyncRequestWithUserBuffer */
        return O2N_FW_IPC;
    default:
        return O2N_FW_OTHER;
    }
}

const char *o2n_fw_kind_name(uint32_t kind)
{
    static const char *const names[O2N_FW_KINDS] = {
        "condition variables", "locks", "sync objects", "address waits",
        "sleeps and yields", "IPC", "other",
    };
    return kind < O2N_FW_KINDS ? names[kind] : "?";
}

void o2n_cpu_begin(O2nCpuTable *t)
{
    t->pass++;
}

uint64_t o2n_cpu_delta(O2nCpuTable *t, uint64_t tid, uint64_t cpu)
{
    O2nCpuSeen *free_slot = 0;
    for (uint32_t i = 0; i < O2N_CPU_SEEN; i++) {
        O2nCpuSeen *e = &t->e[i];
        if (e->pass && e->tid == tid) {
            uint64_t d = cpu >= e->cpu ? cpu - e->cpu : 0;
            e->cpu = cpu;
            e->pass = t->pass;
            return d;
        }
        /* Free: never used, or not seen in the last pass or this one. */
        if (!free_slot && (!e->pass || e->pass + 1 < t->pass)) {
            free_slot = e;
        }
    }
    if (!free_slot) {
        t->full++;
        return 0;
    }
    free_slot->tid = tid;
    free_slot->cpu = cpu;
    free_slot->pass = t->pass;
    return cpu;
}

int o2n_tied_core(int now, const uint64_t work[3], uint64_t span)
{
    int most = now;
    for (int i = 0; i < 3; i++) {
        most = work[i] > work[most] ? i : most;
    }
    return work[most] >= span / 20 && work[most] - work[now] > work[now] / 4 ? most : now;
}

void o2n_top_add(O2nTopItem *top, uint32_t n, uint32_t *have, uint64_t id, uint64_t value,
                 uint32_t extra)
{
    uint32_t at = *have;
    while (at > 0 && top[at - 1].value < value) {
        at--;
    }
    if (at >= n) {
        return;
    }
    uint32_t last = *have < n ? *have : n - 1;
    for (uint32_t i = last; i > at; i--) {
        top[i] = top[i - 1];
    }
    top[at].id = id;
    top[at].value = value;
    top[at].extra = extra;
    if (*have < n) {
        (*have)++;
    }
}
