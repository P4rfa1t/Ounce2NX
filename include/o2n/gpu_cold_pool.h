#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Texture and image registrations share the same physical 32-byte slot.
   Registration and finalization of the same slot are ordered by the caller.
   Different slots may be updated concurrently on game threads. */
#define O2N_GPU_COLD_SLOTS 32768u
typedef struct {
    uintptr_t address, owner;
    uint64_t target; /* memory pool serial : one-based pool slot */
} O2nGpuColdSlot;

typedef struct {
    uint64_t live, overwritten; /* serial in high half protects reused memory pool slots */
} O2nGpuColdCounts;

typedef struct {
    O2nGpuColdCounts *counts;
    uint32_t count;
    O2nGpuColdSlot *slots;
    unsigned incomplete, revision;
} O2nGpuColdTable;

extern O2nGpuColdTable g_o2n_gpu_cold_table;

static inline uint64_t o2n_gpu_cold_target(uint32_t serial, uint32_t slot)
{
    return ((uint64_t)serial << 32) | slot;
}

static inline void o2n_gpu_cold_begin(O2nGpuColdTable *t, uint32_t serial, uint32_t slot)
{
    O2nGpuColdCounts *p = &t->counts[slot - 1];
    __atomic_store_n(&p->live, (uint64_t)serial << 32, __ATOMIC_RELEASE);
    __atomic_store_n(&p->overwritten, (uint64_t)serial << 32, __ATOMIC_RELEASE);
}

/* No table scan on the backing retry path. A late finalization must not
   decrement the count belonging to a new generation of the same pool. */
static inline void o2n_gpu_cold_adjust(uint64_t *counter, uint64_t target, int delta)
{
    uint64_t value = __atomic_load_n(counter, __ATOMIC_RELAXED);
    while ((value >> 32) == (target >> 32)) {
        uint64_t next = (value & UINT64_C(0xffffffff00000000)) | (uint32_t)(value + delta);
        if (__atomic_compare_exchange_n(counter, &value, next, false,
                                         __ATOMIC_RELEASE, __ATOMIC_RELAXED)) {
            break;
        }
    }
}

