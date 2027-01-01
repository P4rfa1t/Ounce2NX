#include <assert.h>
#include <stdio.h>

#include "o2n/reclaim.h"
#include "o2n/rpace.h"
#include "o2n/oom.h"
#include "o2n/rt_heal.h"

static uint32_t priority, changes;
static bool fail_priority, promote_during_restore;
extern volatile uint32_t g_o2n_reclaim_low;

static bool scan_set_priority(uint32_t value)
{
    changes++;
    if (fail_priority) {
        return false;
    }
    if (promote_during_restore && value == 0x3B) {
        g_o2n_reclaim_low = 2;
    }
    priority = value;
    return true;
}

#define O2N_RECLAIM_BUDGET_TEST
#include "../src/runtime/reclaim.c"

static uint64_t released_skip;
static void release_skip(uint64_t idx)
{
    released_skip |= 1ull << idx;
}

static void own_backoff_test(void)
{
    const uint64_t mib = 1ull << 20;
    const uint64_t urgent = 384 * mib;
    O2nHeat heat = {0};
    assert(!own_backoff(&heat, 0, 1, 0, urgent, urgent, O2N_SCHED_WATCH, false));
    assert(own_backoff(&heat, 1, 9, 0, urgent, urgent, O2N_SCHED_WATCH, false));
    assert(!own_backoff(&heat, 1, 10, 0, urgent, urgent, O2N_SCHED_WATCH, false));
    heat.protect = true;
    assert(own_backoff(&heat, 0, 4, 0, urgent, urgent, O2N_SCHED_WATCH, false));
    assert(!own_backoff(&heat, 0, 5, 0, urgent, urgent, O2N_SCHED_WATCH, false));
    assert(own_backoff(&heat, 0, 9, 10, urgent, urgent, O2N_SCHED_WATCH, false));
    assert(!own_backoff(&heat, 1, 1, 10, urgent - 1, urgent, O2N_SCHED_WATCH, false));
    assert(!own_backoff(&heat, 1, 1, 10, 66 * mib, 0, O2N_SCHED_TIGHT, false));
    assert(!own_backoff(&heat, 1, 1, 10, urgent, urgent, O2N_SCHED_URGENT, false));
    assert(!own_backoff(&heat, 1, 1, 10, urgent, urgent, O2N_SCHED_OOM, false));
    assert(!own_backoff(&heat, 1, 1, 10, urgent, urgent, O2N_SCHED_WATCH, true));
}

static void refault_tracking(void)
{
    static RefaultTable table;
    table.release_skip = release_skip;
    const uint64_t normal = 320ull << 20;
    const uint64_t left = 200ull << 20, urgent_below = 384ull << 20;
    O2nReclaimTier tier = o2n_reclaim_sched_tier(left, false, left < urgent_below, false);
    assert(tier == O2N_SCHED_URGENT);
    assert(!own_hot_emergency(left, false, tier));
    assert(!o2n_pack_skip_age(1, left, own_hot_emergency(left, false, tier), true));
    assert(own_hot_emergency(left, true, tier));
    assert(own_hot_emergency(left, false, O2N_SCHED_OOM));
    assert(own_hot_emergency(63ull << 20, false, tier));
    assert(!own_hot_emergency(normal, false, O2N_SCHED_URGENT)); /* forecast */
    assert(own_hot_emergency(normal, true, O2N_SCHED_WATCH));
    assert(own_hot_emergency(normal, false, O2N_SCHED_OOM));
    assert(own_hot_emergency(O2N_SCHED_CRITICAL - 1, false, O2N_SCHED_TIGHT));
    assert(!own_hot_emergency(O2N_SCHED_CRITICAL, false, O2N_SCHED_TIGHT));
    refault_saved(&table, 0, UINT32_MAX - 4999, true);
    RefaultEntry *e = refault_slot(&table, 0, 0, false);
    assert(e && refault_resident(&table, e, 0, normal, false, false) == O2N_HOT_HOLD);
    assert(table.buckets[1][O2N_AGE_LT8] == 1);
    assert(refault_resident(&table, e, 1999, 0, true, true) == O2N_HOT_HOLD);
    assert(refault_resident(&table, e, 2000, 0, false, true) == O2N_HOT_BYPASS);
    assert(refault_resident(&table, e, 59999, normal, false, true) == O2N_HOT_HOLD);
    assert(refault_resident(&table, e, 60000, normal, false, true) == O2N_HOT_ALLOW);
    assert(table.held == 2 && table.bypass == 1 && table.buckets[1][O2N_AGE_LT8] == 1);
    assert(!refault_slot(&table, 0, 60000, false));
    assert(table.armed == 1 && table.expired == 1);
    assert(released_skip == 1);
    refault_saved(&table, 4, 100, false);
    e = refault_slot(&table, 4, 8100, false);
    assert(refault_resident(&table, e, 8100, normal, false, true) == O2N_HOT_ALLOW);
    assert(table.buckets[0][O2N_AGE_LT30] == 1 && !table.lost);
    assert(released_skip == (1 | (1ull << 4)));
    /* Shrink/holes retire stale guards without waiting for a scan lap. */
    refault_saved(&table, 5, 100, false);
    e = refault_slot(&table, 5, 101, false);
    assert(refault_resident(&table, e, 101, normal, false, false) == O2N_HOT_HOLD);
    refault_retire(&table, e);
    assert(table.expired == 2 && (released_skip & (1ull << 5)) && !e->id);
}

static void refault_collisions(void)
{
    static RefaultTable table;
    /* Force one full set of live guards and try to record a ninth save. */
    RefaultEntry *base = table.slots;
    for (unsigned i = 0; i < REFAULT_WAYS; i++) {
        base[i] = (RefaultEntry){.id = i + 2, .age = O2N_AGE_LT8};
    }
    refault_saved(&table, 0, 59999, true);
    assert(table.lost == 1 && !refault_slot(&table, 0, 59999, false));
    refault_saved(&table, 0, 60000, true);
    assert(refault_slot(&table, 0, 60000, false));
    assert(table.expired == REFAULT_WAYS && table.lost == 1);
}

