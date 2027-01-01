#pragma once

#define O2N_COMMIT_RESTORE_GAVE_UP_OFFSET 0x10e0
#define O2N_COMMIT_RESTORE_FAR_OFFSET 0x10e8
#define O2N_COMMIT_REPEAT_MAX 520
#define O2N_COMMIT_RESTORE_MAX 4000
#define O2N_COMMIT_RESTORE_TRIES 1000 /* 5 seconds at 5 ms per wait */
#define O2N_COMMIT_ASIDE_PINNED 0
#define O2N_COMMIT_ASIDE_REPEAT 1
#define O2N_COMMIT_ASIDE_PROBE 2
#define O2N_COMMIT_ASIDE 0xfffe /* retry outside the kernel exception slot */

/* Internal retry results, distinct from kernel memory failures. The fault
   assembly also accepts this range when restoring physical backing. */
#define O2N_COMMIT_RC_CARD 0x3f0
#define O2N_COMMIT_RC_LOCK 0x3f1
#define O2N_COMMIT_RC_THREADS 0x3f2
#define O2N_COMMIT_RC_RESTORE 0x3f3

#ifndef __ASSEMBLER__

/*
 * Lazy memory: the game's heap is a range of the alias region with no memory
 * behind it, and memory is mapped (svcMapPhysicalMemory) one chunk at a time
 * when it is first needed:
 *
 *  - a thread touches an unmapped chunk: the data abort reaches the runtime's
 *    exception entry (src/runtime/commit_asm.s), which maps the chunk and
 *    resumes the faulting instruction;
 *  - an SVC is about to hand a heap range to the kernel (IPC buffers,
 *    MapMemory sources, ...): the kernel answers unmapped memory with an
 *    error instead of a fault, so the gate maps the range first
 *    (o2n_commit_range).
 *
 * Mapped chunks stay mapped while the game runs, except all-zero memory a
 * reclaim gives back when the process runs short (o2n/reclaim.h): a whole
 * chunk, or pages of one (the chunk is then marked as having holes, which
 * the exception entry and o2n_commit_range map again). The state is one global
 * (g_o2n_commit) because the exception entry reads it by symbol; its layout
 * is shared with commit_asm.s. This file is portable and runs
 * on game threads (no libc).
 */

#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define O2N_COMMIT_TOP_PCS 64
#define O2N_COMMIT_MIN_SHIFT 12 /* 4 KiB */
#define O2N_COMMIT_MAX_SHIFT 21 /* 2 MiB: heap sizes are 2 MiB multiples */
/* Waits for memory after a failed map: 400 x 5 ms = 2 s (commit_asm.s
   has the same values). */
#define O2N_COMMIT_OOM_WAIT_NS 5000000ull
#define O2N_COMMIT_OOM_TRIES 400u

/* A faulting pc and the lr at the fault: a fault in a shared routine (a
   memcpy) says little by its pc alone. The exception entry counts each pair;
   seen is the count at the last o2n_commit_window_pcs (C only). */
typedef struct {
    uint64_t pc;
    uint64_t count;
    uint64_t lr;
    uint64_t seen;
} O2nCommitPc;

typedef uint32_t (*O2nCommitMapFn)(uint64_t addr, uint64_t size);

