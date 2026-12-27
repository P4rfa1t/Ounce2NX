#pragma once

/*
 * RAM compression (ram_compression = on): when the process runs short and
 * the zero-page reclaim finds too little (o2n/reclaim.h), chunks of the lazy
 * heap outside the NVN pools are compressed (LZ4, o2n/codec.h) into a store
 * and their memory is given back (src/runtime/zram.c). A copy has whole 4 KiB
 * pages of its own there, and its last part shares a page with others'
 * (o2n/ztail.h):
 *
 *  - the supervisor compresses a few chunks while the game runs (the store
 *    copy is made first); then, with the game's threads paused and no SVC in
 *    flight naming the chunk, it makes the chunk read-only, checks that the
 *    copy decodes to the chunk exactly, and unmaps the chunk. The chunk stays
 *    marked mapped, with its copy's place in g_o2n_commit.zrec;
 *  - a thread that touches the chunk faults; the exception entry
 *    (commit_asm.s) calls o2n_zram_fault on the runtime's own stack with every
 *    register saved. With the heap as code-memory aliases (o2n/heapalias.h,
 *    the default) it maps the memory behind the chunk, decodes the copy
 *    straight into it and only then shows the chunk, whole. Without them it
 *    decodes the copy, then maps the chunk a page at a time and fills each
 *    page at once. Another thread that touches the chunk (or a page not
 *    mapped yet) faults too and waits until this one has left the entry.
 *    Before an SVC hands the chunk to the kernel the gate touches it the same
 *    way (o2n_commit_range, zin);
 *  - a chunk brought back is not compressed again until every candidate has
 *    had its turn (it is in use); neither is one that does not compress below
 *    three quarters, or one written while it was checked.
 *
 * Without the aliases a thread that touches a page in the moment between its
 * map and its fill reads zeros, and a write it makes then is lost. Pausing
 * the other threads instead is not done:
 * the entry would wait for a thread the kernel pins in a critical section of
 * the SDK (it pauses only once the thread calls SynchronizePreemptionState),
 * which may itself be waiting for the entry.
 */

#include <stdbool.h>
#include <stdint.h>

#include "o2n/commit.h"

/* VA reserved for the store, below the side range: this much, or the
   smaller size when the larger does not fit there. */
#define O2N_ZRAM_STORE_SIZE (2048ULL << 20)
#define O2N_ZRAM_STORE_SIZE_MIN (1024ULL << 20)

/* Launcher thread, after lazy memory and the reclaim are up: allocates the
   bookkeeping, reserves the store and turns compression on. Returns false
   (logged) if it cannot. */
bool o2n_zram_start(void);
bool o2n_zram_on(void);
/* zram_hot_backoff (o2n/config.h, o2n/zheat.h): before o2n_zram_start. */
void o2n_zram_set_hot_backoff(bool on);
/* Whether the backoff is on (its bookkeeping allocated). */
bool o2n_zram_hot_backoff(void);
/* Chunks brought back so far and the ns that took (log figures; any thread). */
void o2n_zram_back_totals(uint64_t *n, uint64_t *ns);
/* Diagnostics: one chunk compressed, brought back, checked; logged. */
void o2n_zram_self_test(void);

/* Exception entry, with the chunk's word not 0: 0 when the chunk is back
   (or changed meanwhile: the access is retried at once), 1 to retry after a
   wait (busy: being given back), else the map's result (the crash path).
   While a gpu_map_first hold is open (o2n/gpumap.h) a chunk that needs new
   memory first sleeps until it closes, then gives 0. */
uint32_t o2n_zram_fault(uint64_t idx);
/* The same for a pinned thread's helper (o2n/pinfault.h), without the
   hold: the pinned thread spins meanwhile. */
uint32_t o2n_zram_fault_pinned(uint64_t idx);

/* Restores outside the exception entry (zram_parallel, with the heap as
   aliases). The kernel lets one thread at a time into the entry, so restores
   in there run one after another, whatever cores are free. Instead the entry
   (commit_asm.s) keeps the fault's frame in a slot and resumes the thread in
   o2n_zram_out, on the slot's own stack: o2n_zram_outside brings the chunk
   back there, or waits while another thread has it, and the thread enters
   the exception once more to get its registers and its place back. Until the
   chunk is shown whole, the other threads fault on it as before.
   Offsets are commit_asm.s's. */
#define O2N_ZOUT_SLOTS 16u
typedef struct {
    uint32_t taken;     /* 0x00 written in the entry only */
    uint32_t rc;        /* 0x04 0: resume; else the crash path */
    uint64_t idx;       /* 0x08 the chunk */
    uint64_t stack;     /* 0x10 the top of the slot's stack */
    uint64_t pad;
    uint64_t frame[16]; /* 0x20 the kernel's frame of the fault (0x78 bytes) */
} O2nZramOut;
_Static_assert(offsetof(O2nZramOut, rc) == 0x04, "commit_asm.s");
_Static_assert(offsetof(O2nZramOut, idx) == 0x08, "commit_asm.s");
_Static_assert(offsetof(O2nZramOut, stack) == 0x10, "commit_asm.s");
_Static_assert(offsetof(O2nZramOut, frame) == 0x20, "commit_asm.s");
_Static_assert(sizeof(O2nZramOut) == 0xa0, "commit_asm.s");
extern O2nZramOut g_o2n_zout[O2N_ZOUT_SLOTS];
extern uint32_t g_o2n_zout_n; /* slots in use for this; 0: restores stay in the entry */
void o2n_zram_outside(O2nZramOut *o);
/* Before o2n_zram_start (default on). */
void o2n_zram_set_parallel(bool on);
/* Supervisor, between two chunks it takes: lets a thread run that holds a
   chunk another one waits for. */
