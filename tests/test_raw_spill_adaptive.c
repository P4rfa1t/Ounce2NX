/* SPDX-License-Identifier: MIT */
#include "o2n/config.h"
#include "o2n/zram.h"
#include <assert.h>
#include <stdio.h>

static void plan(O2nRawPressure p, unsigned quota, unsigned seconds)
{
    O2nRawPlan next = o2n_raw_spill_plan(p);
    assert(next.quota == quota && next.cold_sec == seconds);
    assert(next.pending_limit == (quota == 4 ? 8u : quota == 8 ? 12u : 16u));
}

static void policy(void)
{
    O2nRawPressure p = {.adaptive = true, .free_bytes = 256ull << 20,
                        .has_aligned_pair = true, .slots_under_75 = true};
    plan(p, 4, 15);
    p.elevated = true;
    plan(p, 4, 15);
    p.backlog = true;
    plan(p, 4, 15); /* no first sample */
    p.io_valid = true;
    plan(p, 8, 10);
    p.free_bytes = 160ull << 20;
    plan(p, 8, 10);
    p.free_bytes--;
    plan(p, 16, 6);
    p.free_bytes = 256ull << 20;
    p.falling = true;
    plan(p, 16, 6);
    p.backlog = false;
    plan(p, 8, 10);
    p.falling = p.elevated = false;
    p.urgent = true;
    plan(p, 16, 6);
    p.pending = true;
    plan(p, 4, 15);
    p.pending = false;
    p.read_pct = O2N_PACK_CARD_HIGH;
    plan(p, 4, 15);
    p.read_pct = 0;
    p.io_valid = false;
    p.thrash = true;
    plan(p, 4, 15);
    p.thrash = false;
    p.churn_pct = O2N_PACK_CHURN_HIGH;
    plan(p, 4, 15);
    p.churn_pct = 0;
    p.io_valid = true;
    p.queue_full = true;
    plan(p, 4, 15);
    p.queue_full = false;
    plan(p, 16, 6);
    p.free_bytes = (128ull << 20) - 1;
    p.io_valid = false;
    p.backlog = p.thrash = true;
    plan(p, 4, 15);
    p.urgent = false;
    p.io_valid = true;
    assert(!o2n_raw_spill_plan(p).emergency);
    plan(p, 8, 15);
    p.read_pct = 5;
    plan(p, 4, 15);
    p.read_pct = 0;
    p.write_pct = 25;
    plan(p, 4, 15);
    p.write_pct = 0;
    p.pending = true;
    plan(p, 4, 15);
    p.pending = false;
    p.free_bytes++;
    plan(p, 4, 15);
    p.thrash = false;
    p.write_pct = 50;
    plan(p, 4, 15);
    p.write_pct = 0;
    p.adaptive = false;
    p.free_bytes = 0;
    p.backlog = p.falling = true;
    plan(p, 4, 15);
}

static void sd_congestion(void)
{
    for (unsigned churn = 0; churn < 2; ++churn) {
        O2nRawPressure p = {.adaptive = true, .free_bytes = 37ull << 20, .io_valid = true,
                            .has_aligned_pair = true, .slots_under_75 = true, .read_pct = 9,
                            .thrash = churn, .churn_pct = churn * 80, .recent_read_wait = true,
                            .sd_qdepth = 12, .stage_residence_us = 340700};
        for (unsigned busy = 50; busy <= 74; ++busy) {
            p.write_pct = busy;
            o2n_raw_sd_pressure(&p);
            assert(!p.sd_congested_read && !p.sd_congested_write);
            plan(p, 8, 15);
            assert(o2n_raw_spill_plan(p).emergency);
        }
        p.write_pct = 75;
        o2n_raw_sd_pressure(&p);
        assert(p.sd_congested_write && !p.sd_congested_read);
        plan(p, 4, 15);
        p.write_pct = 50;
        p.free_bytes = 48ull << 20;
        plan(p, 4, 15);
        p.free_bytes--;
        p.read_pct = 10;
        plan(p, 4, 15);
        p.read_pct = 0;
        p.slots_under_75 = false;
        plan(p, 4, 15);
        p.slots_under_75 = true;
        p.queue_full = true;
        plan(p, 4, 15);
        p.queue_full = false;
        p.has_aligned_pair = false;
        plan(p, 4, 15);
        p.has_aligned_pair = true;
        p.write_pct = 0;
        p.io_valid = false;
        plan(p, 4, 15);
        p.io_valid = true;
        p.stage_residence_us = 500000;
        plan(p, 4, 15);
        p.sd_qdepth = 0;
        p.pending = true;
        plan(p, 4, 15);
        p.pending = false;
        p.read_stalled = true;
        plan(p, 4, 15);
        p.read_stalled = false;
        p.read_pct = 15;
        o2n_raw_sd_pressure(&p);
        assert(p.sd_congested_read && !p.sd_congested_write);
        plan(p, 4, 15);
    }
}