static void velocity_windows(void)
{
    const uint64_t mib = 1ull << 20;
    const unsigned window[] = {50, 100, 250};
    for (unsigned i = 0; i < 3; i++) {
        PackFree history = {0};
        pack_falling(&history, 100, (328 + window[i]) * mib, 256 * mib);
        pack_falling(&history, 100 + window[i], 328 * mib, 256 * mib);
        assert(history.predict && history.rate[i] == 1000);
        pack_falling(&history, 100 + window[i] + PACK_PREDICT_HOLD_MS, 328 * mib, 256 * mib);
        assert(!history.predict);
    }
    /* A short drop between coarse samples must be visible even after
       the rolling buffer wraps. The longer windows remain flat. */
    PackFree rolling = {0};
    for (unsigned ms = 0; ms <= 425; ms += 5) {
        uint64_t left = (ms == 375 ? 608 : 528) * mib;
        assert(!pack_falling(&rolling, ms, left, 256 * mib));
    }
    assert(rolling.predict && rolling.rate[0] == 1600);
    assert(!rolling.rate[1] && !rolling.rate[2]);
    assert(!pack_falling(&rolling, 430, 528 * mib, 256 * mib));
    assert(rolling.predict);
    assert(!pack_falling(&rolling, 450, UINT64_MAX, 256 * mib));
    assert(!pack_falling(&rolling, 500, 528 * mib, 256 * mib));
    assert(!rolling.predict);

    PackFree burst = {0};
    pack_falling(&burst, 100, 2176 * mib + 831 * mib / 20, 256 * mib);
    pack_falling(&burst, 150, 2176 * mib, 256 * mib);
    assert(burst.predict && burst.rate[0] == 830);
    pack_falling(&burst, 155, 2176 * mib, 256 * mib);
    assert(burst.predict);
    pack_falling(&burst, 160, 2210 * mib, 256 * mib);
    assert(!burst.predict); /* recovered before the latch expires */

    PackFree calm = {0};
    unsigned last = 0, scans = 0;
    for (unsigned ms = 0; ms < 1000; ms += 5) {
        uint64_t left = (347 - ms / 16) * mib;
        bool fall = pack_falling(&calm, ms, left, 256 * mib);
        assert(!fall && !calm.predict);
        assert(o2n_reclaim_watch_scan(o2n_reclaim_sched_tier(left, fall, false, false),
                                      left, 256 * mib, false));
        if (!scans || o2n_reclaim_heap_scan_due(left, 0, false, (ms - last) * 1000000ull)) {
            scans++;
            last = ms;
        }
    }
    assert(scans == 4);
}

static void early_physical_pressure(void)
{
    const uint64_t mib = 1ull << 20, urgent = 384 * mib;
    PackFree calm = {0}, transition = {0}, steep = {0}, slow = {0};
    assert(!pack_falling(&calm, 100, 347 * mib, urgent));
    bool falling = pack_falling(&calm, 200, 282 * mib, urgent);
    assert(!falling && !physical_pack_target(282 * mib, falling, 0, false, urgent));
    O2nReclaimTier tier = o2n_reclaim_sched_tier(282 * mib, falling, false, false);
    bool watch = o2n_reclaim_watch_scan(tier, 282 * mib, 256 * mib, false);
    assert(watch && !o2n_reclaim_heap_scan_due(282 * mib, 0, false, 249999999));
    assert(o2n_reclaim_heap_scan_due(282 * mib, 0, false, 250000000));
    assert(!o2n_reclaim_heap_scan_due(200 * mib, 0, false, 50000000));
    assert(o2n_reclaim_heap_scan_due(200 * mib, 65536, false, 50000000));
    assert(o2n_reclaim_heap_scan_due(127 * mib, 0, false, 0));
    assert(o2n_reclaim_heap_scan_due(282 * mib, 0, true, 0));
    O2nRpace pace = o2n_rpace(282 * mib, 0, 0);
    assert(pace.every_ns == 2000000000ull);
    assert(!o2n_rpace_scan(&pace, 1999999999ull, 0));
    assert(o2n_rpace_scan(&pace, 2000000000ull, 0));
    assert(o2n_rpace_scan(&pace, 0, 32 * mib));
    pace = o2n_rpace(200 * mib, 0, 32 * mib);
    assert(pace.every_ns == 250000000ull);

    assert(!pack_falling(&transition, 100, 98 * mib, urgent));
    assert(!pack_falling(&transition, 125, 83 * mib, urgent));
    falling = pack_falling(&transition, 150, 82 * mib, urgent);
    assert(falling && physical_pack_target(82 * mib, falling, 0, false, urgent) == 146 * mib);
    assert(pack_falling(&transition, 225, 44 * mib, urgent));
    assert(!pack_falling(&transition, 2260, 23 * mib, urgent));
    assert(physical_pack_target(23 * mib, false, 0, false, urgent) == 128 * mib);
    assert(physical_pack_target(0, false, 0, false, urgent) == 128 * mib);

    assert(!pack_falling(&steep, 100, 420 * mib, urgent));
    assert(!pack_falling(&steep, 125, 325 * mib, urgent));
    falling = pack_falling(&steep, 150, 324 * mib, urgent);
    assert(falling && physical_pack_target(324 * mib, falling, 0, false, urgent) == 388 * mib);
    assert(!physical_pack_target(324 * mib, falling, 0, false, 256 * mib));
    assert(!pack_falling(&slow, 100, 253 * mib, urgent));
    assert(pack_falling(&slow, 1100, 120 * mib, urgent));

    assert(!physical_pack_target(72 * mib, false, 8 * mib, true, urgent));
    assert(physical_pack_target(71 * mib, false, 8 * mib, false, urgent) == 72 * mib);
    assert(physical_pack_target(64 * mib, false, UINT64_MAX, true, urgent) == 128 * mib);
    assert(!o2n_gb_phys_fits(O2N_GB_FAULT_RESERVE, O2N_GB_CHUNK));
    assert(o2n_gb_phys_fits(O2N_GB_FAULT_RESERVE + O2N_GB_CHUNK, O2N_GB_CHUNK));
}

