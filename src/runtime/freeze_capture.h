#pragma once

#include <stdint.h>
#include <stddef.h>

/* The watchdog only posts bounded requests; the worker owns all file I/O. */
void o2n_freeze_start(int priority);
typedef struct {
    uint64_t event, trigger, round, resume, gap;
    uint32_t frame, tier, skipped;
    const char *step, *reclaim; /* static strings at trigger, before worker delay */
    uint64_t prior_round, supervisor_ticks, watchdog_ticks, pause_ns;
    uint32_t trigger_frame;
} O2nFreezeEvent;

static inline uint64_t o2n_freeze_delta(uint64_t before, uint64_t after)
{
    return before != UINT64_MAX && after != UINT64_MAX && after >= before
               ? after - before : UINT64_MAX;
}
void o2n_freeze_request(O2nFreezeEvent event);
extern uint64_t g_o2n_resume_ms;
void o2n_freeze_gpu(char *out, size_t size);
void o2n_gate_wait_snapshot(char *out, size_t size);