typedef struct {
    /* Read and written by commit_asm.s: offsets are checked below. */
    uint64_t base;      /* 0x00 start of the range, chunk aligned */
    uint64_t limit;     /* 0x08 bytes from base the game may use (its heap size) */
    uint64_t *bitmap;   /* 0x10 one bit per chunk: mapped */
    uint32_t shift;     /* 0x18 log2 of the chunk size */
    uint32_t enabled;   /* 0x1c */
    uint64_t chunks;    /* 0x20 chunks mapped, all paths */
    uint64_t faults;    /* 0x28 chunks mapped by the exception entry */
    uint64_t repeats;   /* 0x30 faults on a chunk already mapped (a race) */
    uint32_t fail_rc;   /* 0x38 result of the first failed map */
    uint32_t fail_count;/* 0x3c failed maps */
    uint64_t fail_addr; /* 0x40 chunk of the first failed map */
    uint64_t pc_other;  /* 0x48 faults whose pc did not fit the table */
    /* A fault on a chunk already marked mapped is resumed (another thread
       mapped it meanwhile), but only O2N_COMMIT_REPEAT_MAX times in a row
       for one address: then the entry gives up and the crash path reports
       it, instead of the thread faulting forever. */
    uint64_t repeat_far; /* 0x50 */
    uint32_t repeat_run; /* 0x58 */
    uint32_t gave_up;    /* 0x5c faults handed to the crash path after repeats */
    O2nCommitPc pcs[O2N_COMMIT_TOP_PCS]; /* 0x60 faulting pcs (approximate counts) */
    /* A map that fails for want of memory (o2n_commit_rc_waits) is tried again
       after a wait of up to O2N_COMMIT_OOM_WAIT_NS, up to O2N_COMMIT_OOM_TRIES
       times, by the exception entry and by o2n_commit_range's callers on game
       threads. Each wait sets oom_want, which the supervisor answers with a
       reclaim pass (o2n_reclaim_tick), and counts in oom_waits. The wait is
       on oom_gen. With memory_wait_wake on (o2n_commit_set_oom_wake),
       oom_gen goes up and wakes the waiters whenever a reclaim gives memory
       back (o2n_commit_oom_freed), so the thread maps again as soon as there
       is memory; a wait woken so does not count as a try and is counted in
       g_o2n_oom_woken. Off, oom_gen never moves and every wait is 5 ms. */
    uint32_t oom_want;  /* 0x860 */
    uint64_t oom_waits; /* 0x868 */
    /* C only through oom_empty. */
    /* Pairs taken out of pcs by o2n_commit_window_pcs (no fault in a window),
       so that later ones find room; o2n_commit_top_pcs counts them too. */
    O2nCommitPc retired[O2N_COMMIT_TOP_PCS];
    uint64_t retired_other; /* faults of retired pairs that did not fit */
    uint64_t other_seen;    /* pc_other at the last window */
    uint64_t cap;       /* size of the reserved range */
    uint64_t pre;       /* chunks mapped by o2n_commit_range */
    uint64_t dropped;   /* chunks given back by o2n_commit_drop */
    O2nCommitMapFn map; /* svcMapPhysicalMemory, or a fake in tests */
    /* One bit per chunk: marked mapped, but o2n_commit_reclaim unmapped some
       of its pages (NULL: only whole chunks are reclaimed). */
    uint64_t *holes;
    uint64_t reclaimed; /* pages given back by o2n_commit_reclaim */
    /* Reclaim ticks that answered oom_want and found nothing to give back
       (no pass possible, or a pass that gave back nothing). Configured
       reserve waits ignore this counter (o2n_commit_phys_retry). */
    uint32_t oom_empty;
    uint32_t oom_tries; /* immutable after boot, zero keeps the original waits */
    uint64_t sup_tls;   /* never wait for a reclaim pass on the supervisor */
    uint32_t oom_gen;   /* wake generation */
    uint32_t filling;
    /* Common commit code checks this optional table. It stays NULL for
       direct physical maps. Keep the fault entry offsets above unchanged. */
    uint32_t *zrec;
    uint32_t (*zin)(uint64_t addr);
    void (*zdrop)(uint64_t idx);
    uint32_t restore_gave_up; /* 0x10e0 reclaimed or compressed chunk */
    uint64_t restore_fail_far; /* 0x10e8 exact fault address */
    uint64_t cutting; /* partial unmap in progress: chunk index + 1, or zero */
    /* Maps o2n_commit_map_owned did not make: the chunk was RAM
       compression's (on probation, compressed or busy) when they came. */
    uint64_t map_again;
    /* Passes for a waiting thread that said something: they gave memory back
       or count in oom_empty. */
    uint32_t oom_answers;
    /* Give-backs of chunks in progress (o2n_commit_drop, _drop_range,
       _reclaim), and the address of the block being mapped whole (0: none).
       Each side writes its own, then reads the other's: a block is not
       mapped whole during a give-back, and a chunk of a block being mapped
       is not given back nor taken by RAM compression. */
    uint32_t dropping;
    uint64_t block;
    /* Maps a whole block, without the chunks' RAM compression words
       (o2n_commit_blocks; NULL: chunk by chunk). */
    O2nCommitMapFn map_block;
    uint64_t blocks;    /* blocks mapped whole */
    uint64_t blocks_ahead; /* of them, for a touch of one chunk */
} O2nCommit;

