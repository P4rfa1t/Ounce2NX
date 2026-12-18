#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* oom_want is still the address used for arbitration. Bit zero is also
   published by the exception assembly. Consumers exchange, never clear. */
enum {
    O2N_WAIT_MAP = 1u,
    O2N_WAIT_CARD = 2u,
    O2N_WAIT_LOCK = 4u,
    O2N_WAIT_THREADS = 8u,
    O2N_WAIT_GPU = 16u,
    O2N_WAIT_RESTORE = 32u,
    O2N_WAIT_PRESSURE = O2N_WAIT_MAP | O2N_WAIT_GPU,
};

/* Cover several 20 ms relief samples even if the fault loses its core.
   A successful peer must never cancel another waiter's window. */
#define O2N_RESTORE_WINDOW_TICKS (64ull * 19200ull)

static inline void o2n_restore_mark(uint64_t *last, uint64_t tick)
{
    uint64_t old = __atomic_load_n(last, __ATOMIC_RELAXED);
    while (tick > old && !__atomic_compare_exchange_n(last, &old, tick, false,
                                                       __ATOMIC_RELEASE, __ATOMIC_RELAXED)) {
    }
}

static inline bool o2n_restore_recent(uint64_t last, uint64_t now)
{
    return last && now - last < O2N_RESTORE_WINDOW_TICKS;
}

bool o2n_restore_lock_wanted(void);

/* NPDM priority range is 24..59. Larger numbers run later. */
#define O2N_RELIEF_PRIORITY 59

typedef enum {
    O2N_RELIEF_SKIP,
    O2N_RELIEF_PAUSE,
    O2N_RELIEF_DEMOTE,
} O2nReliefMode;

static inline O2nReliefMode o2n_relief_mode(uint32_t holds, bool wanted)
{
    return !holds ? O2N_RELIEF_SKIP : wanted ? O2N_RELIEF_DEMOTE : O2N_RELIEF_PAUSE;
}

static inline bool o2n_relief_can_demote(int32_t priority)
{
    return priority >= 0 && priority < O2N_RELIEF_PRIORITY;
}

static inline bool o2n_relief_can_restore(int32_t current)
{
    return current == O2N_RELIEF_PRIORITY;
}

/* Zero means leave the pause lock available for restore. */
static inline int64_t o2n_relief_slice(int64_t remaining, bool wanted)
{
    return wanted || remaining <= 0 ? 0 : remaining < 1000000 ? remaining : 1000000;
}

static inline bool o2n_reclaim_yield(bool wanted, bool failed, uint32_t pending,
                                     uint64_t left, uint64_t urgent)
{
    return wanted && !failed && !(pending & O2N_WAIT_PRESSURE) && left >= urgent;
}

static inline void o2n_wait_post(uint32_t *pending, uint32_t flags)
{
    __atomic_fetch_or(pending, flags, __ATOMIC_RELEASE);
}

static inline uint32_t o2n_wait_take(uint32_t *pending)
{
    return __atomic_exchange_n(pending, 0, __ATOMIC_ACQ_REL);
}

/* The card request is level-triggered in the card metadata. The supervisor
   polls that state every 5 ms even in synchronous fallback. Reposting CARD
   here would immediately wake the same supervisor until the reader finishes.
   Service an independent pressure request in this round, never discard it. */
static inline bool o2n_wait_yield_to_card(uint32_t taken, bool card_work)
{
    return card_work && !(taken & O2N_WAIT_PRESSURE);
}

/* A changed owner or release sequence restarts the no-progress timer,
   never the absolute deadline. */
typedef struct {
    uint64_t owner, sequence, since;
} O2nOwnerWatch;

static inline bool o2n_wait_stuck(O2nOwnerWatch *w, uint64_t owner, uint64_t seq,
                                  uint64_t now, uint64_t gap)
{
    if (!owner || owner != w->owner || seq != w->sequence) {
        *w = (O2nOwnerWatch){owner, seq, now};
        return false;
    }
    return now - w->since >= gap;
}

void o2n_mem_wait_brief(char *buf, size_t size);
void o2n_mem_request(uint32_t flags);
void o2n_phys_released(void);
void o2n_gpu_forecast(uint64_t bytes);

/* Two comparable pools of lookahead, capped at 64 MiB. A hint never
   authorizes a mapping or changes the physical fault reserve. */
static inline uint64_t o2n_pool_margin(uint64_t bytes)
{
    if (bytes < (1ull << 20)) {
        return 0;
    }
    return bytes >= (32ull << 20) ? 64ull << 20 : bytes * 2;
}
extern uint64_t g_o2n_phys_progress;
