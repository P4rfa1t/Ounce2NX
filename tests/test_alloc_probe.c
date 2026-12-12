#include <assert.h>
#include <pthread.h>

#include "o2n/alloc_probe.h"

static O2nAllocProbe probe;

static void *allocate_and_free(void *arg)
{
    (void)arg;
    for (unsigned i = 0; i < 10000; i++) {
        assert(o2n_alloc_probe_record(&probe, O2N_ALLOC_PROBE_ALLOC, 1, 8, 16, 192, 160));
        assert(o2n_alloc_probe_record(&probe, O2N_ALLOC_PROBE_FREE, 1, 0, 16, 0, 0));
    }
    return NULL;
}

int main(void)
{
    O2nAllocProbeSnapshot s;
    assert(!o2n_alloc_probe_snapshot(&probe, 0, &s));
    assert(!o2n_alloc_probe_record(&probe, O2N_ALLOC_PROBE_FREE, 1, 0, 32, 0, 0));
    assert(o2n_alloc_probe_record(&probe, O2N_ALLOC_PROBE_INIT, 1, 256, 0, 248, 240));
    assert(o2n_alloc_probe_snapshot(&probe, 0, &s));
    assert(s.id == 1 && s.capacity == 256 && s.active && s.live == 0 && s.peak == 0);
    assert(s.min_free == 248 && s.min_largest == 240);
    assert(!o2n_alloc_probe_snapshot(&probe, s.revision, &s));

    assert(!o2n_alloc_probe_record(&probe, O2N_ALLOC_PROBE_ALLOC, 2, 90, 96, 152, 144));
    assert(o2n_alloc_probe_record(&probe, O2N_ALLOC_PROBE_ALLOC, 1, 90, 96, 152, 144));
    assert(o2n_alloc_probe_record(&probe, O2N_ALLOC_PROBE_ALLOC, 1, 29, 32, 120, 80));
    assert(o2n_alloc_probe_record(&probe, O2N_ALLOC_PROBE_FAIL, 1, 100, 0, 120, 80));
    assert(o2n_alloc_probe_record(&probe, O2N_ALLOC_PROBE_FREE, 1, 0, 96, 0, 0));
    assert(o2n_alloc_probe_record(&probe, O2N_ALLOC_PROBE_ALLOC, 1, 16, 16, 194, 128));
    assert(o2n_alloc_probe_snapshot(&probe, s.revision, &s));
    assert(s.live == 48 && s.peak == 128 && s.min_free == 120 && s.min_largest == 80);
    assert(s.allocs == 3 && s.frees == 1 && s.failures == 1 && s.max_request == 100);
    assert(o2n_alloc_probe_shortfall(100, 80) == 20);
    assert(o2n_alloc_probe_shortfall(80, 80) == 0);
    assert(o2n_alloc_probe_shortfall(64, 80) == 0);
    assert(o2n_alloc_probe_record(&probe, O2N_ALLOC_PROBE_FINISH, 1, 0, 0, 0, 0));
    assert(!o2n_alloc_probe_record(&probe, O2N_ALLOC_PROBE_ALLOC, 1, 29, 32, 120, 80));
    assert(o2n_alloc_probe_snapshot(&probe, s.revision, &s));
    assert(!s.active && s.live == 0 && s.peak == 128);

    assert(o2n_alloc_probe_record(&probe, O2N_ALLOC_PROBE_INIT, 1, 256, 0, 248, 240));
    pthread_t threads[4];
    for (unsigned i = 0; i < 4; i++) {
        assert(pthread_create(&threads[i], NULL, allocate_and_free, NULL) == 0);
    }
    for (unsigned i = 0; i < 4; i++) {
        assert(pthread_join(threads[i], NULL) == 0);
    }
    assert(o2n_alloc_probe_snapshot(&probe, s.revision, &s));
    assert(s.live == 0 && s.peak >= 16 && s.peak <= 64);
    assert(s.allocs == 40000 && s.frees == 40000 && s.failures == 0 && s.max_request == 8);
    assert(s.min_free == 192 && s.min_largest == 160);
    return 0;
}
