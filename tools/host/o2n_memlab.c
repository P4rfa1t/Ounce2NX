/* Small host ABI for the timeline model. Keep admission and packing thresholds
   in the runtime headers. No Switch SVCs, guest files or GPU are involved. */
#include "o2n/reclaim_sched.h"
#include "o2n/rt_heal.h"
#include "o2n/zram.h"

#ifdef _WIN32
#define LAB_API __declspec(dllexport)
#else
#define LAB_API
#endif

static O2nReclaimSched sched;

LAB_API void o2n_lab_reset(void)
{
    sched = (O2nReclaimSched){0};
}

/* Fixed-width words only. A tick is one policy sample, not a measured frame. */
LAB_API void o2n_lab_tick(uint32_t free_kib, uint32_t drop_kib, uint32_t pending,
                          uint32_t churn, uint32_t read_pct, uint32_t write_pct,
                          uint32_t *out)
{
    uint64_t left = (uint64_t)free_kib << 10;
    bool fall = o2n_reclaim_predict(left, (uint64_t)drop_kib << 10, 250);
    O2nReclaimTier tier = o2n_reclaim_sched_tier(left, fall, false, pending != 0);
    O2nReclaimPlan plan = o2n_reclaim_sched_plan(&sched, tier, O2N_SCHED_PACK |
                            O2N_SCHED_BIT(O2N_SCHED_ZERO) | O2N_SCHED_BIT(O2N_SCHED_SPILL), UINT32_MAX);
    O2nRawPressure p = {.free_bytes = left, .adaptive = true, .elevated = left < (384ull << 20),
                        .urgent = tier >= O2N_SCHED_URGENT, .falling = fall, .backlog = true,
                        .io_sampled = true, .pending = read_pct != 0, .churn_pct = churn,
                        .read_pct = read_pct, .write_pct = write_pct};
    O2nRawPlan raw = o2n_raw_spill_plan(p);
    out[0] = tier;
    out[1] = plan.budget[O2N_SCHED_OWN];
    out[2] = read_pct ? 0 : raw.quota;
    out[3] = raw.cold_sec;
    out[4] = fall;
    out[5] = O2N_ZRAM_CAP >> 10;
}

LAB_API uint32_t o2n_lab_fits(uint32_t free_kib, uint32_t need_kib, uint32_t sync)
{
    uint64_t left = (uint64_t)free_kib << 10, need = (uint64_t)need_kib << 10;
    return sync && o2n_gb_sync_span(0x21, false, 0, need) ? o2n_gb_sync_fits(left, need)
                                                        : o2n_gb_phys_fits(left, need);
}
