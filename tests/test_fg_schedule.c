#include <assert.h>
#include "o2n/fgdisplay.h"
#include "o2n/fgfill.h"
#include "o2n/fgpace.h"
#include "o2n/fgsched.h"

static void check_fixed45(void)
{
    for (uint32_t k = 2; k <= O2N_FGS_K_MAX; k++) {
        uint32_t phase = O2N_FGS_45_START, picture_phase = phase;
        uint32_t pictures = 0, refreshes = 0;
        int32_t last_delayed = -1, last_immediate = -1;
        for (uint32_t i = 0; i < 1200u; i++) {
            uint8_t holds[O2N_FGS_K_MAX];
            uint32_t mask = o2n_fgs_plan45(&phase, k, holds);
            assert(mask && !(mask >> k));
            assert(phase == (O2N_FGS_45_START + (i + 1u) * k) % 4u);
            if (k == 2u) {
                assert(mask == (i % 2u ? 2u : 3u)); /* real every input, one generated per pair of inputs */
            }
            if (k == 4u) {
                assert(mask & (1u << (k - 1u)));
            }
            uint32_t ahead = o2n_fgs_ahead(mask, k), count = 0;
            for (uint32_t j = 0; j < k; j++) {
                if (mask & (1u << j)) {
                    assert(holds[j] == (picture_phase == 2u ? 2u : 1u));
                    picture_phase = (picture_phase + 1u) % 3u;
                    assert(refreshes == i * k + j);
                    refreshes += holds[j];
                    pictures++;
                    count += (ahead >> j) & 1u;
                    /* The fixed plan's immediate and delayed interpolation
                       points differ by one refresh and both stay monotonic
                       across game-frame boundaries. */
                    int32_t delayed = (int32_t)(i * k + j);
                    int32_t immediate = delayed + 1;
                    assert(delayed > last_delayed && immediate > last_immediate);
                    last_delayed = delayed;
                    last_immediate = immediate;
                } else {
                    assert(!holds[j]);
                }
            }
            assert(count <= O2N_FGS_IMAGES);
            if ((i + 1u) % 4u == 0u) {
                assert(refreshes == (i + 1u) * k);
                assert(pictures * 4u == refreshes * 3u);
            }
        }
    }
    /* Mixed intervals and a restart after a frame shown alone. */
    uint32_t phase = O2N_FGS_45_START, pictures = 0, refreshes = 0;
    for (uint32_t i = 0; i < 1200u; i++) {
        uint8_t holds[O2N_FGS_K_MAX];
        uint32_t k = 2u + i % 3u;
        uint32_t mask = o2n_fgs_plan45(&phase, k, holds);
        for (uint32_t j = 0; j < k; j++) {
            pictures += (mask >> j) & 1u;
            refreshes += holds[j];
        }
    }
    assert(refreshes == 3600u && pictures == 2700u);
    phase = O2N_FGS_45_START;
    uint8_t holds[O2N_FGS_K_MAX];
    assert(o2n_fgs_plan45(&phase, 4u, holds) == 11u);
    assert(holds[0] == 1u && holds[1] == 2u && holds[3] == 1u);
}

static void check_pace45(void)
{
    for (uint32_t k = 2; k <= 4u; k++) {
        O2nFgPace p = {0};
        uint64_t now = 1000000000ull;
        o2n_fgp_start(&p, now);
        uint32_t phase = 0, pictures = 0, refreshes = 0;
        for (uint32_t i = 0; i < 2400u; i++) {
            now += k * O2N_FGD_PERIOD_NS + (i % 7u) * 1000000u;
            int32_t place[O2N_FGP_SLOTS];
            uint8_t holds[O2N_FGP_SLOTS];
            uint32_t mask = o2n_fgp_plan45(&p, now, k, place, holds);
            assert(!(mask >> O2N_FGP_SLOTS));
            int32_t last = -1;
            for (uint32_t j = 0; j < O2N_FGP_SLOTS; j++) {
                if (mask & (1u << j)) {
                    assert(place[j] > last && place[j] < O2N_FGP_ONE);
                    assert(holds[j] == (phase == 2u ? 2u : 1u));
                    phase = (phase + 1u) % 3u;
                    last = place[j];
                    pictures++;
                    refreshes += holds[j];
                    if (!phase) {
                        assert(pictures * 4u == refreshes * 3u);
                    }
                } else {
                    assert(!holds[j]);
                }
            }
            o2n_fgp_margin(&p, 11000000, last < 0 ? 0 : last);
            assert(p.phase45 == phase);
        }
        assert(p.st.given_min >= k * O2N_FGD_PERIOD_NS);
        assert(p.st.given_max <= 6u * O2N_FGD_PERIOD_NS);
        o2n_fgp_start(&p, now);
        assert(!p.phase45 && !p.place);
    }
}

