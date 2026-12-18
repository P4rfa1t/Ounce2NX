#pragma once

#include <stdint.h>
#include <stddef.h>

/* The watchdog only posts bounded requests; the worker owns all file I/O. */
void o2n_freeze_start(int priority);
typedef struct {
    uint64_t event, trigger, round, resume, gap;
    uint32_t frame, tier, skipped;
} O2nFreezeEvent;
void o2n_freeze_request(O2nFreezeEvent event);
extern uint64_t g_o2n_resume_ms;
void o2n_freeze_gpu(char *out, size_t size);
void o2n_gate_wait_snapshot(char *out, size_t size);
