#include <assert.h>
#include <stddef.h>
#include "o2n/passtime.h"

int main(void)
{
    assert(!o2n_gpu_report_ns(384, NULL));
    assert(!o2n_gpu_report_retire(NULL, 1));
    uint64_t report = 0;
    uint64_t snapshot = report;
    report = 384; /* GPU publishes after the CPU sampled a cleared slot. */
    assert(!o2n_gpu_report_ns(snapshot, &report));
    assert(report == 384);
    assert(o2n_gpu_report_ns(report, &report));
    assert(report == 625);
    assert(o2n_gpu_report_ns(1, &report) && report == 1);
    assert(o2n_gpu_report_ns(614400000, &report) && report == 1000000000);
    assert(o2n_gpu_report_check(0, 0) == O2N_REPORT_CLEARED);
    assert(o2n_gpu_report_check(0, 384) == O2N_REPORT_REUSED);
    assert(o2n_gpu_report_check(384, 0) == O2N_REPORT_REUSED);
    assert(o2n_gpu_report_check(384, 768) == O2N_REPORT_REUSED);
    assert(o2n_gpu_report_check(384, 384) == O2N_REPORT_READY);
    /* Queue A is blocked while queue B completes and leaves the ring.
       A later poll of A must not convert B's nanoseconds a second time. */
    uint64_t a = 0x100, b = 0x100, other = 0x200;
    assert(!o2n_gpu_report_retire(&other, b) && other == 0x200);
    assert(o2n_gpu_report_retire(&a, b) && !a);
    report = 384;
    assert(o2n_gpu_report_ns(report, &report));
    b = 0;
    if (a) {
        assert(o2n_gpu_report_ns(report, &report));
    }
    assert(report == 625 && !o2n_gpu_report_retire(&a, b));
    return 0;
}