static inline O2nGpuColdSlot *o2n_gpu_cold_find(O2nGpuColdTable *t, uintptr_t address,
                                                bool insert)
{
    uint64_t hash = (address >> 5) * UINT64_C(11400714819323198485);
    if (address <= 1) {
        return NULL;
    }
    O2nGpuColdSlot *empty = NULL;
    unsigned scanned = 0;
    for (unsigned i = 0; i < 64; i++) {
        O2nGpuColdSlot *s = &t->slots[((hash >> 49) + i) % O2N_GPU_COLD_SLOTS];
        uintptr_t key = __atomic_load_n(&s->address, __ATOMIC_ACQUIRE);
        if (key == address) {
            return s;
        }
        if (key <= 1 && !empty) {
            empty = s;
        }
        if (!key) {
            scanned = i + 1;
            break;
        }
    }
    if (insert) {
        uintptr_t key = empty ? __atomic_load_n(&empty->address, __ATOMIC_ACQUIRE) : 0;
        if (empty && key <= 1 &&
            __atomic_compare_exchange_n(&empty->address, &key, address, false,
                                         __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            return empty;
        }
        /* A simultaneous registration with the same hash may have taken
           the first empty slot. Continue the bounded probe past it. */
        for (unsigned i = scanned; scanned && i <= 64; i++) {
            O2nGpuColdSlot *s = &t->slots[((hash >> 49) + i - 1) % O2N_GPU_COLD_SLOTS];
            key = __atomic_load_n(&s->address, __ATOMIC_ACQUIRE);
            if (key <= 1 && __atomic_compare_exchange_n(&s->address, &key, address, false,
                                                         __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
                return s;
            }
        }
        /* Never infer unreachability after a lost entry. */
        __atomic_store_n(&t->incomplete, 1, __ATOMIC_RELEASE);
    }
    return NULL;
}

/* Cache the physical table slot only. Registration can change its target
   or reuse it for another address, so validate its key on every hit and
   read the target separately. Missing entries must be looked up again. */
static inline O2nGpuColdSlot *o2n_gpu_cold_find_hint(O2nGpuColdTable *t, uintptr_t address,
                                                     O2nGpuColdSlot **hint)
{
    O2nGpuColdSlot *s = *hint;
    if (!s || address <= 1 || __atomic_load_n(&s->address, __ATOMIC_ACQUIRE) != address) {
        s = o2n_gpu_cold_find(t, address, false);
        *hint = s;
    }
    return s;
}

static inline uint64_t o2n_gpu_cold_register(O2nGpuColdTable *t, uintptr_t owner,
                                             uintptr_t address, uint64_t target)
{
    if (target && (!(uint32_t)target || (uint32_t)target > t->count)) {
        __atomic_store_n(&t->incomplete, 1, __ATOMIC_RELEASE);
        return 0;
    }
    O2nGpuColdSlot *s = o2n_gpu_cold_find(t, address, target != 0);
    if (!s) {
        return 0;
    }
    __atomic_store_n(&s->owner, owner, __ATOMIC_RELEASE);
    uint64_t old = __atomic_exchange_n(&s->target, target, __ATOMIC_ACQ_REL);
    if (target && target != old) {
        o2n_gpu_cold_adjust(&t->counts[(uint32_t)target - 1].live, target, 1);
    }
    if (old) {
        O2nGpuColdCounts *p = &t->counts[(uint32_t)old - 1];
        if (old != target) {
            o2n_gpu_cold_adjust(&p->live, old, -1);
        }
        o2n_gpu_cold_adjust(&p->overwritten, old, 1);
    }
    if (!target) {
        __atomic_store_n(&s->owner, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&s->address, 1, __ATOMIC_RELEASE);
    }
    __atomic_add_fetch(&t->revision, 1, __ATOMIC_RELEASE);
    return old;
}

static inline void o2n_gpu_cold_finalize(O2nGpuColdTable *t, uintptr_t owner)
{
    for (unsigned i = 0; i < O2N_GPU_COLD_SLOTS; i++) {
        O2nGpuColdSlot *s = &t->slots[i];
        if (__atomic_load_n(&s->owner, __ATOMIC_ACQUIRE) == owner) {
            uint64_t old = __atomic_exchange_n(&s->target, 0, __ATOMIC_ACQ_REL);
            if (old) {
                o2n_gpu_cold_adjust(&t->counts[(uint32_t)old - 1].live, old, -1);
            }
            __atomic_store_n(&s->owner, 0, __ATOMIC_RELEASE);
            __atomic_store_n(&s->address, 1, __ATOMIC_RELEASE);
        }
    }
    __atomic_add_fetch(&t->revision, 1, __ATOMIC_RELEASE);
}

/* Snapshot only. Never use a concurrent observation as an eviction permit. */
static inline int o2n_gpu_cold_live(const O2nGpuColdTable *t, uint64_t target)
{
    uint32_t slot = (uint32_t)target;
    if (!slot || slot > t->count || __atomic_load_n(&t->incomplete, __ATOMIC_ACQUIRE)) {
        return -1;
    }
    uint64_t value = __atomic_load_n(&t->counts[slot - 1].live, __ATOMIC_ACQUIRE);
    return (value >> 32) == (target >> 32) ? (int)(uint32_t)value : -1;
}

#define O2N_GPU_COLD_MIN (16ull << 20)
#define O2N_GPU_COLD_CHUNK 65536u
typedef struct {
    uint64_t bytes;
    uint32_t flags, idle_frames;
    int live;
    bool resident, writable, fenced, exclusive, intercepted;
} O2nGpuColdGate;

const char *o2n_gpu_cold_blocker(const O2nGpuColdGate *gate);

/* Single service writer. The final report can read counters concurrently. */
typedef struct {
    uint64_t compressed, restored, original_bytes, compressed_bytes, saved_bytes;
    uint64_t probe_skips, opaque_skips, restore_ms_max;
} O2nGpuColdStats;

/* Service thread only. The owner must exclude aliases, registrations and
   submissions throughout a transition. Release is all-or-nothing. Restore
   writes private staging until publish makes the mapping visible and
   invalidates image and descriptor caches. Failure must stop submission. */
typedef struct {
    void *ctx;
    bool (*read)(void *, size_t, void *);
    bool (*release)(void *);
    bool (*allocate)(void *, size_t);
    bool (*write)(void *, size_t, const void *);
    bool (*publish)(void *);
    void (*abort)(void *);
    uint64_t (*milliseconds)(void *);
} O2nGpuColdOps;

typedef struct {
    uint8_t *data;
    size_t capacity, used, original;
    O2nGpuColdStats *stats;
} O2nGpuColdStore;

typedef struct {
    uint8_t raw[O2N_GPU_COLD_CHUNK], encoded[O2N_GPU_COLD_CHUNK + 512];
} O2nGpuColdScratch;

bool o2n_gpu_cold_probe(const O2nGpuColdOps *ops, size_t bytes, O2nGpuColdScratch *s);
bool o2n_gpu_cold_save(O2nGpuColdStore *store, const O2nGpuColdGate *gate,
                       const O2nGpuColdOps *ops, O2nGpuColdScratch *s);
bool o2n_gpu_cold_restore(O2nGpuColdStore *store, const O2nGpuColdOps *ops,
                          O2nGpuColdScratch *s);