static void gpu_demand(void)
{
    const uint64_t mib = 1ull << 20, ms = 19200, pool = 15 * mib / 4;
    const uint64_t hint = o2n_pool_margin(pool);
    O2nGpuDemand d = {0};
    o2n_gpu_demand_add(&d, 49 * ms, pool);
    assert(hint == 2 * pool && !o2n_gpu_demand_margin(&d, 49 * ms));
    assert(!o2n_gpu_lookahead(&d, 49 * ms, true, 512 * mib, 384 * mib, false, hint));
    for (unsigned i = 1; i < 8; i++) {
        o2n_gpu_demand_add(&d, (49 + i * 28) * ms, pool);
    }
    assert(o2n_gpu_demand_margin(&d, 245 * ms) == 60 * mib);
    assert(o2n_gpu_lookahead(&d, 245 * ms, true, 512 * mib, 768 * mib, false, hint));
    assert(!o2n_gpu_lookahead(&d, 245 * ms, true, 512 * mib, 768 * mib + 1, false, hint));
    assert(!o2n_gpu_lookahead(&d, 245 * ms, false, 512 * mib, 384 * mib, false, hint));
    assert(o2n_gpu_demand_margin(&d, 250 * ms) == 14 * pool);
    assert(!o2n_gpu_demand_margin(&d, 496 * ms));
    o2n_gpu_demand_add(&d, 496 * ms, pool);
    o2n_gpu_demand_add(&d, 245 * ms, UINT64_MAX); /* late writer to reused slot */
    assert(!o2n_gpu_lookahead(&d, 496 * ms, true, 512 * mib, 384 * mib, false, hint));
    o2n_gpu_demand_add(&d, 497 * ms, UINT64_MAX);
    assert(o2n_gpu_demand_margin(&d, 497 * ms) == 96 * mib);
}

static void raw_windows(void)
{
    assert(!o2n_raw_io_fresh(0, 250) && !o2n_raw_io_fresh(1, 502));
    assert(o2n_raw_io_fresh(1, 501));
    O2nRawSpill raw = {0};
    O2nRawWindows counts = {0};
    O2nRawPlan base = o2n_raw_plan(4, 15, false);
    O2nRawPlan t1 = o2n_raw_plan(8, 15, true), t2 = o2n_raw_plan(16, 15, true);
    o2n_raw_window_plan(&raw, &counts, base, 1000);
    for (unsigned i = 0; i < 3; ++i) {
        o2n_raw_spill_spend(&raw);
    }
    o2n_raw_window_plan(&raw, &counts, t1, 1040);
    assert(raw.window_left == 5 && raw.pass_left == 5);
    o2n_raw_window_plan(&raw, &counts, t2, 1080);
    for (unsigned i = 0; i < 3; ++i) {
        o2n_raw_spill_spend(&raw);
    }
    o2n_raw_window_plan(&raw, &counts, base, 1150);
    assert(!raw.window_left && !raw.pass_left);
    o2n_raw_window_plan(&raw, &counts, t2, 1249);
    assert(raw.window_left == 10 && counts.emergency_promotions == 2);
    o2n_raw_window_plan(&raw, &counts, base, 1250);
    assert(raw.window_left == 4 && !raw.pass_left && counts.tier_windows[2] == 1);
    o2n_raw_window_plan(&raw, &counts, t1, 1500);
    o2n_raw_window_plan(&raw, &counts, t1, 2000);
    assert(counts.tier_windows[0] == 1 && counts.tier_windows[1] == 1);
    assert(counts.emergency_promotions == 4);

    static O2nZramCard card;
    card.slot_bytes = O2N_CARDLOG_SLOT;
    card.packed_log = true;
    card.log.nslots = 128;
    card.log.free_pairs = 64;
    O2nRawPressure p = {.manual_rate = 8, .thrash = true, .churn_pct = 90};
    O2nRawPlan manual = o2n_card_raw_plan(&card, p);
    assert(manual.quota == 32 && manual.cold_sec == 15 && manual.pending_limit == 15);
    uint64_t rejected[O2N_RAW_REJECTIONS] = {0};
    uint32_t sync = 1;
    raw = (O2nRawSpill){.sync_readers = &sync};
    o2n_raw_window_plan(&raw, &counts, manual, 3000);
    card.demand_count = 1;
    o2n_raw_reject(rejected, o2n_card_raw_admission(&card, &raw));
    assert(rejected[O2N_RAW_BLOCK_READ] == 1 && rejected[O2N_RAW_READ_PRIO] == 1);
    card.demand_count = 0;
    o2n_raw_window_plan(&raw, &counts, manual, 3250);
    o2n_raw_reject(rejected, o2n_card_raw_admission(&card, &raw));
    assert(rejected[O2N_RAW_BLOCK_ROMFS] == 1);
    sync = 0;
    o2n_raw_window_plan(&raw, &counts, manual, 4250);
    assert(counts.tier_windows[3] == 2 && counts.emergency_promotions == 4);
    assert(raw.window_left == 32 && raw.pass_left == 32 && !raw.admitted);
    assert(o2n_card_raw_admission(&card, &raw) == O2N_RAW_REJECTIONS);
    o2n_raw_spill_spend(&raw);
    sync = 1;
    o2n_raw_window_plan(&raw, &counts, manual, 4300);
    assert(o2n_card_raw_admission(&card, &raw) == O2N_RAW_BLOCK_ROMFS);
    sync = 0;
    o2n_raw_window_plan(&raw, &counts, manual, 4400);
    assert(raw.window_left == 31 && raw.admitted == 1);
    card.raw_pending = 2;
    card.log.free_pairs = 2;
    o2n_raw_reject(rejected, o2n_card_raw_admission(&card, &raw));
    assert(rejected[O2N_RAW_BLOCK_PAIRS] == 1);
    card.log.free_pairs = 3;
    card.log.taken = 92;
    o2n_card_raw_mode(&card, 0, true);
    assert(o2n_card_raw_room(&card) && o2n_card_raw_admission(&card, &raw) == O2N_RAW_CARD);
    card.log.taken = 90;
    assert(o2n_card_raw_admission(&card, &raw) == O2N_RAW_REJECTIONS);
}

