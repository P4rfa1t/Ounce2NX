/* Misaligned atomics.

   The rewrite (o2n/rewrite.h) turns the game's LSE atomics (LDADD, SWP, CAS
   and the rest) into load/store-exclusive loops for the Switch 1's ARMv8.0
   CPU. A game may also do such atomics on addresses that are not aligned to
   their size: Zelda: Ocarina of Time's main+0x104e4c adds to the reference
   count of an object it keeps at offset 0xd1 of another, an odd address.
   The Switch 2's CPU runs them (FEAT_LSE2 allows an LSE atomic anywhere
   within one aligned 16-byte block); LDXR refuses them with an alignment
   fault, and the game crashed there.

   The exception entry (commit_asm.s) sends an alignment fault to
   o2n_misalign_fault, which runs the loop from the faulting LDXR to the CBNZ
   after its STXR (or to the CLREX a CAS's failed compare branches to) in C,
   on the entry's own stack, with ordinary loads and stores, then resumes
   after it. The kernel lets one thread at a time into a user exception, so
   these runs are atomic with each other; the address is misaligned every
   time, so no native exclusive loop touches it meanwhile. An access that
   crosses a 16-byte block (which the Switch 2 refuses too), or code that is
   not such a loop, goes on to the crash report as before. Unmapped memory
   there goes back to the entry as a translation fault and read-only memory
   as a permission fault: the entry maps it (lazy memory, or a chunk given
   back) and resumes at the LDXR, which faults again, now on mapped memory.
   A thread inside an SDK critical section (o2n/pinfault.h) may call no
   QueryMemory, so its alignment faults go to the crash path as before.

   o2n_misalign_run is the loop's interpreter alone (no Switch code), for the
   host test (tests/misalign_aarch64.c). */
#ifndef O2N_MISALIGN_H
#define O2N_MISALIGN_H

#include <stdbool.h>
#include <stdint.h>

/* o2n_misalign_fault's results, which the exception entry acts on. */
#define O2N_MISALIGN_DONE 0      /* run; the frame holds the state after the loop */
#define O2N_MISALIGN_UNMAPPED 1  /* the address is not mapped: a translation fault */
#define O2N_MISALIGN_READ_ONLY 2 /* mapped but not writable: a permission fault */
#define O2N_MISALIGN_REFUSED 3   /* not one of ours: the crash path */

/* o2n_misalign_run's results. */
#define O2N_MISALIGN_RUN_OK 0
#define O2N_MISALIGN_RUN_NOT_LDXR 1   /* the instruction at pc is no LDXR / LDAXR */
#define O2N_MISALIGN_RUN_CROSSES 2    /* the access crosses an aligned 16-byte block */
#define O2N_MISALIGN_RUN_UNKNOWN 3    /* an instruction the interpreter does not know */
#define O2N_MISALIGN_RUN_OTHER_STORE 4 /* the STXR's address or size is not the LDXR's */
#define O2N_MISALIGN_RUN_TOO_LONG 5   /* no end within the words it reads */

typedef struct {
    uint64_t count;      /* loops run */
    uint64_t first_pc;   /* the first one's LDXR */
    uint64_t refused;    /* alignment faults sent on to the crash path */
    uint64_t refused_pc; /* the last of them */
    uint32_t refused_why; /* its o2n_misalign_run result (or 16: QueryMemory failed) */
} O2nMisalign;

extern O2nMisalign g_o2n_misalign;

/* The address and size of the LDXR insn, with x[0..30] the registers and
   x[31] sp. False if insn is no LDXR / LDAXR (pairs are not handled). */
bool o2n_misalign_target(uint32_t insn, const uint64_t *x, uint64_t *addr, unsigned *size);

/* Runs the exclusive loop whose LDXR is at pc on x[0..30], x[31] = sp and
   *nzcv (bits 31:28). On O2N_MISALIGN_RUN_OK, x, *nzcv and memory hold the
   state after the loop and *next the address to resume at; on any other
   result x and *nzcv are unchanged (memory too, unless the loop's end was
   not where it should be after its store: then the store is done). */
int o2n_misalign_run(uint64_t pc, uint64_t *x, uint32_t *nzcv, uint64_t *next);

/* The exception entry's call (commit_asm.s): x[32] as above, frame the
   kernel's (ThreadExceptionFrameA64). Returns O2N_MISALIGN_*. General
   registers only, no locks, no logging. */
uint32_t o2n_misalign_fault(uint64_t *x, uint8_t *frame);

/* Boot self-test on the launcher thread: an add on a misaligned address in
   the runtime's own memory, and one at unmapped + 0x31 (a lazy chunk not
   mapped yet, or 0 to skip it). Logs the results; false if one was wrong. If
   the entry does not run them the process stops here (the log says so). */
bool o2n_misalign_selftest(uint64_t unmapped);

/* One status line when there was any (final report and status lines). */
void o2n_misalign_log_status(void);

#endif
