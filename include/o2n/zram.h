#pragma once

#include "o2n/giveback.h"

#define O2N_ZRAM_CAP (192ull << 20)
#define O2N_ZRAM_SLAB (256u << 10)
#define O2N_ZRAM_LIMIT (48u << 10)
#define O2N_ZRAM_MAX (1u << 20) /* GB_MAX_ALIAS / 64 KiB */

typedef struct {
    uint16_t slot, bytes;
    uint16_t tag; /* cooldown deadline when resident, checksum when compressed */
    uint8_t heat, flags;
} O2nZramPage;

#ifdef __cplusplus
static_assert(sizeof(O2nZramPage) == 8, "zram page metadata");
#else
_Static_assert(sizeof(O2nZramPage) == 8, "zram page metadata");
#endif

typedef struct {
    uint64_t used_slots, allocated, align_waste, holes;
    uint32_t sparse25, sparse50;
} O2nZramStats;

typedef bool (*O2nZramExpired)(uint64_t deadline);

typedef struct {
    uint64_t base, arena;
    uint32_t count;
    bool disabled;
    O2nZramPage *pages;
    uint64_t used[O2N_ZRAM_CAP / O2N_ZRAM_SLAB];
    uint8_t mapped[O2N_ZRAM_CAP / O2N_ZRAM_SLAB];
    uint64_t chunks, payload, slabs, faults, skips, races, failures;
    uint64_t repeats, cooldown_hits, compacted_slabs, moved_chunks, compacted_bytes;
    /* A bounded, resumable owner search. Entries are revalidated before use. */
    uint32_t cursor, owners[31], first_page, last_page;
    uint64_t covered;
    uint16_t source, next_source, found;
    bool scanning;
    O2nCommitMapFn map, unmap;
} O2nZram;

/* Physical owner required, compaction is never called by the fault path. */
O2nZramStats o2n_zram_stats(const O2nZram *z);
uint64_t o2n_zram_compact(O2nZram *z, unsigned limit, O2nZramExpired expired, uint64_t deadline);
bool o2n_zram_pinned(O2nZram *z, uint64_t addr);

extern O2nZram g_o2n_zram;
extern uint64_t g_o2n_phys_owner;

/* Serialized by the physical owner. Pinning is sticky through partial unmaps. */
void o2n_zram_track(O2nZram *z, uint64_t addr, uint64_t size);
void o2n_zram_pin(O2nZram *z, uint64_t addr, uint64_t size);
void o2n_zram_remove(O2nZram *z, uint64_t addr, uint64_t size);
bool o2n_zram_out(O2nZram *z, uint64_t addr);
bool o2n_zram_eligible(O2nZram *z, uint64_t addr, uint16_t now);
uint32_t o2n_zram_restore(O2nZram *z, uint64_t addr, uint16_t now, bool fault);
O2nReclaimResult o2n_zram_save(O2nZram *z, O2nGiveback *g, uint64_t addr,
                               uint16_t now, const O2nReclaimOps *ops);

uint32_t o2n_zram_back(O2nZram *z, O2nGiveback *g, uint64_t addr, uint64_t size,
                       uint32_t (*back)(uint64_t, bool));

/* Switch adapters. */
bool o2n_zram_boot(void);
uint32_t o2n_zram_before(uint64_t addr, uint64_t size);

/* A pool may cover several compressed chunks. Retry the whole pin after
   releasing the physical owner. Already restored chunks are no longer out.
   Never wait inside the fault handler or publish a partially restored pool. */
static inline uint32_t o2n_zram_prepare_pool(uint64_t addr, uint64_t size,
                                             void (*wait_retry)(uint32_t), uint32_t *retries)
{
    *retries = 0;
    uint32_t rc = o2n_zram_before(addr, size);
    while (o2n_commit_rc_waits(rc) && *retries < O2N_COMMIT_OOM_TRIES) {
        ++*retries;
        wait_retry(rc);
        rc = o2n_zram_before(addr, size);
    }
    return rc;
}

uint32_t o2n_zram_materialize(uint64_t addr, uint64_t size);
uint16_t o2n_zram_seconds(void);
bool o2n_pause_try(void);
bool o2n_gate_threads_complete(void);
