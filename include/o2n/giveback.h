#pragma once

/*
 * Memory given back from the game's own GPU-only pools.
 *
 * A Switch 2 game may map all of its memory itself (svcMapPhysicalMemory in
 * the alias region): every page it maps is then taken from the Switch 1's
 * application pool at once, and a page the game never touches costs as much
 * as one it uses. Pools the CPU may not touch (NVN_POOL_CPU_NO_ACCESS) that
 * hold render targets or back virtual pools often stay mostly unused.
 *
 * So the all-zero 64 KiB chunks of such a pool are unmapped when the pool is
 * made (the game's CPU may not touch them while the pool lives), and mapped
 * again, as fresh zero pages, when the GPU needs them (a memory block over
 * them), when the CPU or an SVC touches them, and (without own-memory
 * reclaims) when the pool is finalized. A chunk that is not all zero holds
 * data and stays, except where o2n_gb_drop gives back memory nothing may
 * read again (keyed shader code) and where a reclaim that must find memory
 * gives back the data finalized GPU-only pools left (O2nGbKeep). One bit
 * per chunk of the covered range records what is given back now. Portable
 *; the kernel calls come in ops.
 *
 * With lazy memory, memory reclaims (src/runtime/reclaim.c) give back
 * all-zero chunks of the rest of the game's own memory the same way
 * (o2n_gb_reclaim), with the game paused. The gate also uses the same bits
 * to defer backing newly mapped physical memory. The bits say what to map
 * for the CPU, the GPU and SVCs alike.
 */

#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "o2n/commit.h"
#include "o2n/phys_lifetime.h"

#define O2N_GB_SHIFT 16 /* 64 KiB chunks */
#define O2N_GB_CHUNK (1ull << O2N_GB_SHIFT)
#define O2N_GB_FRAGMENTS 256u
#define O2N_GB_LAZY_MIN (1ull << 20)
#define O2N_GB_FAULT_RESERVE (16ull << 20)
#define O2N_GB_IPC_RESERVE (4ull << 20)
#define O2N_GB_IPC_SMALL_MAX (2ull << 20)
#define O2N_GB_RECLAIM_BELOW (64ull << 20)

typedef struct {
    uint64_t base; /* chunk aligned */
    uint64_t size; /* bytes covered, chunk aligned */
    uint64_t *bits;
    uint64_t out;   /* bytes given back now */
    uint64_t peak;  /* most bytes given back at once */
    uint64_t given; /* bytes given back in all */
    uint64_t taken; /* bytes mapped again in all */
    uint64_t faults; /* chunks the CPU touched and the exception entry mapped again */
    /* 1 while reclaims give back the game's own memory (o2n_gb_reclaim). The
       exception entry then retries, as for the lazy heap, a permission fault
       in the covered range (a reclaim's read-only moment) and a translation
       fault in a chunk whose bit is clear (another thread mapped it again
       while this one waited to enter); without it both crash at once. */
    uint32_t own;
    uint32_t pad;
    uint64_t reclaimed; /* bytes o2n_gb_reclaim gave back in all */
    /* One bit per chunk, or NULL (o2n_gb_init): the chunks o2n_gb_drop gave
       back with whatever they held. Cleared when o2n_gb_give, o2n_gb_reclaim
       or o2n_gb_forget take a chunk over; a chunk mapped again keeps its bit
       until then, so only a bit with the chunk still given back counts
       (o2n_gb_drop_check). */
    uint64_t *dropped;
    uint64_t drop_bytes; /* bytes o2n_gb_drop gave back in all */
    uint64_t deferred; /* newly allocated bytes whose backing was deferred */
    uint64_t fail_addr; /* first fault remap handed to the crash handler */
    uint32_t fail_rc;
    uint32_t fragments; /* number of active page masks, read by commit_asm */
    /* Optional compressed backing. Called only under the physical owner. */
    uint32_t (*materialize)(uint64_t addr, uint64_t size);
    void (*removed)(uint64_t addr, uint64_t size);
    /* Sparse zero backing for fresh maps under reserve pressure. Each word
       holds a chunk address and a 16-bit page mask. Never overlaps bits. */
    uint64_t fragment[O2N_GB_FRAGMENTS];
    O2nPhysLife *life; /* optional, installed once before launching guest threads */
} O2nGiveback;

