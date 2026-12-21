/* memory_pack_burst = auto's decisions (o2n/packpolicy.h) on made-up windows. */
#include <stdio.h>
#include <stdlib.h>

#include "o2n/packpolicy.h"

#define CHECK(c)                                                         \
    do {                                                                 \
        if (!(c)) {                                                      \
            printf("%s:%d: check failed: %s\n", __FILE__, __LINE__, #c);  \
            exit(1);                                                     \
        }                                                                \
    } while (0)

#define M (1ull << 20)
#define S 1000000000ull

static void window(O2nPackPolicy *p, uint64_t packs, uint64_t young, uint64_t card_ms)
{
    const O2nChurnSample s = {packs, young, card_ms * 1000000ull, O2N_PACK_POLICY_WINDOW_NS};
    o2n_pack_policy_window(p, &s);
}

int main(void)
{
    const uint32_t AUTO = O2N_PACK_BURST_AUTO, ON = O2N_PACK_BURST_ON;
    const uint32_t URGENT = O2N_PACK_BURST_URGENT, OFF = O2N_PACK_BURST_OFF;
    O2nPackPolicy p = {0};

    /* No windows yet: auto is gentle for low free memory alone, full for the rest. */
    CHECK(o2n_pack_burst_plan(AUTO, &p, false, false, true, false) == O2N_BURST_BAND);
    CHECK(o2n_pack_burst_plan(AUTO, &p, true, false, true, false) == O2N_BURST_FULL);
    CHECK(o2n_pack_burst_plan(AUTO, &p, true, false, false, false) == O2N_BURST_FULL);
    CHECK(o2n_pack_burst_plan(AUTO, &p, false, true, false, false) == O2N_BURST_FULL);
    CHECK(o2n_pack_burst_plan(AUTO, &p, false, false, false, false) == O2N_BURST_NO);
    CHECK(o2n_pack_burst_plan(AUTO, &p, false, false, true, true) == O2N_BURST_FULL);
    /* The overrides are as before. */
    CHECK(o2n_pack_burst_plan(ON, &p, false, false, true, false) == O2N_BURST_FULL);
    CHECK(o2n_pack_burst_plan(URGENT, &p, false, false, true, false) == O2N_BURST_URGENT_ONLY);
    CHECK(o2n_pack_burst_plan(URGENT, &p, false, true, true, false) == O2N_BURST_FULL);
    CHECK(o2n_pack_burst_plan(URGENT, &p, true, false, true, false) == O2N_BURST_FULL);
    CHECK(o2n_pack_burst_plan(OFF, &p, true, true, true, true) == O2N_BURST_NO);
    CHECK(o2n_pack_calm_cold(AUTO, &p, 5) == 5);

    /* Few chunks packed: their churn says nothing. */
    window(&p, 20, 20, 0);
    CHECK(p.churn_pct == 0 && !p.thrash);

    /* EVT210c-like: 3500 packed in 10 s, 57% back, card reads 4.6 s of 10. */
    p = (O2nPackPolicy){0};
    window(&p, 3500, 2000, 4600);
    CHECK(p.thrash && p.thrashes == 1 && p.churn_pct == 57 && p.card_pct == 46);
    CHECK(o2n_pack_burst_plan(AUTO, &p, false, false, true, false) == O2N_BURST_HELD);
    /* A thrash never holds back a failed map, a fast fall or the minute after a failed map. */
    CHECK(o2n_pack_burst_plan(AUTO, &p, true, false, true, false) == O2N_BURST_FULL);
    CHECK(o2n_pack_burst_plan(AUTO, &p, false, true, true, false) == O2N_BURST_FULL);
    CHECK(o2n_pack_burst_plan(AUTO, &p, false, false, true, true) == O2N_BURST_FULL);
    /* Nor does it change on, urgent and off. */
    CHECK(o2n_pack_burst_plan(ON, &p, false, false, true, false) == O2N_BURST_FULL);
    CHECK(o2n_pack_calm_cold(ON, &p, 5) == 5);
    CHECK(o2n_pack_calm_cold(URGENT, &p, 5) == 5);
    CHECK(o2n_pack_calm_cold(AUTO, &p, 5) == O2N_PACK_THRASH_COLD_S);
    CHECK(o2n_pack_calm_cold(AUTO, &p, 30) == 30);

    /* It ends after two calm windows in a row; a middling one starts the count again. */
    window(&p, 0, 0, 0); /* weighted: 1750 packed, 1000 back */
    CHECK(p.thrash && p.churn_pct == 57 && p.calm == 0);
    window(&p, 2000, 100, 0); /* 2875 packed, 600 back: 20% */
    CHECK(p.thrash && p.churn_pct == 20 && p.calm == 0);
    window(&p, 2000, 50, 100); /* 3437, 350: 10%, card 1% */
    CHECK(p.thrash && p.churn_pct == 10 && p.calm == 1);
    window(&p, 2000, 100, 600); /* card 6%: not calm */
    CHECK(p.thrash && p.calm == 0);
    window(&p, 2000, 50, 0);
    CHECK(p.thrash && p.calm == 1);
    window(&p, 2000, 50, 0);
    CHECK(!p.thrash && p.calm == 0 && p.thrashes == 1);
    CHECK(o2n_pack_burst_plan(AUTO, &p, false, false, true, false) == O2N_BURST_BAND);
    CHECK(o2n_pack_calm_cold(AUTO, &p, 5) == 5);

    /* Card reads alone start one: 1.5 s of 10 without churn. */
    p = (O2nPackPolicy){0};
    window(&p, 0, 0, 1499);
    CHECK(!p.thrash);
    window(&p, 0, 0, 1500);
    CHECK(p.thrash && p.card_pct == 15);
    /* More chunks back than packed in the window, card time past the window: kept in bounds. */
    p = (O2nPackPolicy){0};
    const O2nChurnSample odd = {100, 400, 30 * S, 10 * S};
    o2n_pack_policy_window(&p, &odd);
    CHECK(p.churn_pct == 100 && p.card_pct == 100 && p.thrash);
    const O2nChurnSample none = {0, 0, 0, 0};
    o2n_pack_policy_window(&p, &none);
    CHECK(p.card_pct == 0);

    /* Churn just under the edge does not start one. */
    p = (O2nPackPolicy){0};
    window(&p, 1000, 399, 0);
    CHECK(!p.thrash && p.churn_pct == 39);
    window(&p, 0, 2, 0); /* 500 packed, 201 back: 40% */
    CHECK(p.thrash && p.churn_pct == 40);

    /* The card: auto keeps the in-play limits for low free memory alone. */
    CHECK(!o2n_pack_card_fast(AUTO, false, true, false));
    CHECK(o2n_pack_card_fast(AUTO, false, true, true));
    CHECK(o2n_pack_card_fast(AUTO, true, false, false));
    CHECK(!o2n_pack_card_fast(AUTO, false, false, true));
    CHECK(o2n_pack_card_fast(ON, false, true, false));
    CHECK(o2n_pack_card_fast(URGENT, false, true, false));
    CHECK(o2n_pack_card_fast(OFF, false, true, false));
    CHECK(!o2n_pack_card_fast(OFF, false, false, false));

    /* A gentle burst reads at a low priority down to 64 MiB free. */
    CHECK(o2n_pack_band_hurry(64 * M - 1) && !o2n_pack_band_hurry(64 * M));
    CHECK(O2N_PACK_BAND_TO > (96ull << 20));

    /* Exactly 5% card time breaks the calm streak. */
    p = (O2nPackPolicy){0};
    window(&p, 0, 0, 1500);
    window(&p, 0, 0, 499);
    CHECK(p.thrash && p.calm == 1);
    window(&p, 0, 0, 500);
    CHECK(p.thrash && p.calm == 0 && p.card_pct == 5);

    const O2nChurnSample large = {UINT64_MAX, UINT64_MAX / 2 + 1,
                                  (UINT64_MAX / 100) * 15, UINT64_MAX};
    p = (O2nPackPolicy){.packs = UINT64_MAX, .thrashes = UINT32_MAX};
    o2n_pack_policy_window(&p, &large);
    CHECK(p.packs == UINT64_MAX && p.churn_pct == 50 && p.card_pct == 14);
    CHECK(p.thrash && p.thrashes == UINT32_MAX);
    o2n_pack_policy_window(&p, &large);
    CHECK(p.packs == UINT64_MAX && p.churn_pct == 75);
    const O2nChurnSample maxed = {UINT64_MAX, UINT64_MAX, UINT64_MAX, UINT64_MAX};
    o2n_pack_policy_window(&p, &maxed);
    CHECK(p.young == UINT64_MAX && p.churn_pct == 100 && p.card_pct == 100);
    o2n_pack_policy_window(NULL, &maxed);
    o2n_pack_policy_window(&p, NULL);
    CHECK(p.thrash && p.churn_pct == 100);
    CHECK(o2n_pack_burst_plan(AUTO, NULL, false, false, true, false) == O2N_BURST_BAND);
    CHECK(o2n_pack_burst_plan(UINT32_MAX, &p, true, true, true, true) == O2N_BURST_NO);
    CHECK(o2n_pack_calm_cold(AUTO, NULL, 5) == 5);

    printf("pack policy passed\n");
    return 0;
}