static void check_base_pace45(void)
{
    for (uint32_t k = 2; k <= 4u; k++) {
        O2nFgPace p = {0};
        uint64_t now = 1000000000ull;
        o2n_fgp_start(&p, now);
        p.k = k;
        p.frame = k * O2N_FGD_PERIOD_NS;
        uint32_t pictures = 0, refreshes = 0;
        for (uint32_t i = 0; i < 1200u; i++) {
            int32_t positions[O2N_FGP_SLOTS];
            uint8_t holds[O2N_FGP_SLOTS];
            now += k * O2N_FGD_PERIOD_NS;
            o2n_fgp_margin(&p, 100000000, 0);
            uint32_t mask = o2n_fgp_plan45(&p, now, k, positions, holds);
            for (uint32_t j = 0; j < O2N_FGP_SLOTS; j++) {
                pictures += (mask >> j) & 1u;
                refreshes += holds[j];
            }
        }
        assert(p.st.base == 1200u);
        assert(refreshes == 1200u * k && pictures * 4u == refreshes * 3u);
    }
}

static void check_fill45(void)
{
    O2nFgFill f = {0};
    uint64_t now = 1000000000ull;
    for (uint32_t i = 0; i < 100u; i++) {
        now += O2N_FGF_SLOW_45_NS;
        assert(o2n_fgf_next_target(&f, now, 20000000, 45u) == 1u);
    }
    for (uint32_t i = 0; i < 100u; i++) {
        now += 30000000u;
        o2n_fgf_next_target(&f, now, 24000000, 45u);
    }
    assert(f.base == 2u);
    for (uint32_t i = 0; i < O2N_FGF_TRY_1 + O2N_FGF_WINDOW; i++) {
        now += O2N_FGF_SLOW_45_NS;
        o2n_fgf_margin(&f, 12000000);
        o2n_fgf_next_target(&f, now, 20000000, 45u);
    }
    assert(f.base == 1u);
}

static void check_admission(void)
{
    O2nFgAdmission a = {0};
    o2n_fgs_cost(&a, 4000, 6000);
    assert(o2n_fgs_cost_us(&a, O2N_FGS_60) == 10000);
    assert(o2n_fgs_cost_us(&a, O2N_FGS_45) == 7000);
    assert(!o2n_fgs_cost_us(&a, O2N_FGS_BYPASS));

    o2n_fgs_sample(&a, O2N_FGS_60, true, 0, 20833);
    assert(a.tier == O2N_FGS_DEFAULT); /* 60 fits, including the guard */
    o2n_fgs_sample(&a, O2N_FGS_60, true, 0, 20834);
    assert(a.tier == O2N_FGS_45);
    uint32_t half = a.generation;
    o2n_fgs_sample(&a, O2N_FGS_60, true, half, 23833);
    assert(a.tier == O2N_FGS_45);
    o2n_fgs_sample(&a, O2N_FGS_60, true, half, 23834);
    assert(a.tier == O2N_FGS_BYPASS);
    uint32_t bypass = a.generation;
    for (uint32_t i = 0; i < O2N_FGS_HEALTHY_FRAMES; i++) {
        o2n_fgs_sample(&a, O2N_FGS_60, true, half, 18000);
    }
    assert(!a.healthy); /* samples submitted before bypass do not qualify */
    for (uint32_t i = 0; i < 10; i++) {
        o2n_fgs_sample(&a, O2N_FGS_60, true, bypass, 23000);
    }
    assert(a.healthy == 10);
    o2n_fgs_sample(&a, O2N_FGS_60, true, bypass, 0);
    assert(!a.healthy);
    for (uint32_t i = 1; i < O2N_FGS_HEALTHY_FRAMES; i++) {
        o2n_fgs_sample(&a, O2N_FGS_60, true, bypass, 23000);
        assert(a.tier == O2N_FGS_BYPASS);
    }
    o2n_fgs_sample(&a, O2N_FGS_60, true, bypass, 23000);
    assert(a.tier == O2N_FGS_45 && a.push_us == 4000 && a.generate_us == 6000);
    half = a.generation;
    for (uint32_t i = 1; i <= O2N_FGS_HEALTHY_FRAMES; i++) {
        o2n_fgs_sample(&a, O2N_FGS_60, true, half, 20000);
        assert(a.tier == (i < O2N_FGS_HEALTHY_FRAMES ? O2N_FGS_45 : O2N_FGS_60));
    }
    o2n_fgs_sample(&a, O2N_FGS_60, true, a.generation, 44600);
    assert(a.tier == O2N_FGS_BYPASS);

    O2nFgAdmission fixed = {0};
    o2n_fgs_sample(&fixed, O2N_FGS_45, false, 0, O2N_FGS_BUDGET_US);
    assert(fixed.tier == O2N_FGS_DEFAULT);
    o2n_fgs_sample(&fixed, O2N_FGS_45, false, 0, O2N_FGS_BUDGET_US + 1);
    assert(fixed.tier == O2N_FGS_BYPASS);
    bypass = fixed.generation;
    for (uint32_t i = 0; i < O2N_FGS_HEALTHY_FRAMES; i++) {
        o2n_fgs_sample(&fixed, O2N_FGS_45, false, bypass, 17000);
    }
    assert(fixed.tier == O2N_FGS_45);
}