/* The exception entry (src/runtime/commit_asm.s) reads these offsets. */
static_assert(offsetof(O2nGiveback, base) == 0x00 && offsetof(O2nGiveback, size) == 0x08 &&
                   offsetof(O2nGiveback, bits) == 0x10 && offsetof(O2nGiveback, out) == 0x18 &&
                   offsetof(O2nGiveback, taken) == 0x30 && offsetof(O2nGiveback, faults) == 0x38 &&
                   offsetof(O2nGiveback, own) == 0x40 &&
                   offsetof(O2nGiveback, fail_addr) == 0x68 &&
                   offsetof(O2nGiveback, fail_rc) == 0x70 &&
                   offsetof(O2nGiveback, fragments) == 0x74,
               "O2nGiveback layout");
static_assert(O2N_GB_SHIFT == 16, "the exception entry maps 64 KiB chunks");

typedef struct {
    uint32_t (*unmap)(uint64_t addr, uint64_t size); /* svcUnmapPhysicalMemory */
    uint32_t (*map)(uint64_t addr, uint64_t size);   /* svcMapPhysicalMemory */
    /* 1 all zero, 0 not, -1 unreadable (o2n_safe_all_zero). */
    int (*all_zero)(const void *p, size_t n);
} O2nGbOps;

/* Serialize physical reclaim with fault and explicit remaps. Try only,
   before acquiring pause. Lazy-heap-only work needs no physical owner. */
static inline bool o2n_gb_try_reclaim(uint64_t *owner)
{
    uint64_t none = 0;
    return __atomic_compare_exchange_n(owner, &none, UINT64_MAX, false,
                                       __ATOMIC_ACQUIRE, __ATOMIC_RELAXED);
}

/* Publish a validated read-only span with rollback on unmap failure.
   Hold the physical owner across setting the bits and unmapping. */
O2nReclaimResult o2n_gb_publish(O2nGiveback *g, uint64_t addr, uint64_t size,
                                const O2nReclaimOps *ops);

/* Words of bitmap for size bytes. */
enum {
    O2N_GB_DEFER = 1, O2N_GB_GIVE, O2N_GB_DROP, O2N_GB_ZERO,
    O2N_GB_COMPRESS, O2N_GB_RESTORE, O2N_GB_REMAP
};
/* Return the same sequence number used by the chunk history ring. */
uint32_t o2n_gb_event(uint64_t addr, uint64_t size, unsigned kind);
unsigned o2n_gb_history(uint64_t addr, uint8_t *events, unsigned cap);

size_t o2n_gb_words(uint64_t size);

/* Covers [base, base + size) (both chunk aligned, size not 0) with bits, which
   holds o2n_gb_words(size) zeroed words. False if not. */
bool o2n_gb_init(O2nGiveback *g, uint64_t base, uint64_t size, uint64_t *bits);

/* Caller holds the physical owner and verified a fresh, empty alias range.
   Only defer fragments that cannot fit above the fault reserve. On a
   slot collision, leave the entire map untouched and retry through reclaim. */
bool o2n_gb_defer_fresh(O2nGiveback *g, uint64_t addr, uint64_t size, uint64_t free);
/* Fault only the addressed page. UINT32_MAX means it is no longer deferred. */
uint32_t o2n_gb_fragment_fault(O2nGiveback *g, uint64_t far, const O2nGbOps *ops);
bool o2n_gb_full_out(const O2nGiveback *g, uint64_t addr);
/* True if the page at addr is given back now. */
bool o2n_gb_is_out(const O2nGiveback *g, uint64_t addr);