static void sparse_discovery(void)
{
    static O2nZramCard card;
    assert(!o2n_card_raw_room(NULL));
    card.log.nslots = 8192;
    card.slot_bytes = O2N_CARDLOG_SLOT;
    card.log.taken = 6143;
    assert(o2n_card_raw_room(&card));
    card.raw_pending = 1;
    assert(!o2n_card_raw_room(&card));
    const uint64_t bits[] = {UINT64_C(1) << 63 | 1, 5, UINT64_MAX};
    const uint64_t out[] = {0, 1, 0};
    uint32_t list[8];
    assert(sparse_list(bits, out, 129, 63, list, 2) == 2);
    assert(list[0] == 63 && list[1] == 66);
    assert(sparse_list(bits, out, 129, list[1] + 1, list, 8) == 4);
    assert(list[0] == 128 && list[1] == 0 && list[2] == 63 && list[3] == 66);
    assert(sparse_list(bits, NULL, 128, 64, list, 8) == 4);
    assert(list[0] == 64 && list[1] == 66 && list[2] == 0 && list[3] == 63);
    assert(!sparse_list(bits, bits, 129, 129, list, 8));
    assert(!sparse_list(bits, NULL, 0, 0, list, 8));
}

static void net_scan_policy(void)
{
    const uint64_t mib = 1ull << 20, page = 64ull << 10;
    O2nNetScan scan = {0};
    O2nNetSample now = {.ms = 100, .free_bytes = 480 * mib};
    o2n_net_sample(&scan, now);
    assert(!scan.stalled);
    now.ms += 500;
    now.reclaimed += 10 * page;
    now.restored += 32 * page;
    now.saves += 80;
    now.fast += 32;
    now.free_bytes -= 4 * mib;
    o2n_net_sample(&scan, now);
    assert(scan.stalled && scan.net_kib == -1408 && scan.fast == 32 && scan.free_delta_mib == -4);
    uint32_t chunks = 512;
    uint64_t queries = UINT64_MAX;
    assert(net_scan_budget(&scan, now.ms, now.free_bytes, 256 * mib, false, false, false, false,
                           now.reclaimed, now.restored, &chunks, &queries) == NET_THROTTLED);
    assert(chunks == 128 && queries == 32);

    /* Even a slow decline needs the full budget below 192 MiB. */
    static const struct {
        unsigned before, after;
        NetDecision decision;
    } cases[] = {
        {129, 107, NET_BYPASS},
        {150, 128, NET_BYPASS},
        {192, 191, NET_BYPASS},
        {128, 128, NET_THROTTLED},
        {66, 128, NET_THROTTLED},
        {193, 192, NET_THROTTLED},
    };
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        O2nNetScan active = {.prev = {.ms = 100, .free_bytes = cases[i].before * mib}};
        O2nNetSample sample = now;
        sample.free_bytes = cases[i].after * mib;
        o2n_net_sample(&active, sample);
        assert(active.stalled && active.free_delta_mib == (int64_t)cases[i].after - cases[i].before);
        chunks = 512;
        queries = UINT64_MAX;
        assert(net_scan_budget(&active, sample.ms, sample.free_bytes, 0, false, false, false, false,
                               sample.reclaimed, sample.restored, &chunks, &queries) == cases[i].decision);
        bool bypass = cases[i].decision == NET_BYPASS;
        assert(chunks == (bypass ? 512 : 128) && queries == (bypass ? UINT64_MAX : 32));
    }

    /* Each guard alone preserves both limits even with a fresh stalled sample. */
    for (unsigned i = 0; i < 8; ++i) {
        O2nNetScan active = scan;
        uint64_t left = i == 4 ? O2N_SCHED_CRITICAL : i == 5 ? 300 * mib :
                        i == 6 ? now.free_bytes - 16 * mib : i == 7 ? UINT64_MAX : now.free_bytes;
        active.prev.free_bytes = i == 6 ? now.free_bytes : left;
        chunks = i == 0 ? 16384 : 1024;
        queries = i == 0 ? UINT64_MAX : 256;
        assert(net_scan_budget(&active, now.ms + 1, left, i == 5 ? 384 * mib : 0,
                               i == 0, i == 1, i == 2, i == 3, now.reclaimed, now.restored,
                               &chunks, &queries) == NET_BYPASS);
        assert(chunks == (i == 0 ? 16384 : 1024) && queries == (i == 0 ? UINT64_MAX : 256));
    }
    O2nNetScan saved = scan;
    assert(net_scan_budget(&scan, now.ms + 10, now.free_bytes, 0, false, false, false, false,
                           now.reclaimed + 2 * page, now.restored, &chunks, &queries) == NET_FULL);
    assert(!scan.stalled && chunks == 1024 && queries == 256);
    assert(net_scan_budget(&saved, now.ms + 501, now.free_bytes, 0, false, false, false, false,
                           now.reclaimed, now.restored, &chunks, &queries) == NET_FULL);

    for (unsigned i = 0; i < 3; ++i) {
        now.ms += 500;
        now.reclaimed += (32 + i) * page;
        now.restored += 32 * page;
        now.fast += 32;
        o2n_net_sample(&scan, now);
        assert(scan.stalled == (i <= 1) && scan.net_kib == (int64_t)i * 64);
    }
    now.ms += 500;
    now.fast += 25; /* Below 40% of the 64-chunk denominator floor. */
    now.restored += 25 * page;
    o2n_net_sample(&scan, now);
    assert(!scan.stalled);
    now.ms += 500;
    now.fast += 32;
    now.restored += 32 * page;
    now.free_bytes -= 32 * mib; /* 64 MiB/s */
    o2n_net_sample(&scan, now);
    assert(!scan.stalled && scan.free_delta_mib == -32);
    now.ms += 500;
    now.fast += 32;
    now.restored += 32 * page;
    o2n_net_sample(&scan, now);
    assert(scan.stalled);
    now.ms += 500;
    now.fast = 0;
    o2n_net_sample(&scan, now);
    assert(!scan.stalled && !scan.fast && !scan.net_kib);
}