void o2n_zram_let_by(void);

/* Supervisor. Whether chunk idx (marked mapped, outside the pools) may be
   compressed now; then its copy in the store (its word, 0 if it does not
   compress enough or the store is full). The game runs meanwhile. */
bool o2n_zram_candidate(uint64_t idx);
uint32_t o2n_zram_prepare(uint64_t addr);
/* With the game paused and the chunk checked outside every pool and SVC:
   gives it back if it still decodes from rec exactly (bytes saved, 0 if
   not; rec is freed then). */
uint64_t o2n_zram_commit(uint64_t addr, uint32_t rec, const O2nReclaimOps *ops);
/* The same without a pause, for the heap as code-memory aliases
   (o2n/heapalias.h): the chunk is marked busy, checked against the SVCs in
   flight, taken back from the game whole (a thread that touches it then
   waits in the exception entry), compared with its copy and unmapped; if
   anything is in the way it is shown again as it was. */
uint64_t o2n_zram_commit_live(uint64_t addr, uint32_t rec);
/* For a thread waiting for memory: one chunk on probation (or, with fresh,
   one still shown) taken, compressed and given back before its copy's store
   pages are mapped, so it works with no memory left. The memory saved, or
   0. Supervisor only. */
uint64_t o2n_zram_squeeze(uint64_t addr, bool fresh);
/* Whether [addr, addr + size) overlaps the store (its reserve is mapped
   from the start and must never be given back as the game's memory). */
bool o2n_zram_in_store(uint64_t addr, uint64_t size);
/* Chunks left so far because the SVCs in flight could not be read: a pass
   that met one did not look at all it could give back. */
uint64_t o2n_zram_blind(void);
/* Unmaps the shared pages left empty (o2n/ztail.h), then moves copies out of
   the reserve while memory allows, so that it is free for the next squeeze.
   Supervisor only. */
void o2n_zram_tidy(void);
/* Probation (the heap as aliases; supervisor only): the game is shown out
   of the chunk at addr and its memory kept; a touch shows it again (warm,
   about as costly as a fresh chunk). false: refused (busy, an SVC in
   flight names it, a module's source or an attribute, or the list full). */
bool o2n_zram_probe(uint64_t addr);
/* Up to max chunks on probation for min_age_ns or more and still untouched,
   oldest first, taken off the list. */
uint32_t o2n_zram_cold(uint64_t *addrs, uint32_t max, uint64_t min_age_ns);
/* Its memory read into the supervisor's buffer while it is busy (about
   10 us at the supervisor's own priority; false: no longer on probation),
   then compressed into the store (0: none) while the game runs; low
   priority is fine there, nothing waits for it. */
bool o2n_zram_copy_cold(uint64_t addr);
uint32_t o2n_zram_pack_copied(uint64_t addr);
/* Gives its memory back if it is still on probation (bytes saved); else, or
   without a copy, it is shown again. rec is used or freed. */
uint64_t o2n_zram_evict(uint64_t addr, uint32_t rec);
uint32_t o2n_zram_probing(void);
/* Whether compression may give chunks back now: not while it holds after
   more than ZRAM_RATE_MAX restores in one second, unless urgent (a game
   thread waits for memory). */
bool o2n_zram_may_give(bool urgent);
/* Whether at most ZRAM_RATE_MAX chunks came back in this second. */
bool o2n_zram_calm(void);
/* Frees a copy o2n_zram_commit was not given. */
void o2n_zram_forget(uint32_t rec);
/* Every candidate had its turn: chunks brought back may go again. With
   zram_hot_backoff: next: nothing else can be taken, so the laps go on to the
   one where the first chunk the game used may go again; the ones used most go
   last. waiting: for a thread that waits for memory (or that may soon): the
   chunks that do not compress or could not be taken stay out, unless there
   is nothing else. */
void o2n_zram_lap(bool waiting, bool next);
/* Whether the game brought the chunk back more than once lately (the backoff
   has a level for it). */
bool o2n_zram_hot_before(uint64_t idx);

/* Status line (supervisor). */
void o2n_zram_log_status(bool final);

/* The heap's chunks the game has memory in, by why their memory is there (or
   is not), for the log. Each counts once, under the first that holds. */
typedef struct {
    uint32_t all;
    uint32_t packed;  /* a compressed copy instead */
    uint32_t probing; /* on probation, or busy */
    uint32_t gpu;     /* in `gpu`: the GPU may read them */
    uint32_t holes;   /* some of their pages were given back */
    uint32_t hard;    /* did not compress */
    uint32_t used;    /* kept out: the game brought them back before */
    uint32_t held;    /* kept out: could not be taken */
    uint32_t lap;     /* out until the next lap */
    uint32_t left;    /* may be taken */
} O2nZramCensus;
/* gpu: a bit per chunk, or NULL. */
void o2n_zram_census(const uint64_t *gpu, O2nZramCensus *out);
/* Each chunk the census counts as held. */
void o2n_zram_each_held(const uint64_t *gpu, void (*fn)(void *ctx, uint64_t addr, uint64_t size),
                        void *ctx);
/* Crash report (the exception entry), now the tick the crash was taken at:
   the last chunks brought back, by which thread and how long before. A crash
   on zeros read from one of them points at the moment between a page's map
   and its fill. */
void o2n_zram_log_recent(uint64_t now);