static void emergency(void)
{
    O2nRawPressure p = {.adaptive = true, .thrash = true, .churn_pct = 55,
                        .io_valid = true, .has_aligned_pair = true, .slots_under_75 = true,
                        .free_bytes = 96ull << 20};
    plan((O2nRawPressure){0}, 4, 15);
    plan(p, 4, 15);
    p.urgent = true;
    plan(p, 8, 15);
    assert(o2n_raw_spill_plan(p).emergency);
    p.urgent = false;
    p.free_bytes--;
    plan(p, 8, 15);
    p.free_bytes = 48ull << 20;
    plan(p, 8, 15);
    p.free_bytes--;
    plan(p, 16, 15);
    assert(o2n_raw_spill_plan(p).emergency);
    p.thrash = false;
    plan(p, 16, 15);
    p.read_pct = 10;
    plan(p, 8, 15);
    p.read_pct = 15;
    plan(p, 4, 15);
    p.read_pct = 0;
    p.write_pct = 40;
    plan(p, 8, 15);
    p.write_pct = 50;
    plan(p, 8, 15);
    p.write_pct = 0;
    p.backlog = true;
    p.read_stalled = true;
    plan(p, 4, 15);
    p.read_stalled = false;
    p.io_valid = false;
    plan(p, 4, 15);
    p.io_valid = true;
    p.pending = true;
    plan(p, 4, 15);
    p.pending = false;
    p.queue_full = true;
    plan(p, 4, 15);
    p.queue_full = false;
    p.slots_under_75 = false;
    plan(p, 4, 15);
    p.slots_under_75 = true;
    p.has_aligned_pair = false;
    plan(p, 4, 15);
    p.churn_pct = 0;
    plan(p, 4, 15);
}

static void budget(void)
{
    O2nRawSpill raw = {0};
    o2n_raw_spill_limit(&raw, 16);
    for (unsigned i = 0; i < 9; ++i) {
        assert(o2n_raw_spill_budget(&raw, 1000));
        o2n_raw_spill_spend(&raw);
    }
    o2n_raw_spill_limit(&raw, 4);
    assert(!o2n_raw_spill_budget(&raw, 1100));
    o2n_raw_spill_limit(&raw, 16);
    assert(raw.pass_left == 7 && raw.window_left == 7);
    raw.pass_used = 0;
    o2n_raw_spill_limit(&raw, 8);
    assert(!o2n_raw_spill_budget(&raw, 1249));
    assert(o2n_raw_spill_budget(&raw, 1250));
    assert(raw.pass_left == 8 && raw.window_left == 8);
    static O2nZramCard card;
    card.slot_bytes = O2N_CARDLOG_SLOT;
    card.log.nslots = 1024;
    card.raw_pending = 8;
    assert(!o2n_card_raw_stage_limit(&card, 8));
    assert(o2n_card_raw_stage_limit(&card, 16));
    card.demand_count = 1;
    assert(!o2n_card_raw_stage_limit(&card, 16));
    card.demand_count = 0;
    card.log.taken = 768;
    assert(!o2n_card_raw_stage_limit(&card, 16));
}

