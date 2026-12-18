#include <assert.h>
#include <stdint.h>

#include "../src/runtime/nvn_gpu_blocks.h"

int main(void)
{
    assert(o2n_gpu_span_contains(100, 100, 100, 100));
    assert(o2n_gpu_span_contains(100, 100, 199, 1));
    assert(!o2n_gpu_span_contains(100, 100, 200, 1));
    assert(!o2n_gpu_span_contains(100, 100, 99, 2));
    assert(!o2n_gpu_span_contains(100, 100, 199, 2));
    assert(o2n_gpu_span_overlaps(100, 100, 99, 2));
    assert(!o2n_gpu_span_overlaps(100, 100, 200, 1));
    assert(!o2n_gpu_span_valid(0, 0));
    assert(!o2n_gpu_span_valid(UINT64_MAX, 1));
    assert(o2n_gpu_span_valid(UINT64_MAX - 1, 1));
    assert(!o2n_gpu_span_contains(UINT64_MAX - 1, 3, UINT64_MAX - 1, 1));
    assert(!o2n_gpu_span_contains(1, 10, UINT64_MAX - 1, 3));
    assert(!o2n_gpu_span_overlaps(1, 10, UINT64_MAX - 1, 3));
    uint64_t token = (UINT64_C(5) << 32) | 319;
    o2n_gpu_cancel_slot(&token, 383);
    assert(token == ((UINT64_C(5) << 32) | 319));
    o2n_gpu_cancel_slot(&token, 319);
    assert(!token);
    return 0;
}