static void check_first_misses(void)
{
    O2nFgAdmission a = {0};
    uint32_t first = o2n_fgs_pair(&a);
    o2n_fgs_first_miss(&a, first);
    o2n_fgs_first_miss(&a, first);
    assert(a.tier == O2N_FGS_DEFAULT);
    for (unsigned i = 0; i < 2; i++) {
        (void)o2n_fgs_pair(&a);
    }
    o2n_fgs_first_miss(&a, o2n_fgs_pair(&a)); /* first and fourth */
    assert(a.tier == O2N_FGS_BYPASS);

    a = (O2nFgAdmission){0};
    first = o2n_fgs_pair(&a);
    o2n_fgs_first_miss(&a, first);
    for (unsigned i = 0; i < 3; i++) {
        (void)o2n_fgs_pair(&a);
    }
    o2n_fgs_first_miss(&a, o2n_fgs_pair(&a)); /* first and fifth */
    o2n_fgs_first_miss(&a, first);          /* stale completion */
    assert(a.tier == O2N_FGS_DEFAULT);
    o2n_fgs_first_miss(&a, 0);              /* a picture outside a pair */
    assert(a.tier == O2N_FGS_DEFAULT);
    o2n_fgs_first_miss(&a, a.pair - 1);
    assert(a.tier == O2N_FGS_BYPASS);
}

int main(void)
{
    check_admission();
    check_first_misses();
    assert(o2n_fg_memory_delta_kib(4096, 1024) == -3);
    assert(o2n_fg_memory_delta_kib(1024, 4096) == 3);
    assert(o2n_fg_memory_delta_kib(4096, 4095) == 0);
    check_fixed45();
    check_pace45();
    check_base_pace45();
    check_fill45();
    assert(o2n_fgs_step(30) == 2 && o2n_fgs_step(60) == 1);
    assert(!o2n_fgs_k(2, 2) && o2n_fgs_k(3, 2) == 3);
    assert(o2n_fgs_step(45) == 1 && o2n_fgs_k(2, o2n_fgs_step(45)) == 2);
    assert(o2n_fgs_slots(0, 4, 1) == 15u && o2n_fgs_slots(0, 4, 2) == 10u);
    assert(o2n_fgs_slots(0, 3, 2) == 2u && o2n_fgs_slots(1, 3, 2) == 5u);
    uint32_t phase = 0;
    for (unsigned i = 0; i < 120; i++) {
        uint32_t mask = o2n_fgs_slots_auto(phase, 3);
        assert(mask == (i % 2 ? 5u : 2u));
        assert(o2n_fgs_next(mask, 0, 3) == (i % 2 ? 0u : 1u));
        assert(o2n_fgs_ahead(mask, 3) == (mask & 2u));
        phase = o2n_fgs_after_auto(phase, 3);
    }
    O2nFgFill fill = {0};
    O2nFgPace pace = {0};
    uint64_t now = 1000000000ull;
    o2n_fgp_start(&pace, now);
    for (unsigned i = 0; i < 360; i++) {
        uint64_t elapsed = i < 180 ? 33333333 : 16666667;
        now += elapsed;
        int32_t pos[O2N_FGP_SLOTS] = {0};
        uint32_t k = o2n_fgf_next(&fill, now, elapsed);
        assert(k && k <= O2N_FGF_MOST);
        uint32_t mask = o2n_fgp_plan(&pace, now, k, 1, pos);
        assert(!(mask >> O2N_FGP_SLOTS));
        int32_t last = -1;
        for (unsigned j = 0; j < O2N_FGP_SLOTS; j++) {
            if (mask & (1u << j)) {
                assert(pos[j] > last && pos[j] <= O2N_FGP_ONE);
                last = pos[j];
            }
        }
    }
    O2nFgDisplay display = {0}, counts;
    o2n_fgd_edge(&display, now);
    o2n_fgd_picture(&display, now, now, 1, O2N_FGD_FIRST);
    o2n_fgd_picture(&display, now + 1, now + 2 * O2N_FGD_PERIOD_NS, 1, O2N_FGD_MADE);
    o2n_fgd_take(&display, &counts);
    assert(counts.pictures == 2 && counts.gpu_late == 1 && counts.repeats == 1);
    assert(!display.pictures && display.flip);
    o2n_fgd_break(&display);
    assert(!display.flip && display.grid == now);
    return 0;
}