/* Blocks. The kernel puts 2 MiB that are mapped with one call, at an address
   that is a multiple of it, in one page. Mapped in smaller parts they stay
   in small pages, and the processor then has to look up addresses far more
   often. So 2 MiB with no chunk mapped in them are mapped whole where a
   range covers them all (o2n_commit_try_range), or for the first touch of
   one of their chunks (o2n_heap_map_owned, lazy_block_free_mib). */
#define O2N_COMMIT_BLOCK_SHIFT 21


static inline bool o2n_commit_cutting(const O2nCommit *c, uint64_t idx)
{
    return __atomic_load_n(&c->cutting, __ATOMIC_ACQUIRE) == idx + 1;
}

static_assert(offsetof(O2nCommit, restore_gave_up) == O2N_COMMIT_RESTORE_GAVE_UP_OFFSET, "commit_asm.s");
static_assert(offsetof(O2nCommit, restore_fail_far) == O2N_COMMIT_RESTORE_FAR_OFFSET, "commit_asm.s");

/* Pair with lazy startup publishing the table and its callbacks. */
static inline uint32_t o2n_commit_zrec(const O2nCommit *c, uint64_t idx)
{
    uint32_t *records = __atomic_load_n(&c->zrec, __ATOMIC_ACQUIRE);
    return records ? __atomic_load_n(&records[idx], __ATOMIC_ACQUIRE) : 0;
}

/* The exception wrapper counts even successful compressed faults as
   pinned retries. While peers are paused, end this chunk's retry run
   before publishing the restored bytes. Keep repeat_far for diagnostics.
   A failed restore or an unrelated fault must retain its retry budget. */
static inline void o2n_commit_restored(O2nCommit *c, uint64_t idx)
{
    uint64_t far = __atomic_load_n(&c->repeat_far, __ATOMIC_RELAXED);
    if (((far - c->base) >> c->shift) == idx) {
        __atomic_store_n(&c->repeat_run, 0, __ATOMIC_RELAXED);
    }
    __atomic_store_n(&c->zrec[idx], 0, __ATOMIC_RELEASE);
}

#define O2N_ZREC_BUSY 0xffffffffu
#define O2N_ZREC_PROBE 0xfffffffeu

static_assert(offsetof(O2nCommit, base) == 0x00, "commit_asm.s");
static_assert(offsetof(O2nCommit, limit) == 0x08, "commit_asm.s");
static_assert(offsetof(O2nCommit, bitmap) == 0x10, "commit_asm.s");
static_assert(offsetof(O2nCommit, shift) == 0x18, "commit_asm.s");
static_assert(offsetof(O2nCommit, enabled) == 0x1c, "commit_asm.s");
static_assert(offsetof(O2nCommit, chunks) == 0x20, "commit_asm.s");
static_assert(offsetof(O2nCommit, faults) == 0x28, "commit_asm.s");
static_assert(offsetof(O2nCommit, repeats) == 0x30, "commit_asm.s");
static_assert(offsetof(O2nCommit, fail_rc) == 0x38, "commit_asm.s");
static_assert(offsetof(O2nCommit, fail_count) == 0x3c, "commit_asm.s");
static_assert(offsetof(O2nCommit, fail_addr) == 0x40, "commit_asm.s");
static_assert(offsetof(O2nCommit, pc_other) == 0x48, "commit_asm.s");
static_assert(offsetof(O2nCommit, repeat_far) == 0x50, "commit_asm.s");
static_assert(offsetof(O2nCommit, repeat_run) == 0x58, "commit_asm.s");
static_assert(offsetof(O2nCommit, gave_up) == 0x5c, "commit_asm.s");
static_assert(offsetof(O2nCommit, pcs) == 0x60, "commit_asm.s");
static_assert(sizeof(O2nCommitPc) == 32, "commit_asm.s");
static_assert(offsetof(O2nCommit, oom_want) == 0x860, "commit_asm.s");
static_assert(offsetof(O2nCommit, oom_waits) == 0x868, "commit_asm.s");
static_assert(offsetof(O2nCommit, oom_gen) == 0x10c0, "commit_asm.s");
static_assert(offsetof(O2nCommit, oom_tries) == 0x10b4, "commit_asm.s");

extern O2nCommit g_o2n_commit;

/* The trampoline owns one deadline from the start of this fault's wait.
   A card signal or a change of retry reason still uses that deadline. */
