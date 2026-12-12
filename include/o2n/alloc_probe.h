#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stdatomic.h>

/* Scalar game_log call from a profile cave. x0 is NULL, x1 is the tag,
   x2 is the operation and x3 is an opaque allocator identity. x4 is capacity
   for INIT or request size for ALLOC/FAIL. x5 is the actual size for ALLOC/FREE.
   x6 and x7 are total free and largest allocatable bytes for INIT/ALLOC/FAIL.
   Unused arguments are zero. Publish ALLOC before returning the pointer to
   its caller and FREE before releasing it. INIT and FINISH must follow the
   allocator's lifetime and run without concurrent operations on it. */
#define O2N_ALLOC_PROBE_TAG UINT64_C(0x4f324e414c4c4f43)
enum {
    O2N_ALLOC_PROBE_INIT = 1,
    O2N_ALLOC_PROBE_ALLOC,
    O2N_ALLOC_PROBE_FAIL,
    O2N_ALLOC_PROBE_FREE,
    O2N_ALLOC_PROBE_FINISH,
};

typedef struct {
    _Atomic uint64_t writers, revision;
    _Atomic uint64_t id, capacity, live, peak, min_free, min_largest;
    _Atomic uint64_t allocs, frees, failures, max_request;
    _Atomic bool active;
} O2nAllocProbe;

typedef struct {
    uint64_t revision, id, capacity, live, peak, min_free, min_largest;
    uint64_t allocs, frees, failures, max_request;
    bool active;
} O2nAllocProbeSnapshot;

static inline void o2n_alloc_probe_extreme(_Atomic uint64_t *value, uint64_t candidate,
                                           bool maximum)
{
    uint64_t old = atomic_load(value);
    while ((maximum ? candidate > old : candidate < old) &&
           !atomic_compare_exchange_weak(value, &old, candidate)) {
    }
}

/* One allocator at a time. Updating counters and reading a snapshot take no
   allocator locks. Actual block bytes exclude allocator bookkeeping. Free
   limits are SDK samples and may include the effects of concurrent work. */
static inline bool o2n_alloc_probe_record(O2nAllocProbe *p, uint64_t event, uint64_t id,
                                          uint64_t request, uint64_t actual, uint64_t total,
                                          uint64_t largest)
{
    uint64_t capacity = event == O2N_ALLOC_PROBE_INIT ? request : atomic_load(&p->capacity);
    if (!id || !capacity || actual > capacity || total > capacity || largest > capacity ||
        event < O2N_ALLOC_PROBE_INIT || event > O2N_ALLOC_PROBE_FINISH ||
        (event != O2N_ALLOC_PROBE_INIT &&
         (id != atomic_load(&p->id) || !atomic_load(&p->active)))) {
        return false;
    }

    atomic_fetch_add(&p->writers, 1);
    switch (event) {
    case O2N_ALLOC_PROBE_INIT:
        atomic_store(&p->id, id);
        atomic_store(&p->capacity, capacity);
        atomic_store(&p->live, 0);
        atomic_store(&p->peak, 0);
        atomic_store(&p->min_free, total);
        atomic_store(&p->min_largest, largest);
        atomic_store(&p->allocs, 0);
        atomic_store(&p->frees, 0);
        atomic_store(&p->failures, 0);
        atomic_store(&p->max_request, 0);
        atomic_store(&p->active, true);
        break;
    case O2N_ALLOC_PROBE_ALLOC:
        o2n_alloc_probe_extreme(&p->peak, atomic_fetch_add(&p->live, actual) + actual, true);
        atomic_fetch_add(&p->allocs, 1);
        break;
    case O2N_ALLOC_PROBE_FAIL:
        atomic_fetch_add(&p->failures, 1);
        break;
    case O2N_ALLOC_PROBE_FREE:
        atomic_fetch_sub(&p->live, actual);
        atomic_fetch_add(&p->frees, 1);
        break;
    case O2N_ALLOC_PROBE_FINISH:
        atomic_store(&p->live, 0);
        atomic_store(&p->active, false);
        break;
    }
    if (event == O2N_ALLOC_PROBE_ALLOC || event == O2N_ALLOC_PROBE_FAIL) {
        o2n_alloc_probe_extreme(&p->min_free, total, false);
        o2n_alloc_probe_extreme(&p->min_largest, largest, false);
        o2n_alloc_probe_extreme(&p->max_request, request, true);
    }
    atomic_fetch_add(&p->revision, 1);
    atomic_fetch_sub(&p->writers, 1);
    return true;
}

/* Reader retries on its next tick if a writer overlaps the read. */
static inline bool o2n_alloc_probe_snapshot(const O2nAllocProbe *p, uint64_t previous,
                                            O2nAllocProbeSnapshot *out)
{
    uint64_t revision = atomic_load(&p->revision);
    if (revision == previous || atomic_load(&p->writers)) {
        return false;
    }
    *out = (O2nAllocProbeSnapshot){
        .revision = revision,
        .id = atomic_load(&p->id),
        .capacity = atomic_load(&p->capacity),
        .live = atomic_load(&p->live),
        .peak = atomic_load(&p->peak),
        .min_free = atomic_load(&p->min_free),
        .min_largest = atomic_load(&p->min_largest),
        .allocs = atomic_load(&p->allocs),
        .frees = atomic_load(&p->frees),
        .failures = atomic_load(&p->failures),
        .max_request = atomic_load(&p->max_request),
        .active = atomic_load(&p->active),
    };
    return !atomic_load(&p->writers) && revision == atomic_load(&p->revision);
}

static inline uint64_t o2n_alloc_probe_shortfall(uint64_t request, uint64_t largest)
{
    return request > largest ? request - largest : 0;
}