/* Bytes of the whole chunks inside [addr, addr + size) given back now (the
   parts outside the covered range count nothing). */
uint64_t o2n_gb_out(const O2nGiveback *g, uint64_t addr, uint64_t size);

/* Intersection with outstanding chunks, including partial chunks. */
uint64_t o2n_gb_coverage(const O2nGiveback *g, uint64_t addr, uint64_t size);

/* Clip a kernel free block to the run of out/free chunks containing addr.
   Returns whether the result is logical physical memory (out). */
bool o2n_gb_query(const O2nGiveback *g, uint64_t addr, uint64_t *lo, uint64_t *hi);

static inline bool o2n_gb_phys_fits(uint64_t free, uint64_t need)
{
    return !need || (free >= O2N_GB_FAULT_RESERVE && need <= free - O2N_GB_FAULT_RESERVE);
}

/* Small synchronous IPC/SVC pre-backing of already-mapped guest ranges may
   dip below the 16 MiB GPU/allocation reserve while keeping 4 MiB for CPU
   exception faults. */
static inline bool o2n_gb_ipc_fits(uint64_t free, uint64_t need)
{
    if (o2n_gb_phys_fits(free, need)) {
        return true;
    }
    return need <= O2N_GB_IPC_SMALL_MAX && free >= O2N_GB_IPC_RESERVE &&
           need <= free - O2N_GB_IPC_RESERVE;
}

/* A transient synchronous IPC buffer is protected by the in-flight list.
   Bound the entire rounded span, not each 64 KiB restore independently.
   Never extend this allowance to GPU maps, pinned pointers or async IPC. */
#define O2N_GB_IPC_SYNC_MAX (4ull << 20)
static inline bool o2n_gb_sync_span(uint32_t svc, bool pin, uint64_t addr, uint64_t size)
{
    return (svc == 0x21 || svc == 0x22) && !pin && size && size <= UINT64_MAX - addr &&
           size <= O2N_GB_IPC_SYNC_MAX - (addr & (O2N_GB_CHUNK - 1));
}

static inline bool o2n_gb_sync_fits(uint64_t free, uint64_t need)
{
    return o2n_gb_ipc_fits(free, need) ||
           (need <= O2N_GB_IPC_SYNC_MAX && free >= O2N_GB_IPC_RESERVE &&
            need <= free - O2N_GB_IPC_RESERVE);
}

typedef struct {
    uint64_t lo, hi; /* whole-chunk interior */
    uint64_t head, tail; /* boundary bytes to map now */
} O2nGbLazyMap;

/* Plan a request the gate verified is entirely kernel-free and in the
   game's physical mapping region. Both end fragments must fit. */
bool o2n_gb_lazy_plan(const O2nGiveback *g, uint64_t addr, uint64_t size, uint64_t free,
                       O2nGbLazyMap *plan);
/* Publish a planned interior after both edges succeeded. Returns newly
   allocated bytes, preserving existing out chunks and their data notes.
   The caller serializes against backing and explicit unmaps. */
uint64_t o2n_gb_defer(O2nGiveback *g, const O2nGbLazyMap *plan);
uint32_t o2n_gb_apply_lazy(O2nGiveback *g, const O2nGbLazyMap *plan, const O2nGbOps *ops,
                           uint64_t *deferred, uint32_t *undo_rc);

/* Gives back the whole chunks inside [addr, addr + size) that read all zero
   and are not given back yet, each run of them with one unmap. A chunk that
   cannot be read, or a run whose unmap fails (memory the kernel will not
   unmap: a device mapping, a lock), stays as it is. Returns the bytes given
   back. */
uint64_t o2n_gb_give(O2nGiveback *g, uint64_t addr, uint64_t size, const O2nGbOps *ops);

/* Gives back the whole chunks inside [addr, addr + size) that are not given
   back now, whatever they hold: for memory nothing may read again (shader
   code the runtime has keyed). A touch then maps a fresh zero chunk. Each
   run is marked before its unmap, so a touch right after the unmap maps it
   again; a run whose unmap fails is unmarked and stays. Each chunk given
   back is noted in `dropped` (if set). Returns the bytes given back. */