static inline uint64_t o2n_commit_aside_wait_ns(const O2nCommit *c, uint64_t elapsed_ns)
{
    uint64_t budget = c->oom_tries * O2N_COMMIT_OOM_WAIT_NS;
    uint64_t left = elapsed_ns < budget ? budget - elapsed_ns : 0;
    return left < O2N_COMMIT_OOM_WAIT_NS ? left : O2N_COMMIT_OOM_WAIT_NS;
}

/* A configured map/restore failure ends on this fault's return trap.
   Legacy retries, permission repeats and the boot probe can refault. */
static inline uint32_t o2n_commit_aside_terminal_rc(const O2nCommit *c, uint32_t reason,
                                                    uint32_t rc)
{
    return c->oom_tries && (reason == O2N_COMMIT_ASIDE || reason == O2N_COMMIT_ASIDE_PINNED)
               ? rc : 0;
}

static inline uint32_t o2n_commit_tries(const O2nCommit *c, uint64_t tls)
{
    return c->oom_tries && tls != c->sup_tls ? c->oom_tries : O2N_COMMIT_OOM_TRIES;
}

/* Once physical admission hits the fault reserve, empty supervisor passes
   and early give-back signals cannot measure the remaining wait time. */
static inline bool o2n_commit_phys_retry(const O2nCommit *c, uint64_t tls, bool reserve,
                                         uint64_t elapsed_ns, uint32_t tries, uint32_t empty)
{
    if (reserve && c->oom_tries && tls != c->sup_tls) {
        return elapsed_ns < c->oom_tries * O2N_COMMIT_OOM_WAIT_NS;
    }
    return tries < o2n_commit_tries(c, tls) && empty < (c->oom_tries ? 10u : 2u);
}

static inline void o2n_commit_wait_setup(O2nCommit *c, uint32_t seconds, uint64_t tls)
{
    c->sup_tls = tls;
    c->oom_tries = (uint32_t)(seconds * 1000000000ull / O2N_COMMIT_OOM_WAIT_NS);
}

/* Words of bitmap needed for cap bytes at 1 << shift per chunk. */
size_t o2n_commit_bitmap_words(uint64_t cap, uint32_t shift);

/* Sets up c (not enabled, limit 0). base and cap must be chunk aligned and
   shift in [O2N_COMMIT_MIN_SHIFT, O2N_COMMIT_MAX_SHIFT]; bitmap must hold
   o2n_commit_bitmap_words(cap, shift) zeroed words. Returns false if not. */
bool o2n_commit_init(O2nCommit *c, uint64_t base, uint64_t cap, uint32_t shift,
                     uint64_t *bitmap, O2nCommitMapFn map);

/* True if addr lies in [base, base + limit). */
bool o2n_commit_inside(const O2nCommit *c, uint64_t addr);
/* True if addr lies in the range and its chunk is mapped. */
bool o2n_commit_mapped(const O2nCommit *c, uint64_t addr);

/* Maps every unmapped chunk that [addr, addr + size) shares with
   [base, base + limit), and maps again the chunks marked as having holes.
   Parts outside are left alone (the kernel judges them as usual). Returns
   0, or the first failed map's result (also recorded in fail_*). Safe on
   any thread, concurrently with faults. */
uint32_t o2n_commit_range(O2nCommit *c, uint64_t addr, uint64_t size);
/* o2n_commit_range without the record: a failure puts the failed chunk in
   *failed and is recorded with o2n_commit_note_fail only if the caller
   gives up (after waiting for memory). */
uint32_t o2n_commit_try_range(O2nCommit *c, uint64_t addr, uint64_t size, uint64_t *failed);
void o2n_commit_note_fail(O2nCommit *c, uint64_t chunk, uint32_t rc);

/* The kernel's results for a map that ran out of memory: LimitReached (the
   process's physical memory limit) and OutOfMemory (the memory manager).
   Only these are worth waiting for a reclaim pass; any other result (a bad
   range, the system resource) is not cured by one. */
