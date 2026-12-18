#include "o2n/zheat.h"
#include <assert.h>

int main(void)
{
    /* A first restore must survive the next lap, including at wrap. */
    uint16_t lap = UINT16_MAX, until = (uint16_t)(lap + 2);
    assert(o2n_zheat_out(until, lap));
    assert(o2n_zheat_out(until, 0));
    assert(!o2n_zheat_out(until, 1));

    uint8_t level = 0;
    for (unsigned i = 1; i <= O2N_ZHEAT_MAX + 1; i++) {
        lap = until;
        o2n_zheat_back(&level, &until, lap);
        assert(level == (i > O2N_ZHEAT_MAX ? O2N_ZHEAT_MAX : i));
        assert((uint16_t)(until - lap) == o2n_zheat_laps(level));
    }
    lap = (uint16_t)(until + o2n_zheat_laps(level));
    o2n_zheat_back(&level, &until, lap);
    assert(level == O2N_ZHEAT_MAX - 1);
    return 0;
}
