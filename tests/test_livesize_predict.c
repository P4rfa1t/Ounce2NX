/* Run with scripts/test-host-c11.py livesize_predict. */
#include "o2n/config.h"
#include "o2n/livesize.h"

#include <assert.h>
#include <stdio.h>

#define BUDGET 10000000u

static bool frame(O2nLiveSize *l, uint64_t ns)
{
    return o2n_live_note(l, ns, BUDGET, l->last_of + 1, l->last_of + 2);
}

static void calibration(void)
{
    O2nLiveSize l;
    o2n_live_init(&l, 1000, 500, 500, 250, 50, 25);
    assert(l.model);
    /* Fixed 6 ms + 5 ms at full width. Pixel-only first drops to 900. */
    assert(!frame(&l, 11000000) && !frame(&l, 11000000));
    assert(o2n_live_note(&l, 11000000, BUDGET, 3, 6) && l.at == 2);
    assert(!frame(&l, 21000000) && !frame(&l, 21000000) && !l.clean);
    assert(!frame(&l, 10050000) && !l.confidence);
    assert(!o2n_live_note(&l, 12000000, BUDGET, 6, 7));
    assert(!frame(&l, 10050000) && l.confidence == 2);
    assert(l.fixed_ns == 6000000 && l.pixel_full_ns == 5000000);
    O2nLiveSize legacy = l;
    legacy.model = false;
    /* 800 costs 9.2 ms. 750 costs 8.8125 ms, within the 9.1 ms aim. */
    assert(frame(&l, 10050000) && l.at == 5);
    assert(frame(&legacy, 10050000) && legacy.at == 3);
    assert(!frame(&l, 8812500) && !frame(&l, 8812500));
    assert(l.confidence == 2 && l.fixed_ns == 6000000 && l.pixel_full_ns == 5000000);
    /* A new scene contradicts the model twice. Use pixel-only targeting. */
    legacy = l;
    legacy.model = false;
    assert(!frame(&l, 11100000) && l.confidence == 1);
    assert(!frame(&l, 11100000) && !l.confidence && !l.fixed_ns);
    assert(frame(&l, 11100000));
    assert(!frame(&legacy, 11100000) && !frame(&legacy, 11100000));
    assert(frame(&legacy, 11100000) && legacy.at == l.at);
    assert(!frame(&l, 9500000) && !frame(&l, 9500000));
    assert(l.confidence == 2 && l.fixed_ns < 6000000);
}

static void overload(void)
{
    O2nLiveSize l;
    o2n_live_init(&l, 1280, 720, 640, 360, 32, 18);
    assert(!frame(&l, 11200000));
    assert(!frame(&l, 3 * BUDGET) && l.clean == 1);
    assert(!frame(&l, 11200000));
    assert(frame(&l, 11200000) && l.fast_downs == 1);
    uint32_t at = l.at;
    /* Flat slope. Even sustained severe overload cannot buy time here. */
    for (int i = 0; i < 10; i++) {
        assert(!frame(&l, 11200000));
    }
    assert(l.at == at && l.fixed_stops == 5 && l.fast_downs == 1);
    assert(l.fixed_ns == 9520000 && !l.pixel_full_ns);
    assert(!frame(&l, 4000000) && !frame(&l, 4000000) && !l.confidence);
    for (int i = 3; i <= 8; i++) {
        assert(frame(&l, 4000000) == (i == 8));
    }
    assert(!frame(&l, 12000000) && frame(&l, 12000000));
    assert(l.retry_up && l.fast_downs == 2);
    for (int i = 1; i <= 16; i++) {
        assert(frame(&l, 4000000) == (i == 16));
    }
    assert(!l.retry_up);
    o2n_live_init(&l, 1280, 720, 640, 360, 32, 18);
    assert(!frame(&l, 11199999) && !frame(&l, 11200000));
    assert(frame(&l, 11199999) && !l.fast_downs);
    o2n_live_init(&l, 1280, 720, 640, 360, 32, 18);
    l.model = false;
    assert(!frame(&l, 15000000) && !frame(&l, 15000000));
    assert(frame(&l, 15000000) && !l.fast_downs && !l.clean && !l.confidence);
}

