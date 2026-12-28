#pragma once

#include "o2n/giveback.h"
#include "o2n/mem_wait.h"

/* Only aligned, transient synchronization words have a single page
   protected by the gate's in-flight argument record. */
static inline bool o2n_sync_resident(const O2nGiveback *gb, uint32_t svc, uint64_t addr,
                                     uint64_t size, bool pin)
{
    return !pin && size == 4 && !(addr & 3) &&
           ((svc >= 0x1A && svc <= 0x1D) || svc == 0x34 || svc == 0x35) &&
           !o2n_gb_is_out(gb, addr);
}

/* An owner timeout is terminal for this backing attempt. Never feed it
   back through the much longer failed-map retry loop. */
static inline bool o2n_owner_timeout(O2nOwnerWatch *watch, uint64_t self, uint64_t owner,
                                     uint64_t seq, uint64_t now, uint64_t start,
                                     uint64_t budget, uint64_t stale)
{
    return owner == self || now - start >= budget ||
           o2n_wait_stuck(watch, owner, seq, now, stale);
}
