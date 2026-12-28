/* Misaligned atomics.

   The rewrite (o2n/rewrite.h) turns the game's LSE atomics (LDADD, SWP, CAS
   and the rest) into load/store-exclusive loops for the Switch 1's ARMv8.0
   CPU. A game may also do atomics on addresses that are not aligned to their
   size, a reference count in a packed object for one. The Switch 2's CPU
   runs them (FEAT_LSE2 allows an LSE atomic, a load-acquire and a
   store-release anywhere within one aligned 16-byte block); here LDXR, LDAR
   and STLR refuse them with an alignment fault, and the game crashed.

   The exception entry (commit_asm.s) sends an alignment fault to
   o2n_misalign_fault. At an LDXR it runs the loop to the CBNZ after its STXR
   (or to where a CAS's failed compare branches) in C, on the entry's own
   stack, with ordinary loads and stores, then resumes after it; at an LDAR or
   STLR it does that one access. The kernel lets one thread at a time into a
   user exception, so these runs are atomic with each other; the address is
   misaligned every time, so no native exclusive loop touches it meanwhile.
   An access that crosses a 16-byte block (which the Switch 2 refuses too), a
   pair (CASP), or code that is not such a loop goes on to the crash report.
   Unmapped memory there goes back to the entry as a translation fault and
   read-only memory as a permission fault: the entry maps it (lazy memory, or
   a chunk given back) and resumes at the same instruction, which faults
   again, now on mapped memory. RAM compression takes chunks of the lazy heap
   from the game while it runs, so each side says what it does before it looks
   at the other: the entry writes the address (at), then reads the chunk's
   word (o2n/commit.h zrec) and treats a chunk in use there as not mapped; the
   compression marks the word busy, then leaves a chunk with that address in
   it alone (zram.c may_take). A thread inside an SDK critical section
   (o2n/pinfault.h) may call no QueryMemory, so its alignment faults go to the
   crash path.

   o2n_misalign_run is the loop's interpreter alone (no Switch code), for the
   test under qemu. */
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
#define O2N_MISALIGN_RUN_NOT_OURS 1    /* the instruction at pc is no LDXR, LDAR or STLR */
#define O2N_MISALIGN_RUN_CROSSES 2     /* the access crosses an aligned 16-byte block */
#define O2N_MISALIGN_RUN_UNKNOWN 3     /* an instruction the interpreter does not know */
#define O2N_MISALIGN_RUN_OTHER_STORE 4 /* the STXR's address or size is not the LDXR's */
#define O2N_MISALIGN_RUN_TOO_LONG 5    /* no end within the words it reads */

typedef struct {
    uint64_t at;         /* the address being asked about and accessed now, or 0: a reclaim
                            that has paused the game (reclaim.c) and RAM compression
                            (zram.c) leave its memory alone */
    uint64_t count;      /* atomics run */
    uint64_t first_pc;   /* the first one's LDXR, LDAR or STLR */
    uint64_t refused;    /* alignment faults sent on to the crash path */
    uint64_t refused_pc; /* the last of them */
    uint32_t refused_why; /* its o2n_misalign_run result (or 16: QueryMemory failed) */
} O2nMisalign;

extern O2nMisalign g_o2n_misalign;

/* Whether the entry is at work on an address in [addr, addr + size), which
   holds whole 16-byte blocks. */
static inline bool o2n_misalign_in(uint64_t addr, uint64_t size)
{
    const uint64_t at = __atomic_load_n(&g_o2n_misalign.at, __ATOMIC_SEQ_CST);
    return at && at - addr < size;
}

/* The address and size of insn's access, with x[0..30] the registers and
   x[31] sp, and whether it may store. False if insn is no LDXR, LDAXR, LDAR
   or STLR (pairs are not handled). */
bool o2n_misalign_target(uint32_t insn, const uint64_t *x, uint64_t *addr, unsigned *size,
                         bool *stores);

/* Runs the exclusive loop whose LDXR is at pc, or the LDAR or STLR there, on
   x[0..30], x[31] = sp and *nzcv (bits 31:28). On O2N_MISALIGN_RUN_OK, x,
   *nzcv and memory hold the state after it and *next the address to resume
   at; on any other result they are unchanged. */
int o2n_misalign_run(uint64_t pc, uint64_t *x, uint32_t *nzcv, uint64_t *next);

/* The exception entry's call (commit_asm.s): x[32] as above, frame the
   kernel's (ThreadExceptionFrameA64). Returns O2N_MISALIGN_*. General
   registers only, no locks, no logging. */
uint32_t o2n_misalign_fault(uint64_t *x, uint8_t *frame);

/* Boot self-test (diagnostics) on the launcher thread: an add on a misaligned
   address in the runtime's own memory, and one at unmapped + 0x31 (a lazy
   chunk not mapped yet, or 0 to skip it). Logs the results; false if one was
   wrong. If the entry does not run them the process stops here (the log says
   so). */
bool o2n_misalign_selftest(uint64_t unmapped);

/* One status line when there was any (final report and status lines). */
void o2n_misalign_log_status(void);

#endif