static void own_scan_limits(void)
{
    O2nZeroFeedback f = {0};
    uint64_t queries;
    const uint64_t bits = UINT64_C(1) << 63;
    assert(reclaim_skipped(NULL, 1, 0));
    assert(reclaim_skipped(&bits, 0, 0));
    assert(reclaim_skipped(&bits, 1, 64));
    assert(reclaim_skipped(&bits, 1, 63));
    assert(!reclaim_skipped(&bits, 1, 62));
    const uint64_t base = 0x100000;
    assert(heap_skipped(&bits, 1, base, 16, base - 1));
    assert(!heap_skipped(&bits, 1, base, 16, base));
    assert(!heap_skipped(&bits, 1, base, 16, base + (63u << 16) - 1));
    assert(heap_skipped(&bits, 1, base, 16, base + (63u << 16)));
    assert(heap_skipped(&bits, 1, base, 16, base + (64u << 16)));
    assert(!own_scan_budget(NULL, false, false, false, &queries));
    assert(!own_scan_budget(&f, false, false, false, NULL));
    assert(own_scan_budget(&f, false, false, false, &queries) == 16384);
    assert(queries == UINT64_MAX);

    /* Even the first pressure pass bounds fragmented mappings. */
    for (unsigned i = 0; i <= 6; i++) {
        uint32_t chunks = own_scan_budget(&f, false, true, false, &queries);
        assert(chunks == (1024u >> (i / 2)));
        assert(queries == chunks / 4);
        o2n_zero_feedback(&f, chunks * O2N_GB_CHUNK, 0);
    }
    assert(own_scan_budget(&f, false, true, true, &queries) == 16384);
    assert(queries == UINT64_MAX && !f.misses);
    o2n_zero_feedback(&f, 409ull << 20, 1ull << 20);
    o2n_zero_feedback(&f, 442ull << 20, 0);
    assert(own_scan_budget(&f, false, true, false, &queries) == 512);
    assert(queries == 128);
    o2n_zero_feedback(&f, 32ull << 20, 1ull << 20);
    assert(own_scan_budget(&f, false, true, false, &queries) == 1024);
    assert(queries == 256);
    assert(own_scan_budget(&f, true, true, false, &queries) == 512);
    assert(queries == 128);
    assert(own_scan_budget(&f, true, true, true, &queries) == 512);
    assert(queries == UINT64_MAX);
}

static void own_exclusions(void)
{
    const uint64_t chunk = O2N_GB_CHUNK, base = 2 * chunk;
    const uint64_t end = base + 2048 * chunk;
    uint64_t pools[32] = {0}, held[32] = {0};
    for (unsigned i = 0; i < 8192 + 128 + 1; i++) {
        own_mark(pools, base, end, base + 4 * chunk, chunk);
    }
    assert(own_marked(pools, base, end, base + 4 * chunk, chunk));
    assert(!own_marked(pools, base, end, base + 5 * chunk, chunk));
    for (unsigned i = 0; i < 1024; i++) {
        own_mark(held, base, end, base + 2 * i * chunk + 1, 1);
        own_mark(pools, base, end, 0, base);
        own_mark(pools, base, end, end, chunk);
    }
    for (unsigned i = 0; i < 1024; i++) {
        uint64_t at = base + 2 * i * chunk;
        assert(own_marked(held, base, end, at, chunk));
        assert(!own_marked(held, base, end, at + chunk, chunk));
    }
    assert(!own_marked(pools, base, end, base, chunk));
    own_mark(pools, base, end, base - 1, 2);
    assert(own_marked(pools, base, end, base, chunk));
    own_mark(pools, base, end, base + 64 * chunk - 1, chunk + 2);
    assert(!own_marked(pools, base, end, base + 62 * chunk, chunk));
    assert(own_marked(pools, base, end, base + 63 * chunk, chunk));
    assert(own_marked(pools, base, end, base + 64 * chunk, chunk));
    assert(own_marked(pools, base, end, base + 65 * chunk, chunk));
    assert(!own_marked(pools, base, end, base + 66 * chunk, chunk));
    own_mark(pools, base, end, end - 1, UINT64_MAX);
    assert(!own_marked(pools, base, end, end - 2 * chunk, chunk));
    assert(own_marked(pools, base, end, end - chunk, chunk));
    assert(own_marked(NULL, base, end, base, chunk));
}

static void probe_fixup(void)
{
    const uint64_t tls = 0x20000, pc = 0x10000, far = 0x40008;
    const uint32_t translation = (0x24u << 26) | 0x06, permission = (0x24u << 26) | 0x4d;
    const O2nReclaimProbe armed = {tls, pc, far}, disarmed = {0, pc, far};
    assert(o2n_reclaim_probe_matches(&armed, tls, pc, far, translation));
    assert(o2n_reclaim_probe_matches(&armed, tls, pc, far, permission));
    assert(!o2n_reclaim_probe_matches(&disarmed, 0, pc, far, translation));
    assert(!o2n_reclaim_probe_matches(&armed, tls + 0x1000, pc, far, permission));
    assert(!o2n_reclaim_probe_matches(&armed, tls, pc + 4, far, translation));
    assert(!o2n_reclaim_probe_matches(&armed, tls, pc, far + 8, translation));
    assert(!o2n_reclaim_probe_matches(&armed, tls, pc, far, translation | (1u << 10)));
    assert(!o2n_reclaim_probe_matches(&armed, tls, pc, far, (0x20u << 26) | 0x06));
}

static void oom_adaptive(void)
{
    const int64_t mib = 1ll << 20;
    assert(o2n_oompass_spare(0, 0) == 16 * (uint64_t)mib);
    assert(o2n_oompass_spare(16 * mib, 1) == 32 * (uint64_t)mib);
    assert(o2n_oompass_spare(32 * mib, 1) == 64 * (uint64_t)mib);
    assert(o2n_oompass_spare(64 * mib, 1) == 64 * (uint64_t)mib);
    assert(o2n_oompass_spare(64 * mib, O2N_OOMPASS_CALM_NS) == 16 * (uint64_t)mib);
    O2nOomPass p = {.spare = 16 * mib, .waits = UINT64_MAX, .got = 4 * mib};
    assert(!o2n_oompass_done(&p, 0, -2 * mib)); /* wait counter wraps */
    assert(!o2n_oompass_done(&p, 0, -3 * mib)); /* growing slab debt */
    assert(!o2n_oompass_done(&p, 0, 14 * mib - 1));
    assert(o2n_oompass_done(&p, 0, 14 * mib));
    assert(!o2n_oompass_done(&p, 1, 14 * mib));
    assert(!o2n_oompass_done(&p, 1, 29 * mib));
    assert(o2n_oompass_done(&p, 1, 30 * mib));
    assert(oompass_limit(&p, 4 * mib, 128 * mib, true) == 26 * (uint64_t)mib);
    assert(oompass_limit(&p, 4 * mib, 8 * mib, true) == 8 * (uint64_t)mib);
    assert(oompass_limit(&p, 4 * mib, 128 * mib, false) == 128 * (uint64_t)mib);
    assert(oompass_limit(NULL, 4 * mib, 128 * mib, true) == 128 * (uint64_t)mib);
    assert(oompass_limit(&p, 31 * mib, 128 * mib, true) == 0);
    p.got = INT64_MIN;
    assert(o2n_oompass_done(&p, 1, INT64_MAX));
}

