#include "o2n/movie_speed.h"
#include <assert.h>

static void sample(O2nMovieSpeed *s, uint64_t ns, unsigned count)
{
    while (count--) {
        o2n_movie_sample(s, ns);
    }
}

int main(void)
{
    O2nMovieSpeed s;
    o2n_movie_speed_reset(&s);
    assert(s.level == O2N_MV_SPEED_NORMAL);
    o2n_movie_sample(&s, 18000001);
    assert(s.level == O2N_MV_SPEED_FAST);
    sample(&s, 13000000, 59);
    assert(s.level == O2N_MV_SPEED_FAST);
    o2n_movie_sample(&s, 13000000);
    assert(s.level == O2N_MV_SPEED_NORMAL);

    o2n_movie_speed_reset(&s);
    o2n_movie_sample(&s, 26000001);
    assert(s.level == O2N_MV_SPEED_TURBO);
    for (uint64_t ns = 23000000; ns <= 25000000; ns += 1000000) {
        o2n_movie_sample(&s, ns);
        assert(s.level == O2N_MV_SPEED_TURBO);
        assert(s.slow == 0);
    }
    sample(&s, 15000000, 59);
    assert(s.level == O2N_MV_SPEED_TURBO);
    o2n_movie_sample(&s, 15000000);
    assert(s.level == O2N_MV_SPEED_FAST);
    sample(&s, 13000000, 60);
    assert(s.level == O2N_MV_SPEED_NORMAL);

    o2n_movie_speed_reset(&s);
    o2n_movie_sample(&s, 22000001);
    assert(s.level == O2N_MV_SPEED_FAST);
    o2n_movie_sample(&s, 22000001);
    assert(s.level == O2N_MV_SPEED_FAST);
    o2n_movie_sample(&s, 22000001);
    assert(s.level == O2N_MV_SPEED_TURBO);
    return 0;
}