static void telemetry(void)
{
    O2nMemCounters a = {.ms = 1000, .incomp_chunks = 1, .raw_written = 3,
                        .free_bytes = 200ull << 20, .read_ms = 5, .refaults = 6};
    O2nMemCounters b = {.ms = 1250, .incomp_chunks = 9, .raw_written = 7,
                        .reclaimed_bytes = 65536, .restored_bytes = 196608,
                        .free_bytes = 190ull << 20, .read_ms = 7, .write_ms = 10, .refaults = 8};
    a.raw_admitted = 2;
    b.raw_admitted = 34;
    a.raw = (O2nRawWindows){{1, 4, 7, 3}, 5};
    b.raw = (O2nRawWindows){{6, 8, 10, 5}, 7};
    for (unsigned i = 0; i < O2N_RAW_REJECTIONS; ++i) {
        a.rejected[i] = 10;
        b.rejected[i] = 11 + i;
    }
    O2nMemDelta d = o2n_mem_telemetry_delta(&a, &b);
    assert(d.raw.tier_windows[0] == 5 && d.raw.tier_windows[1] == 4 && d.raw.tier_windows[2] == 3);
    assert(d.raw.emergency_promotions == 2 && d.raw.tier_windows[3] == 2);
    assert(d.raw_admitted_kib_s == 8192);
    assert(d.incomp_chunks == 8 && d.incomp_kib_s == 2048);
    assert(d.raw_written == 4 && d.raw_kib_s == 1024);
    assert(d.reclaimed_kib == 64 && d.restored_kib == 192 && d.net_kib == -128);
    assert(d.free_mib == 190 && d.free_delta_mib == -10);
    assert(d.sd_read_ms == 2 && d.sd_write_ms == 10 && d.refaults == 2);
    for (unsigned i = 0; i < O2N_RAW_REJECTIONS; ++i) {
        assert(d.rejected[i] == i + 1);
    }
    b.ms = a.ms;
    d = o2n_mem_telemetry_delta(&a, &b);
    assert(!d.raw_kib_s && !d.incomp_kib_s && d.raw_written == 4);
    b.ms++;
    b.raw_written = UINT64_MAX;
    assert(o2n_mem_telemetry_delta(&a, &b).raw_kib_s == UINT64_MAX);
    d = o2n_mem_telemetry_delta(&b, &a);
    assert(!d.raw_written && !d.net_kib && !d.refaults && !d.rejected[O2N_RAW_CHANGED]);
}

static uint64_t available;

static uint32_t restore_chunk(uint64_t addr, bool ipc_small)
{
    assert(addr == O2N_GB_CHUNK);
    return o2n_zram_materialize_fits(available, ipc_small) ? 0 : 0x10801;
}

static uint32_t sync_restore(uint64_t addr, bool ipc)
{
    (void)addr;
    if (!o2n_zram_materialize_fits(available, ipc)) {
        return O2N_COMMIT_RC_LIMIT;
    }
    available -= O2N_GB_CHUNK;
    return 0;
}

static void sync_buffer(uint64_t offset, unsigned chunks)
{
    const uint64_t base = 8ull << 20, addr = base + offset, size = 0x374000;
    const uint64_t bytes = chunks * O2N_GB_CHUNK;
    static O2nZram z;
    static O2nZramPage pages[64];
    O2nGiveback gb = {0};
    uint64_t bits = 0;
    assert(o2n_gb_init(&gb, base, 64 * O2N_GB_CHUNK, &bits));
    z.base = base;
    z.count = 64;
    z.pages = pages;
    z.chunks = chunks;
    for (unsigned i = 0; i < chunks; ++i) {
        pages[i].bytes = 64;
    }
    assert(o2n_gb_sync_span(0x21, false, addr, size));
    assert(o2n_gb_sync_span(0x22, false, base, 4ull << 20));
    assert(!o2n_gb_sync_span(0x21, false, addr, 4ull << 20));
    assert(!o2n_gb_sync_span(0x21, false, UINT64_MAX - 1, 2));
    assert(!o2n_gb_sync_span(0x21, true, addr, size));
    assert(!o2n_gb_sync_span(0x23, false, addr, size));
    assert(!o2n_gb_sync_span(0, false, addr, size));
    available = O2N_GB_IPC_RESERVE + bytes;
    assert(!o2n_gb_phys_fits(available, bytes) && !o2n_gb_ipc_fits(available, bytes));
    assert(o2n_gb_sync_fits(available, bytes) && !o2n_gb_sync_fits(available - 1, bytes));
    assert(o2n_zram_back(&z, &gb, addr, size, sync_restore) == O2N_COMMIT_RC_LIMIT);
    bits = (1ull << chunks) - 1;
    gb.out = bytes;
    assert(!o2n_zram_back_ex(&z, &gb, addr, size, sync_restore, true));
    assert(available == O2N_GB_IPC_RESERVE && !bits && !gb.out && gb.taken == bytes);
    assert(o2n_zram_back_ex(&z, &gb, addr, size, sync_restore, true) == O2N_COMMIT_RC_LIMIT);
}