static void pass_accounting(void)
{
    const uint64_t chunk = O2N_GB_CHUNK, slab = O2N_ZRAM_SLAB;
    int64_t net = reclaim_delta(chunk, 0, slab);
    net += reclaim_delta(chunk, slab, slab);
    assert(net == -131072 && !reclaimed_bytes(net));
    net += reclaim_delta(chunk, slab, 0);
    assert(reclaimed_bytes(net) == 196608);
    assert(reclaim_delta(0, 0, slab) == -(int64_t)slab);
    for (unsigned flags = 0; flags < 32; ++flags) {
        assert(pass_complete(flags & 1, flags & 2, flags & 4, flags & 8, flags & 16) == !flags);
    }
}

static void scan_priority(void)
{
    priority = 24;
    o2n_reclaim_read_end(o2n_reclaim_read_begin());
    assert(!changes && priority == 24);

    g_o2n_reclaim_low = 1;
    priority = 0x3B;
    bool outer = o2n_reclaim_read_begin();
    assert(outer && priority == 24);
    bool inner = o2n_reclaim_read_begin();
    o2n_reclaim_read_end(inner);
    assert(!inner && priority == 24 && changes == 1);
    o2n_reclaim_read_end(outer);
    assert(priority == 0x3B && changes == 2);

    fail_priority = true;
    o2n_reclaim_read_end(o2n_reclaim_read_begin());
    assert(changes == 3 && priority == 0x3B);
    fail_priority = false;

    outer = o2n_reclaim_read_begin();
    g_o2n_reclaim_low = 2;
    o2n_reclaim_read_end(outer);
    o2n_reclaim_read_end(o2n_reclaim_read_begin());
    scan_restore_priority(&g_o2n_reclaim_low, 0x3B); /* Pass exit after permanent promotion. */
    assert(outer && priority == 24 && changes == 4);
    O2nCommit c = {0};
    scan_read_end(&c, scan_read_begin(&c));
    assert(!g_scan_reads.bursts && changes == 4);
    g_o2n_reclaim_low = 1;
    priority = 0x3B;
    ScanRead read = scan_read_begin(&c);
    c.oom_waits++;
    promote_during_restore = true;
    scan_read_end(&c, read);
    assert(priority == 24 && changes == 7 && g_o2n_reclaim_low == 2);
    assert(g_scan_reads.bursts == 1 && g_scan_reads.boosted == 1);
    assert(g_scan_reads.overlap == 1 && !g_scan_reads.low_overlap);
    promote_during_restore = false;
    g_o2n_reclaim_low = 1;
    priority = 0x3B;
    fail_priority = true;
    c.oom_want = O2N_WAIT_RESTORE;
    read = scan_read_begin(&c);
    c.oom_want = 0;
    scan_read_end(&c, read);
    assert(priority == 0x3B && g_scan_reads.low_overlap == 1);
    fail_priority = false;
    c.oom_want = O2N_WAIT_GPU;
    scan_read_end(&c, scan_read_begin(&c));
    assert(g_scan_reads.bursts == 3 && g_scan_reads.boosted == 2 && g_scan_reads.overlap == 2);
    unsigned before = changes;
    scan_read_finish(&c); /* Empty pass. */
    assert(changes == before);
    for (unsigned chunk = 0; chunk < 256; ++chunk) {
        for (unsigned page = 0; page < 16; ++page) {
            scan_read_first(&c, &g_pass_read);
        }
    }
    for (unsigned chunk = 0; chunk < 128; ++chunk) {
        scan_read_first(&c, &g_pass_read); /* Physical cursor in the same pass. */
    }
    assert(changes == before + 1 && priority == 24);
    c.oom_want = O2N_WAIT_MAP;
    c.oom_waits += 2; /* Pending plus multiple arrivals count as one overlapping burst. */
    scan_read_finish(&c);
    assert(!g_pass_read.started && g_scan_reads.bursts == 4);
    assert(changes == before + 2 && priority == 0x3B);
    assert(g_scan_reads.overlap == 3 && g_scan_reads.boosted == 3);
    fail_priority = true;
    for (unsigned chunk = 0; chunk < 256; ++chunk) {
        scan_read_first(&c, &g_pass_read);
    }
    scan_read_finish(&c);
    assert(!g_pass_read.started && g_scan_reads.bursts == 5 && g_scan_reads.boosted == 3);
    assert(changes == before + 3 && g_scan_reads.low_overlap == 2);
    fail_priority = false;
    g_o2n_reclaim_low = 0;
}

static void heap_restore_rescue(void)
{
    static O2nHeapCard h;
    for (unsigned i = 1; i <= 5; i++) {
        heap_map_result(&h, true, 0, O2N_GB_CHUNK - 1);
        heap_map_request(&h, 0, O2N_WAIT_MAP);
        assert(h.restore_rescue == (i >= 4));
    }
    assert(h.empty_map_passes == 4);
    heap_map_request(&h, 0, O2N_WAIT_GPU);
    assert(!h.restore_rescue);
    heap_map_request(&h, O2N_GB_CHUNK, O2N_WAIT_MAP);
    assert(!h.restore_rescue && !h.empty_map_passes);
    heap_map_result(&h, true, 0, 0);
    heap_map_result(&h, true, 4096, 0);
    assert(!h.empty_map_passes);
    heap_map_result(&h, true, 0, 0);
    heap_map_result(&h, false, 0, 0);
    assert(!h.empty_map_passes);
}