uint64_t o2n_gb_drop(O2nGiveback *g, uint64_t addr, uint64_t size, const O2nGbOps *ops);

/* Bytes of the chunks [addr, addr + size) touches that o2n_gb_drop gave back
   and that are still given back: nothing wrote them since, so they read zero
   where data was. Atomics only. */
uint64_t o2n_gb_drop_check(const O2nGiveback *g, uint64_t addr, uint64_t size);

/* A successful remap near the low watermark also merits reclaim. A
   transient restore can leave the entire span outstanding without any
   allocation having been attempted. */
static inline bool o2n_gb_back_pressure(uint32_t rc, uint64_t need, uint64_t free)
{
    return o2n_commit_rc_waits(rc) ||
           (!rc && need && (free < need || free - need < O2N_GB_RECLAIM_BELOW));
}

/* Maps the given-back chunks that [addr, addr + size) touches again, each
   run with one map; their bits are cleared as they are mapped. Returns 0, or
   the first failed map or materialize result (the outstanding chunks stay
    given back). CARD/LOCK/THREADS/RESTORE results require a retry without
    requesting memory pressure. */
uint32_t o2n_gb_back(O2nGiveback *g, uint64_t addr, uint64_t size, const O2nGbOps *ops);

/* Gives back [addr, addr + size), whole chunks of the covered range none of
   which is given back now, if it reads all zero: checks that it is plain
   memory (read-write, no attribute), makes it read-only, reads
   it, marks its chunks given back and unmaps it. Marked before the unmap, so
   a touch after it maps a fresh chunk (the exception entry); a write while
   it is read-only takes a permission fault, which the entry retries while
   `own` is set. On a failed unmap (memory the kernel will not unmap) the
   marks are undone and the range is writable again. The caller keeps every
   other user away: the game's threads paused, the memory their SVCs hold and
   every NVN pool left out. */
O2nReclaimResult o2n_gb_reclaim(O2nGiveback *g, uint64_t addr, uint64_t size,
                                const O2nReclaimOps *ops);

/* The game mapped or unmapped [addr, addr + size) itself: the whole chunks
   inside are no longer given back. A chunk it covers in part stays: after
   a map, its first touch maps the rest of it; before an unmap,
   o2n_gb_back_edges maps it. No kernel call; atomics only (game threads).
   Returns the bytes forgotten. */
uint64_t o2n_gb_forget(O2nGiveback *g, uint64_t addr, uint64_t size);

/* Before the game unmaps [addr, addr + size) itself: the given-back chunks
   it covers in part (its first and last) are mapped again, as a touch would
   map them. Left given back, a later touch would map such a chunk whole,
   the part the game unmapped too. Returns the last map's result. */
uint32_t o2n_gb_back_edges(O2nGiveback *g, uint64_t addr, uint64_t size, const O2nGbOps *ops);

/* A game may create another pool over finalized data without rewriting it.
   Record the allocation serial for each surviving run. The runtime checks
   for zeroes under protection or saves a verified copy before unmapping.
   Reused backing stays protected until a full chunk is unmapped. The
   runtime holds a lock except for the operations documented as atomic. */
#define O2N_GB_KEEP_MAX 2048u
#define O2N_GB_KEEP_RUN (16u * O2N_GB_CHUNK) /* bytes of a run at most */

typedef struct {
    uint64_t addr, hash;
    uint32_t size, serial; /* runs are bounded to 1 MiB */
} O2nGbKept;

static inline bool o2n_gb_kept_current(const O2nGiveback *g, const O2nGbKept *e,
                                        uint64_t addr, uint64_t size)
{
    return g && (!g->life || (e->serial && e->serial == o2n_phys_serial(g->life, addr, size)));
}