static void recovery(void)
{
    static O2nZram z;
    static O2nZramCard card;
    O2nZramPage page = {.bytes = 64};
    O2nGiveback gb = {0};
    uint64_t bits;
    const uint64_t base = O2N_GB_CHUNK, mib = 1ull << 20;
    assert(o2n_gb_init(&gb, base, base, &bits));
    z.base = base;
    z.pages = &page;
    z.chunks = z.count = 1;
    available = 15 * mib;
    assert(o2n_zram_back(&z, &gb, base, 0x40000, restore_chunk) == 0x10801);
    assert(o2n_zram_back_ex(&z, &gb, base, 2 * mib + 1, restore_chunk, true) == 0x10801);
    assert(!o2n_zram_back_ex(&z, &gb, base, 0x40000, restore_chunk, true));
    available = 4 * mib - 1;
    assert(o2n_zram_back_ex(&z, &gb, base, 0x40000, restore_chunk, true) == 0x10801);
    assert(o2n_zram_materialize_fits(4 * mib + base, true));
    assert(!o2n_zram_materialize_fits(4 * mib + base - 1, true));
    card.capacity = card.log.nslots = 16;
    z.card = &card;
    const uint64_t slab = O2N_ZRAM_SLAB;
    assert(o2n_zram_slab_allow(&z, 12 * mib, slab, true));
    assert(o2n_zram_slab_allow(&z, 15 * mib, slab, true));
    assert(o2n_zram_slab_allow(&z, 2 * mib + slab, slab, true));
    z.freed_chunks = 10;
    assert(!o2n_zram_slab_allow(&z, 2 * mib + slab - 1, slab, true));
    z.slabs = slab;
    assert(!o2n_zram_slab_allow(&z, 15 * mib, slab, true));
    assert(o2n_zram_slab_allow(&z, 16 * mib + slab, slab, true));
    z.slabs = 0;
    card.disabled = true;
    assert(!o2n_zram_slab_allow(&z, 15 * mib, slab, true));
    card.disabled = false;
    card.log.taken = card.capacity;
    assert(!o2n_zram_slab_allow(&z, 15 * mib, slab, true));
}

static void settings(const char *path, const char *keys)
{
    FILE *f = fopen(path, "wb");
    assert(f && fprintf(f, "title_id = 1\n%s\n", keys) > 0 && !fclose(f));
}

