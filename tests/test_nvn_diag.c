#include <assert.h>
#include "o2n/nvn_diag.h"

static void check_finish_sites(void)
{
    uint64_t sites[O2N_NVN_FINISH_SITES] = {0};
    uint64_t threshold = O2N_NVN_FINISH_WAIT_NS;
    assert(!o2n_nvn_finish_site(sites, 0, threshold + 1));
    assert(!o2n_nvn_finish_site(sites, 4, threshold));
    for (unsigned i = 0; i < O2N_NVN_FINISH_SITES; i++) {
        uint64_t pc = 4u + i * (4u * O2N_NVN_FINISH_SITES);
        assert(o2n_nvn_finish_site(sites, pc, threshold + 1));
        assert(!o2n_nvn_finish_site(sites, pc, threshold + 1000000));
    }
    assert(!o2n_nvn_finish_site(sites, 8, threshold + 1));
    assert(!o2n_nvn_finish_site(sites, 4, threshold + 1));
}

static void check_pinned(void)
{
    const uint64_t mib = 1ull << 20;
    O2nNvnPinned p = {0};
    o2n_nvn_pinned_add(&p, 0xe2, 700 * mib);
    o2n_nvn_pinned_add(&p, 0xe2, 100 * mib);
    o2n_nvn_pinned_add(&p, 0xa1, 260 * mib);
    o2n_nvn_pinned_add(&p, 0x21, 140 * mib);
    o2n_nvn_pinned_add(&p, 0, 15 * mib);
    o2n_nvn_pinned_add(&p, 0x1e2, 5 * mib);
    assert(p.bytes[O2N_NV_PIN_E2] == 800 * mib);
    assert(p.bytes[O2N_NV_PIN_A1] == 260 * mib);
    assert(p.bytes[O2N_NV_PIN_21] == 140 * mib);
    assert(p.bytes[O2N_NV_PIN_OTHER] == 20 * mib);
    assert(o2n_nvn_pinned_total(&p) == 1220 * mib);
}

int main(void)
{
    check_finish_sites();
    check_pinned();
    return 0;
}
