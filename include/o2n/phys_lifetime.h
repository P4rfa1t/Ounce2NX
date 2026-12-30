#pragma once

#include <stdbool.h>
#include <stdint.h>

/* Logical MapPhysicalMemory allocations, independent of where their bytes
   reside. Only the published serial may be sampled without the owner.
   No work on CPU faults, backing changes or swap I/O. Page numbers cover
   up to 44-bit guest VAs. A zero root denotes coarsened attribution. */
#define O2N_PHYS_RANGES 8192u

typedef struct {
    uint32_t first, end, root, serial;
} O2nPhysRange;

typedef struct {
    O2nPhysRange ranges[O2N_PHYS_RANGES]; /* sorted by first, disjoint */
    uint32_t count, peak, serial, missed, grouped;
    uint64_t pages, stale, unknown;
    /* Optional lock-free pool walk, only at index compaction. */
    void (*pools)(void (*visit)(void *, uint64_t, uint64_t), void *ctx);
} O2nPhysLife;

/* Add only gaps proven new by the serialized pre-map query. A single map
   can span old allocations, which retain their identity. Unknown or full
   tables lose attribution only and never authorize reuse of old records. */
void o2n_phys_mapped(O2nPhysLife *life, uint64_t addr, uint64_t size, uint64_t added);
void o2n_phys_unmapped(O2nPhysLife *life, uint64_t addr, uint64_t size);

/* A range spanning a hole, two roots or a partial unmap has no single
   identity. Zero is never a valid allocation serial. */
uint32_t o2n_phys_serial(const O2nPhysLife *life, uint64_t addr, uint64_t size);

/* Freshness token for one fixed span, even across allocation boundaries.
   Replacing any page requires a new global serial. A hole returns zero. */
uint32_t o2n_phys_latest(const O2nPhysLife *life, uint64_t addr, uint64_t size);

/* An older pool must never discard a page allocated after its creation.
   Reject unknown pages and check both sides of any split. */
bool o2n_phys_covers(const O2nPhysLife *life, uint32_t epoch, uint64_t addr, uint64_t size);
