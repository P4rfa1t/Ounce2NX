/* Resume a lazy-heap fault after the unified entry has unpinned. */

#include <switch.h>

#include "o2n/commit.h"
#include "o2n/pinfault.h"
#include "o2n/zram.h"

O2nPinStat g_o2n_pin_stat;

/* The unified entry unpins first and runs this on its private stack.
   The caller has stopped peer threads. Never wait for memory here. */
uint32_t o2n_lzram_resume(uint64_t idx)
{
    O2nCommit *c = &g_o2n_commit;
    if (idx >= (__atomic_load_n(&c->limit, __ATOMIC_ACQUIRE) >> c->shift)) {
        return O2N_COMMIT_RC_LIMIT;
    }
    uint32_t rc = o2n_lzram_fault(idx);
    return rc == 1 ? O2N_COMMIT_RC_LIMIT : rc;
}