#define O2N_COMMIT_RC_AGAIN 0x3ffu
/* map(addr, size) one chunk at a time, each with its RAM compression word
   (zrec) taken first, 0 to O2N_ZREC_BUSY, and set back to 0 after. A map
   decides from a look at the chunk's state that came earlier (the
   exception entry may wait between them, for memory or a GPU map's hold),
   and RAM compression may have taken the chunk since: put it on probation
   (the game shown out of it, its memory read through B) or given its
   memory back for a copy. Mapped and shown then, the chunk would have the
   game shown over B again (B becomes unreadable: the squeeze that copies
   it next stops the supervisor), or new zero memory over a compressed
   copy. A chunk whose word is not 0 is left alone: O2N_COMMIT_RC_AGAIN,
   and the caller looks at the chunk again (the entry's fault comes back
   and reads the word; o2n_commit_try_range brings it back, zin). The map's
   own result otherwise. Without RAM compression (zrec NULL) or outside the
   range, map(addr, size) as it is. */
uint32_t o2n_commit_map_owned(O2nCommit *c, uint64_t addr, uint64_t size, O2nCommitMapFn map);

#define O2N_COMMIT_RC_LIMIT 0x10801u
#define O2N_COMMIT_RC_NOMEM 0xd001u
static inline bool o2n_commit_rc_waits(uint32_t rc)
{
    return rc == O2N_COMMIT_RC_LIMIT || rc == O2N_COMMIT_RC_NOMEM;
}

static inline bool o2n_commit_rc_transient(uint32_t rc)
{
    return (rc >= O2N_COMMIT_RC_CARD && rc <= O2N_COMMIT_RC_RESTORE) ||
           rc == O2N_COMMIT_RC_AGAIN;
}

static inline bool o2n_commit_rc_retry(uint32_t rc)
{
    return o2n_commit_rc_waits(rc) || o2n_commit_rc_transient(rc);
}

/* Runtime only (commit_boot.c). One wait for memory after a map failed for
   want of it: asks for a reclaim pass (oom_want), counts in oom_waits and
   waits on oom_gen for up to O2N_COMMIT_OOM_WAIT_NS. True when it waited
   the whole time: only such a wait counts as one of O2N_COMMIT_OOM_TRIES
   (a thread woken early may find the memory taken by another). */
bool o2n_commit_oom_wait(O2nCommit *c);
/* Runtime only: memory was given back; wakes the threads waiting for it
   (memory_wait_wake on; nothing when off). */
void o2n_commit_oom_freed(O2nCommit *c);
/* Runtime only, at boot: memory_wait_wake (o2n/config.h). */
void o2n_commit_set_oom_wake(bool on);
bool o2n_commit_oom_wake(void);
/* The switch as a byte (commit_asm.s reads it). */
extern uint8_t g_o2n_oom_wake;
/* Waits for memory woken early by a give-back (commit_asm.s and
   o2n_commit_oom_wait count them). */
extern uint64_t g_o2n_oom_woken;
/* WaitForAddress's result when the value changed before the wait: the
   memory was given back meanwhile; not a try either. */
#define O2N_COMMIT_RC_ARB_CHANGED 0xfa01u

/* Bytes o2n_commit_range(c, addr, size) would have to map now: the unmapped
   chunks the range shares with [base, base + limit), and those with holes
   (whole; at most that much). */
uint64_t o2n_commit_unmapped(const O2nCommit *c, uint64_t addr, uint64_t size);

/* Bytes of the mapped chunks that [addr, addr + size) shares with
   [base, base + limit) (diagnostics). */
uint64_t o2n_commit_mapped_bytes(const O2nCommit *c, uint64_t addr, uint64_t size);

/* Reads n bytes at p: 1 if all zero, 0 if not, -1 if they could not be read. */
typedef int (*O2nAllZeroFn)(const void *p, size_t n);
/* The runtime's reader (commit_asm.s): a fault in it returns -1 instead of
   reaching the crash path. Only where the lazy memory entry is linked in. */
int o2n_safe_all_zero(const void *p, size_t n);
/* Copies n bytes (a multiple of 16) from src: 0, or -1 if a read faulted. */
int o2n_safe_copy(void *dst, const void *src, size_t n);

/* All-zero pages (of page bytes, a power of two dividing the chunk) in the
   chunk at addr, read through all_zero; -1 if that chunk is not mapped (it
   is then not read) or a page could not be read. Diagnostics. */
int32_t o2n_commit_zero_pages(const O2nCommit *c, uint64_t addr, uint32_t page,
                              O2nAllZeroFn all_zero);