static void fg_budget(void)
{
    O2nLiveFg f = {0};
    uint64_t budget = 32000;
    o2n_live_fg_gpu(&f, 3000);
    o2n_live_fg_gpu(&f, 7000);
    assert(f.gpu_us == 4000);
    assert(!o2n_live_fg_reserve(&f, budget, false, true, false, 0));
    assert(!o2n_live_fg_reserve(&f, budget, true, false, false, 0));
    assert(!o2n_live_fg_reserve(&f, budget, true, true, true, 0));
    uint64_t base = o2n_live_fg_reserve(&f, budget, true, true, false, 0);
    f.bypassed = true;
    o2n_live_fg_gpu(&f, f.gpu_us);
    uint64_t bypass_reserve = o2n_live_fg_reserve(&f, budget, true, true, false, 0);
    assert(!bypass_reserve && o2n_live_reserve(budget, 1200, bypass_reserve) == 1200);
    assert(o2n_live_fg_reserve(&f, budget, true, true, false, 4200) == 4200);
    assert(o2n_live_fg_reserve(&f, budget, true, true, false, 10000) == budget / 4);
    assert(!o2n_live_fg_reserve(&f, budget, true, true, true, 4200));
    f.bypassed = false;
    assert(o2n_live_fg_reserve(&f, budget, true, true, false, 0) == base);
    assert(base == 4000);
    assert(o2n_live_reserve(budget, 2000, base) == base);
    assert(o2n_live_reserve(budget, 4000, 2500) == 4000);
    assert(o2n_live_reserve(budget, 4000, 0) == 4000);
    O2nLiveFg sent = f;
    o2n_live_fg_present(&sent, true, false);
    uint64_t partial = o2n_live_fg_reserve(&sent, budget, true, true, false, 0);
    assert(partial > base);
    uint64_t last = partial;
    for (int i = 0; i < 24; i++) {
        o2n_live_fg_present(&f, true, true);
        uint64_t fg = o2n_live_fg_reserve(&f, budget, true, true, false, 0);
        assert(fg > last && fg <= base + budget / 16);
        last = fg;
    }
    for (int i = 0; i < 64; i++) {
        o2n_live_fg_present(&f, false, false);
        uint64_t fg = o2n_live_fg_reserve(&f, budget, true, true, false, 0);
        assert(fg <= last && fg >= base);
        last = fg;
    }
    assert(last == base);
    o2n_live_fg_gpu(&f, UINT32_MAX);
    assert(o2n_live_fg_reserve(&f, budget, true, true, false, 0) == budget / 4);
    assert(o2n_live_reserve(33333, UINT64_MAX, UINT64_MAX) == 33333 / 4);
    assert(o2n_live_normalize(12000 + o2n_live_reserve(16666, 1500, 4000), 60, 100) == 16000000);
}

static void fg_recovery(void)
{
    O2nLiveSize l;
    o2n_live_init(&l, 1280, 720, 960, 540, 32, 18);
    O2nLiveFg f = {.bypassed = true};
    const uint64_t budget = 33333u, gpu = 29900u, cost = 4200u;
    for (uint64_t i = 1; i <= O2N_LIVE_OVER_N; i++) {
        uint64_t reserve = o2n_live_fg_reserve(&f, budget, true, true, false, cost);
        uint64_t load = o2n_live_normalize(gpu + reserve, 30, 100);
        assert(o2n_live_note(&l, load, o2n_live_normalize(budget, 30, 100), i, i + 1u) ==
               (i == O2N_LIVE_OVER_N));
    }
    assert(l.at > 0 && l.at < l.steps);
    l.at = l.steps;
    assert(o2n_live_size(&l) == (960u | (uint64_t)540u << 32));
    assert(!o2n_live_fg_reserve(&f, budget, true, true, false, 0));
}

static void extremes(void)
{
    O2nLiveSize l;
    o2n_live_init(&l, UINT32_MAX, UINT32_MAX, 1, 1, 1, 1);
    uint64_t budget = UINT64_MAX / 2;
    assert(!o2n_live_note(&l, UINT64_MAX, budget, 1, 2));
    assert(o2n_live_note(&l, UINT64_MAX, budget, 2, 3));
    assert(l.at > UINT32_MAX / 4 && l.at < UINT32_MAX / 2);
    assert(!o2n_live_note(&l, budget, budget, 3, 4));
    assert(!o2n_live_note(&l, budget, budget, 4, 5));
    assert(l.confidence && l.fixed_ns < budget && l.pixel_full_ns > budget);
    assert(o2n_live_normalize(UINT64_MAX, UINT32_MAX, 1) == UINT64_MAX);
}

static void config(void)
{
    static O2nGameInfo game;
    O2nConfig cfg;
    o2n_config_defaults(&cfg);
    assert(cfg.live_model && cfg.live_fg_budget);
    const char *lines[] = {"", "live_model = off\nlive_fg_budget = on\n",
                           "live_model = on\nlive_fg_budget = off\n", "live_fg_budget = bad\n"};
    for (unsigned i = 0; i < 4; i++) {
        FILE *file = fopen("trial.ini", "wb");
        assert(file && fprintf(file, "title_id = 1\n%s", lines[i]) > 0 && !fclose(file));
        assert(o2n_game_info_load(&game, "trial.ini"));
        assert(game.live_model == (i != 1) && game.live_fg_budget == (i != 2));
        assert(game.resilience_bad_line == (i == 3 ? 2u : 0u));
        assert(o2n_config_load(&cfg, "trial.ini"));
        assert(cfg.live_model == game.live_model && cfg.live_fg_budget == game.live_fg_budget);
        assert(o2n_config_save(&cfg, "settings.ini"));
        assert(o2n_config_load(&cfg, "settings.ini"));
        assert(cfg.live_model == game.live_model && cfg.live_fg_budget == game.live_fg_budget);
    }
}

int main(void)
{
    calibration();
    overload();
    fg_budget();
    fg_recovery();
    extremes();
    config();
    return 0;
}