static void sync_backing(void)
{
    O2nGiveback gb = {0};
    uint64_t bits = 0, base = 4 * O2N_GB_CHUNK;
    uint64_t word = base + 0x7fc;
    assert(o2n_gb_init(&gb, base, 2 * O2N_GB_CHUNK, &bits));
    bits = 2; /* A hole elsewhere must not serialize a resident mutex. */
    assert(o2n_sync_resident(&gb, 0x1c, word, 4, false));
    assert(o2n_sync_resident(&gb, 0x1a, word, 4, false));
    assert(!o2n_sync_resident(&gb, 0x1c, word + O2N_GB_CHUNK, 4, false));
    assert(!o2n_sync_resident(&gb, 0x1c, word, 4, true));
    assert(!o2n_sync_resident(&gb, 0x1c, word, 8, false));
    assert(!o2n_sync_resident(&gb, 0x1c, word + 1, 4, false));
    assert(!o2n_sync_resident(&gb, 0x15, word, 4, false));

    gb.own = true;
    assert(o2n_gb_defer_fresh(&gb, base, O2N_COMMIT_PAGE, 0));
    assert(!o2n_sync_resident(&gb, 0x1c, word, 4, false));
    assert(o2n_sync_resident(&gb, 0x1c, word + O2N_COMMIT_PAGE, 4, false));

    /* Millisecond ticks. A stale owner trips before the overall deadline.
       Progress restarts only the stale timer, never the total budget. */
    O2nOwnerWatch watch = {0};
    for (unsigned ms = 0; ms < 250; ms += 5) {
        assert(!o2n_owner_timeout(&watch, 1, 2, 7, ms, 0, 500, 250));
    }
    assert(o2n_owner_timeout(&watch, 1, 2, 7, 250, 0, 500, 250));
    assert(!o2n_owner_timeout(&watch, 1, 2, 8, 255, 0, 500, 250));
    assert(o2n_owner_timeout(&watch, 1, 3, 9, 500, 0, 500, 250));
    assert(o2n_owner_timeout(&watch, 1, 1, 9, 0, 0, 500, 250));
}

static bool incomplete, new_thread;
static uint32_t pause_error, paused, resumed;

bool o2n_gate_threads_complete(void)
{
    return !incomplete;
}

uint32_t o2n_gate_threads(uint32_t *out, uint32_t max)
{
    assert(max >= 3);
    out[0] = 11;
    out[1] = 22;
    out[2] = new_thread && paused ? 44 : 33;
    return 3;
}

uint32_t o2n_gate_pause_threads(const uint32_t *handles, uint32_t count, bool allow_self,
                                uint32_t *stopped, uint32_t *n)
{
    assert(!allow_self && count == 3 && !*n);
    paused = pause_error ? 2 : count;
    memcpy(stopped, handles, paused * sizeof(*stopped));
    *n = paused;
    return pause_error;
}

uint32_t o2n_gate_resume_threads(const uint32_t *stopped, uint32_t count)
{
    assert(count == paused);
    for (uint32_t i = 0; i < count; i++) {
        assert(stopped[i] == 11 * (i + 1));
    }
    resumed = count;
    return 0;
}

static void pause_rollback(void)
{
    PausedGame game;
    pause_error = 7;
    assert(pause_game(&game) == 7);
    assert(resume_game(&game) && resumed == 2);

    pause_error = 0;
    paused = 0;
    new_thread = true;
    assert(pause_game(&game) == UINT32_MAX);
    assert(resume_game(&game) && resumed == 3);

    new_thread = false;
    assert(!pause_game(&game));
    assert(resume_game(&game) && resumed == 3);

    incomplete = true;
    paused = 0;
    assert(pause_game(&game) == UINT32_MAX);
    assert(resume_game(&game) && !resumed);
}

#include "o2n/cardq.h"

static void writer_limits(void)
{
    const uint64_t mib = 1ull << 20;
    assert(o2n_card_write_batch_limit(96 * mib, false, false, 0, 10, false) == 16);
    assert(o2n_card_write_batch_limit(96 * mib - 1, false, false, 0, 10, false) == 8);
    assert(o2n_card_write_batch_limit(32 * mib, false, false, 0, 10, true) == 8);
    assert(o2n_card_write_batch_limit(32 * mib - 1, false, false, 0, 10, true) == 4);
    assert(o2n_card_write_batch_limit(0, false, false, 0, 10, false) == 8);
    assert(o2n_card_write_batch_limit(128 * mib, true, false, 0, 0, false) == 8);
    assert(o2n_card_write_batch_limit(128 * mib, false, true, 0, 0, true) == 4);
    assert(o2n_card_write_batch_limit(128 * mib, false, true, 0, 0, false) == 8);
    assert(o2n_card_write_batch_limit(128 * mib, false, false, 4, 1, false) == 8);
    assert(o2n_card_write_batch_limit(128 * mib, false, false, 4, 0, false) == 16);
    assert(o2n_cardq_recent_wait(1, O2N_CARDQ_TICK_HZ / 2));
    assert(!o2n_cardq_recent_wait(1, 1 + O2N_CARDQ_TICK_HZ / 2));
    for (unsigned kib = 64; kib <= 256; kib *= 2) {
        assert(o2n_card_piece_bytes(kib, 96 * mib, false, false, false) == kib * 1024);
        assert(o2n_card_piece_bytes(kib, 96 * mib - 1, false, false, false) == 65536);
        assert(o2n_card_piece_bytes(kib, 48 * mib, false, false, false) == 65536);
        assert(o2n_card_piece_bytes(kib, 48 * mib - 1, false, false, false) == 32768);
        assert(o2n_card_piece_bytes(kib, 128 * mib, true, false, false) == 65536);
        assert(o2n_card_piece_bytes(kib, 128 * mib, false, true, false) == 32768);
        assert(o2n_card_piece_bytes(kib, 128 * mib, false, false, true) == 32768);
    }
    assert(o2n_card_piece_bytes(16, 0, true, true, true) == 16384);
    assert(o2n_card_piece_bytes(67, 128 * mib, false, false, false) == 65536);
}