typedef struct {
    O2nGbKept e[O2N_GB_KEEP_MAX]; /* oldest first */
    uint32_t n;
    uint64_t bytes;  /* noted now */
    uint64_t pushed; /* bytes no longer noted because the list was full (they stay) */
    /* One bit per chunk of the give-back's covered range each (o2n_gb_words
       zeroed words), or NULL. bits: the chunks noted now (o2n_gb_kept_check).
       reused: chunks a pool was made over while they were noted or lost (the
       game uses that memory again as it left it). lost: chunks a reclaim
       gave back with noted data (o2n_gb_reclaim_kept). A physical unmap
       invalidates overlapping notes and clears reuse and loss for chunks
       it covers in full (o2n_gb_keep_forget). */
    uint64_t *bits;
    uint64_t *reused;
    uint64_t *lost;
} O2nGbKeep;

/* Query the kernel block containing addr. On success end is its exclusive
   page-aligned end and resident distinguishes physical backing from a hole. */
typedef uint32_t (*O2nGbQueryFn)(uint64_t addr, uint64_t *end, bool *resident);

/* Count resident pages once per pool VA, independent of overlapping GPU views.
   Reject unaligned ranges, unsupported memory types and incomplete walks. */
bool o2n_gb_resident_pages(uint64_t addr, uint64_t size, O2nGbQueryFn query, uint64_t *pages);

typedef struct {
    uint64_t removed; /* resident and deferred bytes released, even on error */
    uint32_t rc;
} O2nGbUnmapResult;

/* Release a validated, page-aligned physical range. When an aligned interior
   has resident pages, validate the range and release that interior first to
   make room for boundary restoration. Preserve zero boundaries as sparse
   page masks when possible, restoring compressed boundaries first. Unmap verified resident
   runs and retire bookkeeping for each completed span, including deferred
   chunks skipped by the kernel calls. The caller serializes against backing
   and explicit maps. */
O2nGbUnmapResult o2n_gb_phys_unmap(O2nGiveback *g, O2nGbKeep *keep, uint64_t addr, uint64_t size,
                                  const O2nGbOps *ops, O2nGbQueryFn query);

/* A hash of n bytes (a multiple of 8, 8-byte aligned) for o2n_gb_keep: a
   change of any word changes it. */
typedef uint64_t (*O2nGbHashFn)(const void *p, size_t n);
uint64_t o2n_gb_hash(const void *p, size_t n);

/* With lifetime tracking the runtime can omit hash to record only the
   allocation identity. Such notes can never drive destructive hash reclaim.
   Notes the whole chunks inside [addr, addr + size) that are not given back
   now, in runs of at most O2N_GB_KEEP_RUN, with an optional hash (the caller
   must ensure readability before requesting a hash). Runs noted before that overlap the
   range go first: these notes replace them. When the list is full the
   oldest runs go (their memory stays). Returns the bytes noted. */
uint64_t o2n_gb_keep(O2nGbKeep *k, const O2nGiveback *g, uint64_t addr, uint64_t size,
                     O2nGbHashFn hash);

/* Retire just the checked prefix and keep the unexamined suffix noted. */
void o2n_gb_keep_consume(O2nGbKeep *k, const O2nGiveback *g, uint32_t i, uint64_t bytes);
/* Forgets run i. */
void o2n_gb_keep_remove(O2nGbKeep *k, const O2nGiveback *g, uint32_t i);
/* Keep every chunk of a reused run protected until the game unmaps it. */
void o2n_gb_keep_retire(O2nGbKeep *k, const O2nGiveback *g, uint32_t i);

/* Bytes of the chunks [addr, addr + size) touches that are noted now (a pool
   made over the data a finalized pool left). Atomics only: any thread,
   without the lock. */
uint64_t o2n_gb_kept_check(const O2nGbKeep *k, const O2nGiveback *g, uint64_t addr,
                           uint64_t size);

/* A pool is made over [addr, addr + size) (atomics only: any thread,
   without the lock): marks the chunks it touches that are noted or lost as
   reused. Returns the bytes of the noted chunks it touches; *lost (if not
   NULL) gets the bytes of the lost chunks it touches that are still given
   back (they read zero in the pool). */