static void rates(const char *path, O2nGameInfo *game)
{
    O2nConfig cfg;
    char ext[1024];
    assert(o2n_config_ext_path(path, ext, sizeof(ext)));
    bool adaptive;
    settings(ext, "");
    settings(path, "");
    assert(o2n_game_info_load(game, path) && o2n_config_load(&cfg, path));
    assert(!cfg.raw_spill_rate_set && !game->raw_spill_rate_set);
    assert(!o2n_config_raw_rate(&cfg, game, &adaptive) && adaptive);
    settings(ext, "raw_spill_adaptive = off");
    assert(o2n_config_load(&cfg, path) && !cfg.raw_spill_rate_set);
    assert(!o2n_config_raw_rate(&cfg, game, &adaptive) && !adaptive);
    settings(path, "raw_spill_rate = auto");
    assert(o2n_game_info_load(game, path));
    assert(!o2n_config_raw_rate(&cfg, game, &adaptive) && adaptive);
    settings(ext, "raw_spill_rate = 8\nraw_spill_adaptive = off");
    settings(path, "raw_spill_adaptive = off");
    assert(o2n_config_load(&cfg, path) && cfg.ext_raw_rate_conflict && !cfg.raw_rate_conflict);
    assert(o2n_config_raw_rate(&cfg, game, &adaptive) == 8 && !adaptive);
    const char *valid[] = {"auto", "1", "2", "4", "8"};
    for (unsigned i = 0; i < 5; i++) {
        char keys[128];
        unsigned rate = i ? 1u << (i - 1) : 0;
        snprintf(keys, sizeof(keys), "raw_spill_adaptive = off\nraw_spill_rate = %s", valid[i]);
        settings(path, keys);
        assert(o2n_game_info_load(game, path) && !game->raw_rate_bad_line);
        assert(game->raw_spill_adaptive_set && game->raw_spill_rate_set && game->raw_spill_rate == rate);
        assert(o2n_config_load(&cfg, path) && cfg.raw_rate_conflict && cfg.raw_spill_rate_set);
        assert(o2n_config_raw_rate(&cfg, game, &adaptive) == rate && adaptive == !rate);
        assert(o2n_config_save(&cfg, path) && o2n_config_load(&cfg, path));
        assert(!cfg.raw_rate_conflict && cfg.raw_spill_rate_set && cfg.raw_spill_rate == rate);
        O2nConfig defaults;
        o2n_config_defaults(&defaults);
        assert(o2n_config_save_changed(&cfg, &defaults, path) && o2n_config_load(&cfg, path));
        assert(!cfg.raw_rate_conflict && cfg.raw_spill_rate_set && cfg.raw_spill_rate == rate);
        if (rate) {
            O2nRawPressure p = {.manual_rate = rate, .thrash = true, .churn_pct = 100};
            O2nRawPlan plan = o2n_raw_spill_plan(p);
            assert(plan.manual && !plan.emergency && plan.cold_sec == 15);
            assert(plan.quota == 4 * rate && plan.pending_limit == plan.quota);
            assert(o2n_raw_tier_index(plan.quota) == i - 1);
        }
    }
    settings(ext, "raw_spill_rate = 3");
    const char *bad[] = {"3", "16", "0", "01", "-1", "4x", ""};
    for (unsigned i = 0; i < sizeof(bad) / sizeof(*bad); i++) {
        char keys[128];
        snprintf(keys, sizeof(keys), "raw_spill_adaptive = off\nraw_spill_rate = %s", bad[i]);
        settings(path, keys);
        assert(o2n_game_info_load(game, path) && game->raw_rate_bad_line == 3 && !game->raw_spill_rate_set);
        assert(o2n_config_load(&cfg, path) && cfg.raw_rate_invalid && cfg.ext_raw_rate_invalid);
        assert(!cfg.raw_spill_rate_set && !o2n_config_raw_rate(&cfg, game, &adaptive) && !adaptive);
    }
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    policy();
    sd_congestion();
    emergency();
    budget();
    telemetry();
    recovery();
    sync_buffer(0x3000, 56);
    sync_buffer(0xf000, 57);
    static O2nGameInfo game;
    O2nConfig cfg;
    o2n_config_defaults(&cfg);
    assert(cfg.raw_spill_adaptive);
    for (unsigned i = 0; i < 2; ++i) {
        FILE *f = fopen(argv[1], "wb");
        assert(f && fprintf(f, "title_id = 1\nraw_spill_adaptive = %s\n", i ? "on" : "off") > 0);
        assert(!fclose(f));
        assert(o2n_game_info_load(&game, argv[1]) && game.raw_spill_adaptive == i);
        assert(o2n_config_load(&cfg, argv[1]) && cfg.raw_spill_adaptive == i);
        assert(o2n_config_save(&cfg, argv[1]));
        cfg.raw_spill_adaptive = !i;
        assert(o2n_config_load(&cfg, argv[1]) && cfg.raw_spill_adaptive == i);
    }
    rates(argv[1], &game);
    return 0;
}
