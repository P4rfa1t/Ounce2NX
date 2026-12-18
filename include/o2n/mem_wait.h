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