uint64_t o2n_gb_keep_made_over(O2nGbKeep *k, const O2nGiveback *g, uint64_t addr, uint64_t size,
                               uint64_t *lost);

/* Whether a chunk [addr, addr + size) touches is marked reused; whether the
   chunk at addr is lost (atomics only). */
bool o2n_gb_kept_reused(const O2nGbKeep *k, const O2nGiveback *g, uint64_t addr, uint64_t size);
bool o2n_gb_kept_valid(const O2nGbKeep *k, const O2nGiveback *g, uint64_t addr, uint64_t size);
bool o2n_gb_is_lost(const O2nGbKeep *k, const O2nGiveback *g, uint64_t addr);

/* A successful physical unmap invalidates notes on any touched chunk, and
   clears reused and lost on whole chunks (atomics only). */
void o2n_gb_keep_forget(O2nGbKeep *k, const O2nGiveback *g, uint64_t addr, uint64_t size);

typedef struct {
    uint64_t bytes;
    O2nReclaimResult result;
} O2nGbKeptZero;

/* Recheck a finalized run under the keep lock, physical owner and game
   pause. Retry a split or partially invalidated run in whole chunks. The
   caller has excluded live pools, SVCs and observed reuse. */
O2nGbKeptZero o2n_gb_reclaim_kept_zero(O2nGbKeep *k, O2nGiveback *g, const O2nGbKept *e,
                                       const O2nReclaimOps *ops);

/* Gives back the noted run e if its bytes are unchanged: checks that it is
   plain memory, makes it read-only, hashes it, marks its chunks given back
   (and lost in k, apart from the dropped ones of o2n_gb_drop_check) and
   unmaps it, as o2n_gb_reclaim does. O2N_RECLAIM_NOT_ZERO: its bytes
   changed (writable again); BUSY: not plain memory now, or a chunk of it is
   given back; FAILED: the unmap failed. The caller keeps every other user
   away: the game's threads paused, the memory their SVCs hold and every
   live NVN pool left out. */
O2nReclaimResult o2n_gb_reclaim_kept(O2nGbKeep *k, O2nGiveback *g, const O2nGbKept *e,
                                     const O2nReclaimOps *ops, O2nGbHashFn hash);

/* The data finalized pools left (src/runtime/nvn_dk.c), for memory reclaims
   (src/runtime/reclaim.c). The service thread notes a pool under the lock;
   a reclaim takes it with the game paused only if it is free (trylock: false
   if not), so neither waits for the other long. */
extern O2nGbKeep g_o2n_gb_keep;
extern uint32_t g_o2n_gb_gpu_unmap;
bool o2n_nvn_kept_trylock(void);
void o2n_nvn_kept_unlock(void);
/* A reclaim gave back n bytes of it (counted for the status line). */
void o2n_nvn_kept_given(uint64_t n);

/* Serialized against the game's physical map/unmap and the fault entry.
   One attempt, with no reclaim wait while holding the mapping lock. */
typedef struct {
    uint64_t need, available;
} O2nGbAttempt;

static inline uint64_t o2n_gb_shortfall(O2nGbAttempt a)
{
    /* Need is bounded by the size of the alias region. */
    uint64_t required = a.need + O2N_GB_FAULT_RESERVE;
    return required > a.available ? required - a.available + (4ull << 20) : 0;
}

uint32_t o2n_gate_gb_attempt(uint64_t addr, uint64_t size, O2nGbAttempt *snapshot,
                             uint64_t deadline);
uint32_t o2n_gate_gb_back(uint64_t addr, uint64_t size);
/* Sets the give-back up over the alias region if it is not yet (the first
   GPU-only pool does it otherwise). False if it cannot. Launcher or NVN
   service thread. */
bool o2n_nvn_gb_ready(void);
extern O2nGiveback g_o2n_gb;