/* A zero fill of [addr, addr + size) that leaves never-mapped chunks alone
   (freshly mapped memory reads zero; o2n/zerofill.h): calls fill(ctx, a, n)
   for the parts that must be written, which are the partial chunks at either
   end, the runs of mapped chunks, or the whole range when it is not inside
   [base, base + limit) or covers no whole chunk. A chunk of a block that is
   being mapped whole counts as mapped. Returns the chunks left alone. Only
   reads c; game-thread safe. */
typedef void (*O2nCommitFillFn)(void *ctx, uint64_t addr, uint64_t size);
uint64_t o2n_commit_zero_fill(const O2nCommit *c, uint64_t addr, uint64_t size,
                              O2nCommitFillFn fill, void *ctx);

/* Gives back the mapped chunk at addr (any address in it) whose content is
   no longer needed: marks it unmapped, then unmaps it; a later touch maps a
   fresh, zero chunk. Returns 0 (also when it was not mapped), or the unmap's
   result (it then stays marked mapped), or O2N_COMMIT_RC_AGAIN while its
   block is being mapped (it stays, too). If another thread marked it again
   meanwhile, it is mapped again (with c->map). The caller makes sure nothing
   uses the chunk: a write between the steps is lost. */
uint32_t o2n_commit_drop(O2nCommit *c, uint64_t addr, O2nCommitMapFn unmap);

/* What o2n_commit_drop_range did with the mapped chunks of its range, those
   of a block being mapped among them. */
typedef struct {
    uint64_t dropped; /* given back */
    uint64_t kept;    /* left, because want said so or their block is being mapped */
    uint64_t refused; /* left, because the kernel did not let their memory go */
} O2nCommitDrops;
typedef bool (*O2nCommitWantFn)(void *ctx, uint64_t idx);

/* o2n_commit_drop for every mapped chunk that lies whole in [addr, addr +
   size), clipped to [base, base + limit), if want(ctx, chunk index) agrees
   (NULL: all of them). Neighbours go with one unmap, up to 64 at a time; if
   that is refused, each goes on its own, and only those refused then stay
   mapped. The same rule: nothing may use the chunks meanwhile. */
void o2n_commit_drop_range(O2nCommit *c, uint64_t addr, uint64_t size, O2nCommitMapFn unmap,
                           O2nCommitWantFn want, void *ctx, O2nCommitDrops *out);


/* The kernel maps and unmaps memory in pages of this size. */
#define O2N_COMMIT_PAGE 0x1000u

/* Discard resident pages strictly inside one chunk. The caller owns these
   bytes and must exclude users and aliases. A later fill preserves the other
   pages. Returns zero on success, a nonzero result on refusal or unmap failure. */
uint32_t o2n_commit_drop_pages(O2nCommit *c, uint64_t addr, uint64_t size, O2nCommitMapFn unmap);

/* Lets o2n_commit_reclaim give back parts of chunks: holes must hold
   o2n_commit_bitmap_words(cap, shift) zeroed words. */
void o2n_commit_set_holes(O2nCommit *c, uint64_t *holes);

/* True if the chunk at addr is marked as having pages a reclaim unmapped. */
bool o2n_commit_has_holes(const O2nCommit *c, uint64_t addr);

/* Runs of at least min_pages all-zero pages in the mapped chunk at addr (any
   address in it), in order: cb(ctx, run address, run bytes). A page that
   cannot be read (a hole) ends a run. Returns the all-zero pages, or -1 if
   the chunk is not marked mapped. */
typedef void (*O2nCommitRunFn)(void *ctx, uint64_t addr, uint64_t size);
int32_t o2n_commit_zero_runs(const O2nCommit *c, uint64_t addr, uint32_t min_pages,
                             O2nAllZeroFn all_zero, O2nCommitRunFn cb, void *ctx);

/* Visits the mapped chunks of [base, base + limit), each at most once, from
   chunk index *cursor on (wrapping at the end), while fn returns true:
   fn(ctx, chunk address). *cursor becomes the index after the last chunk
   visited, so the next scan goes on from there. Returns the chunks visited. */
typedef bool (*O2nCommitChunkFn)(void *ctx, uint64_t addr);
uint64_t o2n_commit_scan(const O2nCommit *c, uint64_t *cursor, O2nCommitChunkFn fn, void *ctx);