int main(void)
{
    writer_limits();
    net_scan_policy();
    O2nPackPolicy policy = {.thrash = true};
    assert(packing_floor(O2N_PACK_BURST_AUTO, &policy) == 10);
    assert(!packing_floor(O2N_PACK_BURST_OFF, &policy));
    policy.thrash = false;
    assert(!packing_floor(O2N_PACK_BURST_AUTO, &policy));
    assert(physical_slice_ns(224ull << 20, false, false, false) == 16000000);
    assert(!physical_slice_ns((224ull << 20) - 1, false, false, false));
    assert(!physical_slice_ns((192ull << 20) - 1, false, false, false));
    assert(!physical_slice_ns(256ull << 20, true, false, false));
    assert(!physical_slice_ns(256ull << 20, false, true, false));
    assert(!physical_slice_ns(256ull << 20, false, false, true));
    assert(shared_write_bytes(0) == 131072 && shared_write_bytes(128) == 131072);
    assert(shared_write_bytes(256) == 131072);
    assert(shared_write_bytes(4) == 4096);
    pause_rollback();
    sync_backing();
    own_backoff_test();
    refault_tracking();
    refault_collisions();
    velocity_windows();
    early_physical_pressure();
    raw_windows();
    const unsigned mode = O2N_PACK_BURST_AUTO;
    assert(hold_extra_pack(mode, true, 32ull << 20, false, false, 0));
    assert(!hold_extra_pack(mode, true, (32ull << 20) - 1, false, false, 0));
    assert(!hold_extra_pack(mode, true, 64ull << 20, false, false, 0));
    assert(!hold_extra_pack(mode, true, 48ull << 20, false, true, 0));
    assert(!hold_extra_pack(mode, true, 48ull << 20, true, false, 0));
    assert(!hold_extra_pack(mode, true, 48ull << 20, false, false, 65536));
    assert(!hold_extra_pack(mode, false, 48ull << 20, false, false, 0));
    assert(!hold_extra_pack(O2N_PACK_BURST_ON, true, 48ull << 20, false, false, 0));
    assert(raw_sample_room(383, 512) && !raw_sample_room(384, 512));
    assert(raw_sample_room(191, 256) && !raw_sample_room(192, 256));
    heap_restore_rescue();
    scan_priority();
    oom_adaptive();
    pass_accounting();
    assert(o2n_pack_tight((350ull << 20) - 1) && !o2n_pack_tight(350ull << 20));
    assert(tight_kept((200ull << 20) - 1) && !tight_kept(200ull << 20));
    assert(o2n_pack_early_due(true, (350ull << 20) - 1, 250000000ull));
    assert(!o2n_pack_early_due(true, 350ull << 20, 250000000ull));
    const uint64_t mib = 1ull << 20;
    const uint64_t target = 32 * mib;
    assert(!o2n_gpu_cold_pressure(false, 0));
    assert(o2n_gpu_cold_pressure(true, 192 * mib - 1));
    assert(!o2n_gpu_cold_pressure(true, 192 * mib));
    assert(o2n_gpu_backing_cap(0) == 0);
    assert(o2n_gpu_backing_cap(120) == 120);
    O2nGbAttempt backing = {.need = 4 * mib, .available = 16 * mib};
    assert(o2n_gpu_backing_cap(o2n_rt_backing_ms(true, true, true, 20,
                                               backing.need, backing, false)) == 200);
    assert(o2n_gpu_backing_cap(o2n_rt_backing_ms(true, true, true, 20,
                                               backing.need, backing, true)) == 200);
    assert(!o2n_gpu_backing_cap(o2n_rt_backing_ms(true, true, true, 2,
                                                backing.need, backing, true)));
    assert(o2n_gpu_cold_partial(0x21, target, target / 4096, target, true));
    assert(!o2n_gpu_cold_partial(0xe2, target, target / 4096, target, true));
    assert(!o2n_gpu_cold_partial(0x21, target, target / 4096, target, false));
    assert(o2n_reclaim_kept_needed(true, false, 0, target));
    assert(o2n_reclaim_kept_needed(true, false, 2 * mib, target));
    assert(o2n_reclaim_kept_needed(true, false, 31 * mib, target));
    assert(!o2n_reclaim_kept_needed(true, false, target, target));
    assert(!o2n_reclaim_kept_needed(true, false, 33 * mib, target));
    assert(!o2n_reclaim_kept_needed(false, false, 0, target));
    assert(!o2n_reclaim_kept_needed(true, true, 2 * mib, target));
    assert(o2n_reclaim_paced(false, false, false, 48ull << 20));
    assert(!o2n_reclaim_paced(false, false, false, 32ull << 20));
    assert(!o2n_reclaim_paced(false, false, true, 96ull << 20));
    assert(!o2n_reclaim_paced(true, false, false, 96ull << 20));
    assert(!o2n_reclaim_paced(false, true, false, 96ull << 20));
    assert(o2n_reclaim_regular_ns(true, 149 * mib) == 120000000);
    assert(!o2n_reclaim_regular_ns(false, 149 * mib));
    assert(!o2n_reclaim_regular_ns(true, 128 * mib - 1));
    uint64_t pause_ns = 8000000, gap_ns = 2000000;
    o2n_reclaim_pace(&pause_ns, &gap_ns);
    assert(pause_ns == 4000000 && gap_ns == 16000000);
    pause_ns = 2000000;
    gap_ns = 25000000;
    o2n_reclaim_pace(&pause_ns, &gap_ns);
    assert(pause_ns == 2000000 && gap_ns == 25000000);
    assert(o2n_reclaim_pause_budget(4000000, true, false, false) == 2000000);
    assert(o2n_reclaim_pause_budget(1500000, true, false, false) == 1500000);
    assert(o2n_reclaim_pause_budget(8000000, false, false, false) == 8000000);
    assert(o2n_reclaim_pause_budget(8000000, true, true, false) == 8000000);
    assert(o2n_reclaim_pause_budget(8000000, true, false, true) == 8000000);
    assert(o2n_pack_ask_ready(4 * mib, false));
    assert(!o2n_pack_ask_ready(0, false));
    assert(!o2n_pack_ask_ready(4 * mib, true));
    assert(o2n_pack_ask_gap_ns(32 * mib) == 20000000ull);
    assert(o2n_pack_ask_gap_ns(64 * mib) == 100000000ull);
    assert(o2n_pack_ask_burst(3, true, 16 * mib, 128 * mib));
    assert(!o2n_pack_ask_burst(3, true, 128 * mib, 128 * mib));
    assert(o2n_pack_ask_burst(1, false, 32 * mib, 128 * mib));
    assert(o2n_pack_ask_burst(0, true, 32 * mib, 128 * mib));
    assert(!o2n_pack_ask_burst(0, false, 32 * mib, 128 * mib));
    probe_fixup();
    own_scan_limits();
    sparse_discovery();
    own_exclusions();
    gpu_demand();
    puts("reclaim: failed-map top-up and scoped boot probe fixup passed");
    return 0;
}
