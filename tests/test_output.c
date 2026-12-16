#include <assert.h>
#include <limits.h>

#include "../src/runtime/output.h"
#include "o2n/membudget.h"

int main(void)
{
    O2nOutputFormat f = {5, 2, 48000};
    assert(o2n_output_supported(&f, 3072));
    assert(!o2n_output_supported(&f, 0));
    assert(!o2n_output_supported(&f, INT_MAX));
    f.rate = 44100;
    assert(!o2n_output_supported(&f, 1024));
    f.rate = 48000;
    f.channels = 3;
    assert(!o2n_output_supported(&f, 1024));

    uint32_t samples[] = {0xbf800000, 0x3f000000, 0x40000000, 0x7fc00000, 0, 0};
    int16_t pcm[4];
    o2n_output_convert(pcm, samples, 2, 2);
    assert(pcm[0] == INT16_MIN && pcm[1] == INT16_MAX);
    assert(pcm[2] == 16384 && pcm[3] == 0);
    o2n_output_convert(pcm, samples, 2, 1);
    assert(pcm[0] == pcm[1] && pcm[2] == pcm[3]);
    o2n_output_convert(pcm, samples, 1, 6);
    assert(pcm[0] < 0 && pcm[1] == INT16_MAX);
    assert(o2n_output_pcm(0x38000000) == 1);
    assert(o2n_output_pcm(0x37ffffff) == 0);

    O2nOutputQueue q = {.capacity = 4096};
    for (int i = 0; i < O2N_OUTPUT_BUFFERS; i++) {
        assert(o2n_output_slot(&q) == i);
        q.frames[i] = 256;
        q.queued += 256;
    }
    assert(!o2n_output_free(&q));
    o2n_output_release(&q, 4);
    o2n_output_release(&q, 4);
    assert(o2n_output_slot(&q) == 4 && o2n_output_free(&q) == 2304);

    const uint64_t mib = 1ull << 20;
    O2nBudgetStats stats = {.min_free = UINT64_MAX};
    assert(o2n_budget_query(&stats, 22, 8192 * mib, 3600 * mib, 2100 * mib,
                            2304 * mib, 0) == (8192 - 204) * mib);
    assert(o2n_budget_query(&stats, 22, 8192 * mib, 3600 * mib, 2589 * mib,
                            2304 * mib, 0) == 8192 * mib);
    assert(stats.active_clamps == 2 && stats.active_zero == 1 && !stats.min_free);
}