/* The kernel calls of a reclaim. */
typedef struct {
    /* True if [addr, addr + size) lies in one block of plain heap memory:
       mapped, readable and writable, no attribute (not locked for IPC, not
       shared with a device). */
    bool (*plain)(uint64_t addr, uint64_t size);
    /* SetMemoryPermission: read-write if writable, else read-only. */
    uint32_t (*protect)(uint64_t addr, uint64_t size, bool writable);
    O2nCommitMapFn unmap;
    O2nAllZeroFn all_zero;
} O2nReclaimOps;

typedef enum {
    O2N_RECLAIM_DONE,     /* given back */
    O2N_RECLAIM_BUSY,     /* not plain memory, or it could not be made read-only */
    O2N_RECLAIM_NOT_ZERO, /* not all zero (writable again) */
    O2N_RECLAIM_FAILED,   /* the unmap failed (writable again) */
    O2N_RECLAIM_RESTORE_FAILED, /* backing remains, but the permission rollback failed */
} O2nReclaimResult;

/* Gives back [addr, addr + size), page aligned and inside one marked chunk,
   if it reads all zero: makes it read-only, reads it, and unmaps it. A whole
   chunk is marked unmapped (a later touch maps a fresh, zero one); part of a
   chunk marks it as having holes, which o2n_commit_range and the exception
   entry map again before use (MapPhysicalMemory maps only the unmapped
   pages of a range). A write while the range is read-only takes a
   permission fault, which the exception entry retries until the range is
   writable or unmapped. The caller keeps every other user of the range away:
   the game's threads paused and the memory their SVCs hold left out
   (src/runtime/reclaim.c). */
O2nReclaimResult o2n_commit_reclaim(O2nCommit *c, uint64_t addr, uint64_t size,
                                    const O2nReclaimOps *ops);

/* Turns blocks on (map: the whole block's map) or off (NULL). At boot, after
   the self-tests: they look at single chunks. */
void o2n_commit_blocks(O2nCommit *c, O2nCommitMapFn map);
/* Whether addr's block lies whole in [base, base + limit) with no chunk
   marked mapped. */
bool o2n_commit_block_free(const O2nCommit *c, uint64_t addr);
/* Maps addr's block whole, if it is free and nothing is in the way (blocks
   off, another block being mapped, a give-back in progress), and marks its
   chunks. ahead: all but addr's own chunk, which the caller marks (a map for
   a touch of that chunk). False: nothing was marked; the caller maps the
   chunk alone. Safe on any thread, concurrently with faults. */
bool o2n_commit_map_block(O2nCommit *c, uint64_t addr, bool ahead);
/* Whether chunk idx is in the block being mapped now: RAM compression, which
   has marked the chunk busy (and fenced) before it asks, leaves it alone, a
   zero fill writes to it, and a give-back of a range counts it as kept. */
bool o2n_commit_block_held(const O2nCommit *c, uint64_t idx);

/* Marks chunk idx mapped. Returns true if this call set it. */
bool o2n_commit_mark(O2nCommit *c, uint64_t idx);

/* Bytes mapped. */
uint64_t o2n_commit_bytes(const O2nCommit *c);

/* Unmaps every mapped chunk with unmap (the self-test's cleanup), clears the
   bitmap and the counters. Returns 0 or the first failed unmap's result. */
uint32_t o2n_commit_release(O2nCommit *c, O2nCommitMapFn unmap);

/* The n most frequent faulting pc and lr pairs since boot (the table and the
   retired pairs), most frequent first, into out. Returns how many were
   written. *other (if not NULL) gets the faults no pair holds. Not thread
   safe with respect to new faults: counts may move while it runs
   (diagnostics only). */
uint32_t o2n_commit_top_pcs(const O2nCommit *c, O2nCommitPc *out, uint32_t n, uint64_t *other);

/* The window since the last call: the n pairs with the most faults in it
   (count = faults in the window), most first, into out; *other gets the
   window's faults that no pair holds. Then starts a new window: pairs with
   no fault in this one move to the retired list, so the table has room for
   new ones. The exception entry may write the table meanwhile; a count can
   be lost or land on a cleared pair (diagnostics only). Supervisor only. */
uint32_t o2n_commit_window_pcs(O2nCommit *c, O2nCommitPc *out, uint32_t n, uint64_t *other);

#endif /* !__ASSEMBLER__ */
