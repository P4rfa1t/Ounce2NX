/*
 * Lazy memory: the exception entry and its self-test. See o2n/commit.h.
 *
 * For a user exception the kernel enters the process entry point, and
 * libnx's crt0 branches to __libnx_exception_entry with x0 = the exception
 * type and x1 = the kernel's frame (ThreadExceptionFrameA64: x0..x8 at 0x00,
 * lr 0x48, sp 0x50, pc 0x58, pstate 0x60, afsr0/afsr1, esr 0x6c, far 0x70).
 * The link wraps that symbol (-Wl,--wrap), so this entry runs first:
 *
 *  - a data abort with a translation fault inside the lazy heap maps the
 *    chunk (svcMapPhysicalMemory) and calls svcReturnFromException(0). The
 *    kernel then resumes the faulting instruction with x0..x8, lr, sp, pc
 *    and pstate from the frame and every other register as it was at the
 *    svcReturnFromException (mesosphere: CallReturnFromException64 saves
 *    x12..x29, the SVC entry x9..x11 and x18; SIMD/FP state is restored in
 *    full while in a user exception);
 *  - a translation fault in a chunk already marked mapped maps the chunk
 *    again (pages a reclaim unmapped) and resumes, waiting before later
 *    retries; a permission fault inside the heap (a reclaim's read-only
 *    moment) is retried the same way;
 *  - a translation fault in a chunk the runtime gave back from a GPU-only
 *    pool (o2n/giveback.h, g_o2n_gb) maps that chunk again, clears its bit
 *    and resumes: the game's CPU should never touch such a pool, but if it
 *    does it gets fresh zero pages instead of a crash. Out of memory, it
 *    waits for a reclaim pass as the lazy heap does. While reclaims give
 *    back the game's own memory too (g_o2n_gb.own), a permission fault in
 *    that range (a reclaim's read-only moment) and a translation fault in a
 *    chunk whose bit is clear (mapped again by another thread meanwhile)
 *    are retried like the lazy heap's repeats;
 *  - an alignment fault on an atomic at an address the Switch 2 serves
 *    misaligned (an exclusive loop the rewrite made, a load-acquire or a
 *    store-release) is run in C and resumes after it (o2n/misalign.h, at 70);
 *  - a data abort at o2n_safe_all_zero's or o2n_safe_copy's load resumes at
 *    its fix-up, which returns -1 (diagnostics and RAM compression read
 *    memory the game owns: a buffer in an IPC request is NotMapped until the
 *    reply, and so is a MapMemory source, kern_k_page_table_base.cpp);
 *  - a data abort at o2n_safe_all_zero's load resumes at its fix-up, which
 *    returns -1 (diagnostics read memory the game owns: a buffer in an IPC
 *    request is NotMapped until the reply, kern_k_page_table_base.cpp);
 *  - a failed boot reclaim probe can return an error to its caller when
 *    the exception's thread, instruction and address match the armed access;
 *  - anything else goes to libnx's entry (__real___libnx_exception_entry)
 *    with x0, x1, x9..x30 and sp as the kernel left them, so crash reports
 *    are unchanged.
 *
 * An ordinary SVC return clears x8..x17 (mesosphere SvcHandler64; run 15's
 * self-test saw x9 come back 0), so x9..x17 are saved around the map. Only
 * x0..x8 are used (the frame holds them). The stack is the kernel's: 0x140
 * bytes in the process-local region (this entry uses up to 0x80, libnx's 0x90).
 * The kernel lets one thread at a time into a user exception
 * (KProcess::EnterUserException waits), so the shared frame and stack are
 * safe. No logging or blocking on a runtime lock. The give-back path
 * coordinates with the gate's map/unmap using a TLS owner token, and
 * returns from the exception before retrying if another thread owns it.
 */

#include "../../include/o2n/commit.h"
#define F_PSTATE 0x60
#define UNPIN_SLOTS 64
#define UNPIN_SLOT_SHIFT 10
#define UNPIN_SLOT (1 << UNPIN_SLOT_SHIFT)
#define UNPIN_STACK_SHIFT 13
#define UNPIN_EXCEPTION 0x68
#define UNPIN_FPCR 0xd0
#define UNPIN_FAULT_STATUS 0xe0
#define UNPIN_FAILURE 0xf0
#define UNPIN_SIMD 0x100
#define C_OOM_GEN   0x10c0
#define C_OOM_TRIES 0x10b4

#if UNPIN_SIMD + 32 * 16 > UNPIN_SLOT
#error SIMD state does not fit in the unpin slot
#endif
#define F_LR  0x48
#define F_PC  0x58
#define F_ESR 0x6c
#define F_FAR 0x70
#define MISALIGN_STACK 0x2000        /* o2n_misalign_fault's (o2n/misalign.h) */

#define C_BASE       0x00
#define C_LIMIT      0x08
#define C_BITMAP     0x10
#define C_SHIFT      0x18
#define C_ENABLED    0x1c
#define C_CHUNKS     0x20
#define C_FAULTS     0x28
#define C_REPEATS    0x30
#define C_FAIL_RC    0x38
#define C_FAIL_COUNT 0x3c
#define C_FAIL_ADDR  0x40
#define C_PC_OTHER   0x48
#define C_REP_FAR    0x50
#define C_REP_RUN    0x58
#define C_GAVE_UP    0x5c
#define C_PCS        0x60
#define C_OOM_WANT   0x860
#define C_OOM_WAITS  0x868
#define OOM_TRIES    400             /* O2N_COMMIT_OOM_TRIES */
#define RC_NOMEM     0xd001          /* O2N_COMMIT_RC_NOMEM; RC_LIMIT is 0x10801 */
#define REPEAT_FAST  8               /* resumed at once */
#define C_RESTORE_GAVE_UP O2N_COMMIT_RESTORE_GAVE_UP_OFFSET
#define C_RESTORE_FAR     O2N_COMMIT_RESTORE_FAR_OFFSET
#define PC_PROBES    4

/* O2nGiveback (o2n/giveback.h; offsets asserted there). */
#define GB_BASE   0x00
#define GB_SIZE   0x08
#define GB_BITS   0x10
#define GB_OUT    0x18
#define GB_TAKEN  0x30
#define GB_FAULTS 0x38
#define GB_OWN    0x40
#define GB_FAIL_ADDR 0x68
#define GB_FAIL_RC   0x70
#define GB_FRAGMENTS 0x74

    .macro load_state reg
    adrp    \reg, g_o2n_commit
    add     \reg, \reg, :lo12:g_o2n_commit
    .endm

    /* Configured waits own a private trampoline slot and release the
       kernel's shared exception slot before waiting. */
    .macro configured_wait aside
    load_state x4
    ldr     w6, [x4, #C_OOM_TRIES]
    cbnz    w6, \aside
    .endm

    /* Before any mapping SVC, check both the disable count and pin flag.
       A thread can have a nonzero count without being pinned. */
    .macro check_pin target=.Lpinned
    mrs     x5, tpidrro_el0
    ldr     w5, [x5, #0x100]
    cbnz    w5, \target
    .endm

    /* No reclaim pass can answer an OOM request before supervise(). */
    .macro reclaim_unavailable target
    adrp    x6, g_o2n_reclaim_supervised
    add     x6, x6, :lo12:g_o2n_reclaim_supervised
    ldar    w6, [x6]
    cbz     w6, \target
    .endm

    /* Publish a physical limit without overwriting other pending reasons.
       x4 is the commit state, x5..x7 scratch. */
    .macro post_map_wait
    add     x5, x4, #C_OOM_WANT
91: ldxr    w6, [x5]
    orr     w6, w6, #1             /* O2N_WAIT_MAP, preserve other reasons */
    stlxr   w7, w6, [x5]
    cbnz    w7, 91b
    .endm

    /* Wait up to 5 ms on oom_gen. A changed generation or signal counts
       towards the bounded attempt budget even when another thread took
       the freed memory. Clobbers x0..x3, x5..x7 and across SVCs x8..x17. */
    .macro oom_wait
    dmb     ish                     /* oom_waits counted before oom_gen is read (o2n_commit_oom_freed) */
    /* oom_gen before the signal: the supervisor, woken on this core at a
       higher priority, may give memory back before this thread waits. One
       thread at a time is in here, so one word keeps it across the SVC. */
    ldr     w2, [x4, #C_OOM_GEN]
    adrp    x5, g_o2n_oom_gen_seen
    str     w2, [x5, :lo12:g_o2n_oom_gen_seen]
    adrp    x5, g_o2n_oom_wake
    ldrb    w5, [x5, :lo12:g_o2n_oom_wake]
    cbz     w5, .Loom_nosig\@
    add     x0, x4, #C_OOM_WANT
    mov     w1, #0                  /* SignalType_Signal */
    mov     w2, #0
    mov     w3, #1                  /* the supervisor (boot.c supervise sleeps on oom_want) */
    svc     #0x35                   /* SignalToAddress: x1..x17 lost */
    load_state x4
.Loom_nosig\@:
    mov     x0, #C_OOM_GEN
    add     x0, x4, x0
    mov     w1, #2                  /* ArbitrationType_WaitIfEqual */
    adrp    x5, g_o2n_oom_gen_seen
    ldr     w2, [x5, :lo12:g_o2n_oom_gen_seen]
    /* The supervisor may have freed memory during SignalToAddress.
       A changed generation is the same InvalidState path as the SVC. */
    ldar    w6, [x0]
    cmp     w6, w2
    b.ne    .Loom_woken\@
    movz    x3, #0x4b40
    movk    x3, #0x4c, lsl #16      /* 5000000 ns */
    svc     #0x34                   /* WaitForAddress: clears x8..x17 */
    cbz     w0, .Loom_woken\@
    mov     w6, #0xfa01             /* InvalidState */
    cmp     w0, w6
    b.ne    .Loom_timed\@
.Loom_woken\@:
    /* Unrelated wakeups must not reset the per-page attempt bound. */
    adrp    x5, g_o2n_oom_woken
    add     x5, x5, :lo12:g_o2n_oom_woken
    atomic_inc x5
.Loom_timed\@:
    .endm

    /* *(u64 *)addr += 1, atomically. Clobbers x6, w7. */
    .macro atomic_inc addr
1:  ldxr    x6, [\addr]
    add     x6, x6, #1
    stxr    w7, x6, [\addr]
    cbnz    w7, 1b
    .endm

    /* The alias mapper is a general-register-only game-thread object.
       As for the restore path, switch off the short kernel stack. */
    .macro map_lazy_chunk
    adrp    x6, g_o2n_heap_delta
    ldr     x6, [x6, :lo12:g_o2n_heap_delta]
    cbnz    x6, .Lalias_map\@
    svc     #0x2C
    b       .Lmap_done\@
.Lalias_map\@:
    mov     x2, sp
    adrp    x3, g_o2n_fault_stack
    add     x3, x3, :lo12:g_o2n_fault_stack
    add     sp, x3, #4, lsl #12
    stp     x2, x18, [sp, #-32]!
    str     x30, [sp, #16]
    bl      o2n_lazy_map_owned
    ldr     x30, [sp, #16]
    ldp     x2, x18, [sp]
    mov     sp, x2
.Lmap_done\@:
    .endm

    .macro wait_gpu_first
    /* gpu_map_first (o2n/gpumap.h): while a waiting GPU map's window is
       open, the thread sleeps 1 ms at a time (each counted) and maps once
       it has closed: no try of the out-of-memory waits is spent on it. The
       arguments wait on the stack (an SVC may change x1..x17). */
.Lhm_hold\@:
    adrp    x6, g_o2n_gpu_first
    ldr     x6, [x6, :lo12:g_o2n_gpu_first]
    cbz     x6, .Lhm_go\@
    mrs     x7, cntpct_el0
    cmp     x7, x6
    b.hs    .Lhm_go\@
    adrp    x5, g_o2n_gpu_first_held
    add     x5, x5, :lo12:g_o2n_gpu_first_held
    atomic_inc x5
    stp     x0, x1, [sp, #-16]!
    movz    x0, #0x4240
    movk    x0, #0xf, lsl #16       /* 1000000 ns */
    svc     #0x0B                   /* SleepThread */
    ldp     x0, x1, [sp], #16
    /* Another thread may have committed this chunk during the hold.
       Retry through the exception wrapper if it is now marked, so a
       compressed chunk cannot be repaired as an ordinary zero hole. */
    load_state x4
    ldr     x8, [sp, #0x28]
    ldr     x5, [x4, #C_BITMAP]
    lsr     x6, x8, #6
    add     x5, x5, x6, lsl #3
    ldar    x5, [x5]
    lsr     x5, x5, x8
    tbz     x5, #0, .Lhm_hold\@
    ldp     x9, x10, [sp, #0x30]
    ldp     x11, x12, [sp, #0x40]
    ldp     x13, x14, [sp, #0x50]
    ldr     x15, [sp, #0x60]
    b       20f
.Lhm_go\@:
    .endm

    .macro unpin_simd op
    \op     q0, q1, [x4, #(UNPIN_SIMD + 0x0)]
    \op     q2, q3, [x4, #(UNPIN_SIMD + 0x20)]
    \op     q4, q5, [x4, #(UNPIN_SIMD + 0x40)]
    \op     q6, q7, [x4, #(UNPIN_SIMD + 0x60)]
    \op     q8, q9, [x4, #(UNPIN_SIMD + 0x80)]
    \op     q10, q11, [x4, #(UNPIN_SIMD + 0xa0)]
    \op     q12, q13, [x4, #(UNPIN_SIMD + 0xc0)]
    \op     q14, q15, [x4, #(UNPIN_SIMD + 0xe0)]
    \op     q16, q17, [x4, #(UNPIN_SIMD + 0x100)]
    \op     q18, q19, [x4, #(UNPIN_SIMD + 0x120)]
    \op     q20, q21, [x4, #(UNPIN_SIMD + 0x140)]
    \op     q22, q23, [x4, #(UNPIN_SIMD + 0x160)]
    \op     q24, q25, [x4, #(UNPIN_SIMD + 0x180)]
    \op     q26, q27, [x4, #(UNPIN_SIMD + 0x1a0)]
    \op     q28, q29, [x4, #(UNPIN_SIMD + 0x1c0)]
    \op     q30, q31, [x4, #(UNPIN_SIMD + 0x1e0)]
    .endm

    .section .text.o2n_commit_entry, "ax", %progbits
    .global __wrap___libnx_exception_entry
    .type   __wrap___libnx_exception_entry, %function
    .balign 4
__wrap___libnx_exception_entry:
    cbz     x1, 90f
    /* The trampoline traps back with the original frame in its TLS slot. */
    ldr     x5, [x1, #F_PC]
    adr     x6, o2n_unpin_trap
    cmp     x5, x6
    b.ne    60f
    mrs     x6, tpidrro_el0
    adrp    x4, g_o2n_unpin_slots
    add     x4, x4, :lo12:g_o2n_unpin_slots
    mov     w5, #UNPIN_SLOTS
65: ldr     x7, [x4]
    cmp     x7, x6
    b.eq    66f
    add     x4, x4, #UNPIN_SLOT
    subs    w5, w5, #1
    b.ne    65b
    b       99f
66: ldr     w2, [x6, #0x100]        /* the count, and at 0x102 the interrupt flag */
    cbz     w2, 67f
    lsr     w3, w2, #16
    cbnz    w3, 67f
    /* The count is set and this trap did not pin the thread: another one is
       pinned on this core. ReturnFromException needs a count of 0, and the
       thread one that is set: it waits outside and traps again. */
    strh    wzr, [x6, #0x100]
    strh    w2, [x4, #0xc8]
    adr     x2, o2n_unpin_again
    str     x2, [x1, #F_PC]
    mov     w0, #0
    svc     #0x28                   /* ReturnFromException(0) */
    brk     #0
67: ldp     x2, x3, [x4, #0x08]     /* x0..x8, lr, sp, pc back into the frame */
    stp     x2, x3, [x1, #0x00]
    ldp     x2, x3, [x4, #0x18]
    stp     x2, x3, [x1, #0x10]
    ldp     x2, x3, [x4, #0x28]
    stp     x2, x3, [x1, #0x20]
    ldp     x2, x3, [x4, #0x38]
    stp     x2, x3, [x1, #0x30]
    ldp     x2, x3, [x4, #0x48]
    stp     x2, x3, [x1, #0x40]
    ldp     x2, x3, [x4, #0x58]
    stp     x2, x3, [x1, #0x50]
    ldp     x2, x3, [x4, #UNPIN_FAULT_STATUS]
    stp     x2, x3, [x1, #F_PSTATE] /* include AFSR0/1 and ESR for a terminal fault */
    ldr     x2, [x4, #0xb8]
    str     x2, [x1, #F_FAR]
    ldp     x9, x10, [x4, #0x70]    /* the kernel keeps x9..x17 as they are now */
    ldp     x11, x12, [x4, #0x80]
    ldp     x13, x14, [x4, #0x90]
    ldp     x15, x16, [x4, #0xa0]
    ldr     x17, [x4, #0xb0]
    /* Restore inside the second exception, after the ordinary SVCs on
       the trampoline have finished. Keep the slot owned until then. */
    ldp     x2, x3, [x4, #UNPIN_FPCR]
    msr     fpcr, x2
    msr     fpsr, x3
    unpin_simd ldp
    ldr     w8, [x4, #UNPIN_FAILURE]
    ldr     x0, [x4, #UNPIN_EXCEPTION]
    stlr    xzr, [x4]
    cbnz    w8, .Lunpin_failed
    mov     w0, #0
    svc     #0x28                   /* ReturnFromException(0) */
    brk     #0
.Lunpin_failed:
    /* Report the original access without re-entering the map path. */
    ldr     x30, [x1, #F_LR]
    b       .Lprobe_fault
60: ldr     w2, [x1, #F_ESR]
    lsr     w3, w2, #26
    cmp     w3, #0x24               /* data abort from EL0 */
    b.ne    90f
    ldr     x5, [x1, #F_PC]
    adr     x6, o2n_safe_copy_fix
    adr     x7, o2n_safe_copy_load
    cmp     x5, x7
    b.eq    1f
    adr     x6, o2n_safe_all_zero_fix
    adr     x7, o2n_safe_all_zero_load
    cmp     x5, x7
    b.ne    2f
1:  str     x6, [x1, #F_PC]         /* the kernel takes the frame's pc back */
    mov     w0, #0
    svc     #0x28                   /* ReturnFromException(0) */
    brk     #0
2:  mrs     x5, tpidrro_el0
    ldrh    w5, [x5, #0x100]        /* the SDK's disable counter (o2n/pinfault.h) */
    cbnz    w5, 71f
    and     w3, w2, #0x3f
    cmp     w3, #0x21               /* alignment fault: a misaligned atomic (at 70) */
    b.eq    70f
71: and     w3, w2, #0x3c           /* DFSC[5:2] == 0b0001: translation fault, any level */
    cmp     w3, #0x04
    b.eq    3f
    cmp     w3, #0x0c               /* 0b0011: permission fault, any level */
    b.ne    90f

    /* A permission fault inside the lazy heap: a reclaim (o2n_commit_reclaim)
       has the page read-only while it checks that it is all zero, which
       takes microseconds; then the page is writable again or unmapped (the
       retry then maps a fresh one). Retried like a repeat below, so a write
       to memory that stays read-only still reaches the crash path, about
       half a second later. */
    load_state x4
    ldr     w3, [x4, #C_ENABLED]
    cbz     w3, 90f
    ldr     x2, [x1, #F_FAR]
    ldr     x3, [x4, #C_BASE]
    ldr     x5, [x4, #C_LIMIT]
    sub     x6, x2, x3
    cmp     x6, x5
    b.hs    90f
    b       4f

3:  load_state x4
    ldr     w3, [x4, #C_ENABLED]
    cbz     w3, 90f
    ldr     x2, [x1, #F_FAR]
    ldr     x3, [x4, #C_BASE]
    ldr     x5, [x4, #C_LIMIT]
    sub     x6, x2, x3
    cmp     x6, x5
    b.hs    90f                     /* outside [base, base + limit) */
    adrp    x5, g_o2n_aside_probe
    ldr     x5, [x5, :lo12:g_o2n_aside_probe]
    cmp     x5, x2
    b.eq    .Lprobe_aside
    check_pin
    ldr     w7, [x4, #C_SHIFT]
    lsr     x8, x6, x7              /* chunk index */

    /* Already marked mapped: another thread mapped it while this one waited
       to enter, or the kernel has the page unmapped for a moment: a cache
       attribute change maps the range invalid while it flushes
       (kern_k_page_table.cpp ChangePermissions with refresh; GPU blocks over
       CPU-uncached pools), and a buffer in an IPC request is NotMapped until
       the reply. Resume at once a few times, then wait (QueryMemory takes
       the page table lock such a change holds; then 1 ms) before each
       retry, and give up after about half a second for one address. */
    ldr     x5, [x4, #C_BITMAP]
    lsr     x6, x8, #6
    ldr     x5, [x5, x6, lsl #3]
    lsr     x5, x5, x8
    tbz     x5, #0, 10f

    /* Marked mapped, but a reclaim may have unmapped pages in it (a hole):
       MapPhysicalMemory maps only the unmapped pages of the chunk and does
       nothing when there are none (kern_k_page_table_base.cpp counts every
       block that is not free as mapped). Its result is not checked: if the
       page stays unmapped the retries below end in the crash path. */
    lsl     x6, x8, x7
    add     x6, x3, x6              /* chunk address */
    mov     x5, #1
    lsl     x5, x5, x7              /* chunk size */
    sub     sp, sp, #0x80           /* x0 (the exception type, for the crash path), x1, x2,
                                       x9..x17, the chunk, its size, failed maps so far */
    stp     x0, x1, [sp, #0x00]
    stp     x2, x9, [sp, #0x10]
    stp     x10, x11, [sp, #0x20]
    stp     x12, x13, [sp, #0x30]
    stp     x14, x15, [sp, #0x40]
    stp     x16, x17, [sp, #0x50]
    stp     x6, x5, [sp, #0x60]
    str     xzr, [sp, #0x70]
17: ldp     x0, x1, [sp, #0x60]
    map_lazy_chunk
    cmp     w0, #0x3ff
    b.eq    19f
    cbz     w0, 19f
    reclaim_unavailable 34f
    /* Out of memory (as at 30 below; a page given back by a reclaim and
       written again lands here): ask for a reclaim pass, wait 5 ms and map
       again, up to O2N_COMMIT_RESTORE_TRIES times. Then record it and go to the crash
       path at once (the repeats below would wait again for every retry). */
    mov     w6, #0x0801
    movk    w6, #0x1, lsl #16       /* RC_LIMIT */
    cmp     w0, w6
    b.eq    18f
    mov     w6, #RC_NOMEM
    cmp     w0, w6
    b.ne    19f
18: configured_wait .Lhole_aside
    ldr     x6, [sp, #0x70]
    cmp     x6, #O2N_COMMIT_RESTORE_TRIES
    b.hs    34f
    add     x6, x6, #1
    str     x6, [sp, #0x70]
    load_state x4
    post_map_wait
    add     x5, x4, #C_OOM_WAITS
    atomic_inc x5
    oom_wait
    b       17b
34: load_state x4
    ldr     w6, [x4, #C_FAIL_RC]
    cbnz    w6, 35f
    str     w0, [x4, #C_FAIL_RC]
    ldr     x6, [sp, #0x60]
    str     x6, [x4, #C_FAIL_ADDR]
35: ldr     w6, [x4, #C_FAIL_COUNT]
    add     w6, w6, #1
    str     w6, [x4, #C_FAIL_COUNT]
    mov     w6, #1                  /* restored below, then to the crash path */
    b       36f
.Lhole_aside:
    mov     w6, #2
    b       36f
19: mov     w6, #0
36: mov     w8, w0                  /* map result for the boot probe */
    ldp     x0, x1, [sp, #0x00]     /* the SVC return cleared x8..x17 */
    ldp     x2, x9, [sp, #0x10]
    ldp     x10, x11, [sp, #0x20]
    ldp     x12, x13, [sp, #0x30]
    ldp     x14, x15, [sp, #0x40]
    ldp     x16, x17, [sp, #0x50]
    add     sp, sp, #0x80
    cbz     w6, 37f
    cmp     w6, #2
    b.eq    .Lwait
    reclaim_unavailable .Lprobe_fault
    b       90f
37:
    load_state x4

4:  mov     w7, #O2N_COMMIT_REPEAT_MAX
.Lcount_repeat:
    ldr     x5, [x4, #C_REP_FAR]
    cmp     x5, x2
    b.eq    5f
    str     x2, [x4, #C_REP_FAR]
    str     wzr, [x4, #C_REP_RUN]
5:  ldr     w5, [x4, #C_REP_RUN]
    add     w5, w5, #1
    str     w5, [x4, #C_REP_RUN]
    cmp     w5, w7
    b.hi    6f
    mov     w8, w5
    add     x5, x4, #C_REPEATS
    atomic_inc x5
    mrs     x5, tpidrro_el0
    ldr     w5, [x5, #0x100]
    cbnz    w5, .Lrepeat
    cmp     w8, #REPEAT_FAST
    b.ls    7f
    ldr     w5, [x4, #C_OOM_TRIES]
    cbnz    w5, .Lrepeat
    sub     sp, sp, #0x80           /* x9..x17 (an SVC return clears x8..x17), MemoryInfo */
    stp     x9, x10, [sp, #0x00]
    stp     x11, x12, [sp, #0x10]
    stp     x13, x14, [sp, #0x20]
    stp     x15, x16, [sp, #0x30]
    str     x17, [sp, #0x40]
    add     x0, sp, #0x50           /* MemoryInfo (0x28 bytes); x2 = the address */
    svc     #0x06                   /* QueryMemory: waits for the page table lock */
    movz    x0, #0x4240
    movk    x0, #0xf, lsl #16       /* 1000000 ns */
    svc     #0x0B                   /* SleepThread */
    ldp     x9, x10, [sp, #0x00]
    ldp     x11, x12, [sp, #0x10]
    ldp     x13, x14, [sp, #0x20]
    ldp     x15, x16, [sp, #0x30]
    ldr     x17, [sp, #0x40]
    add     sp, sp, #0x80
7:  mov     w0, #0
    svc     #0x28                   /* ReturnFromException(0): resume */
    brk     #0
6:  cmp     w7, #O2N_COMMIT_REPEAT_MAX
    b.eq    .Lmapped_failed
    ldr     w5, [x4, #C_RESTORE_GAVE_UP]
    add     w5, w5, #1
    str     w5, [x4, #C_RESTORE_GAVE_UP]
    str     x2, [x4, #C_RESTORE_FAR]
    b       99f
.Lmapped_failed:
    ldr     w5, [x4, #C_GAVE_UP]
    add     w5, w5, #1
    str     w5, [x4, #C_GAVE_UP]
    b       99f

10: lsl     x6, x8, x7
    add     x2, x3, x6              /* chunk address */
    mov     x3, #1
    lsl     x3, x3, x7              /* chunk size */
    stp     x0, x1, [sp, #-0x70]!
    stp     x16, x17, [sp, #0x10]
    stp     x2, x8, [sp, #0x20]
    stp     x9, x10, [sp, #0x30]
    stp     x11, x12, [sp, #0x40]
    stp     x13, x14, [sp, #0x50]
    stp     x15, xzr, [sp, #0x60]   /* 0x68: failed maps of this fault so far */
    mov     x0, x2
    mov     x1, x3
16: wait_gpu_first
    map_lazy_chunk
    ldp     x9, x10, [sp, #0x30]    /* the SVC return cleared x8..x17 */
    ldp     x11, x12, [sp, #0x40]
    ldp     x13, x14, [sp, #0x50]
    ldr     x15, [sp, #0x60]
    ldp     x2, x8, [sp, #0x20]
    load_state x4
    cmp     w0, #0x3ff
    b.eq    7b
    cbnz    w0, 30f

    /* Mark it: bitmap[idx / 64] |= 1 << (idx % 64). */
    ldr     x5, [x4, #C_BITMAP]
    lsr     x6, x8, #6
    add     x5, x5, x6, lsl #3
    and     x6, x8, #63
    mov     x3, #1
    lsl     x3, x3, x6
11: ldaxr   x6, [x5]
    orr     x7, x6, x3
    stlxr   w1, x7, [x5]
    cbnz    w1, 11b
    tst     x6, x3
    b.ne    20f                     /* set meanwhile by o2n_commit_range */
    add     x5, x4, #C_CHUNKS
    atomic_inc x5
    add     x5, x4, #C_FAULTS
    atomic_inc x5

    /* Count the faulting pc and lr pair: a small open-addressed table of
       32-byte entries {pc, count, lr, seen} (diagnostics). x0 is restored
       from the stack below. */
    ldr     x1, [sp, #8]            /* the frame */
    ldr     x2, [x1, #F_PC]
    ldr     x0, [x1, #F_LR]
    eor     x3, x2, x0
    ubfx    x3, x3, #2, #6
    mov     w8, #PC_PROBES
12: add     x5, x4, #C_PCS
    add     x5, x5, x3, lsl #5
    ldr     x7, [x5]
    cbz     x7, 13f
    cmp     x7, x2
    b.ne    15f
    ldr     x7, [x5, #16]
    cmp     x7, x0
    b.eq    14f
15: add     x3, x3, #1
    and     x3, x3, #63
    subs    w8, w8, #1
    b.ne    12b
    add     x5, x4, #C_PC_OTHER
    atomic_inc x5
    b       20f
13: str     x0, [x5, #16]           /* lr first: a pair is matched by its pc */
    str     x2, [x5]
14: add     x5, x5, #8
    atomic_inc x5

20: str     xzr, [x4, #C_REP_FAR]
    ldp     x16, x17, [sp, #0x10]
    ldp     x0, x1, [sp], #0x70
    mov     w0, #0
    svc     #0x28                   /* ReturnFromException(0): resume */
    brk     #0

    /* The map failed (w0). Out of memory (LimitReached or OutOfMemory, see
       o2n_commit_rc_waits): ask the supervisor for a reclaim pass
       (oom_want), wait 5 ms and try again, up to OOM_TRIES times (2 s).
       Other faulting threads wait to enter meanwhile; the supervisor's
       prescan reads only what QueryMemory shows readable, so it never
       waits here (reclaim.c). Then, or for any other result, record it and
       let the crash path report it. */
30: reclaim_unavailable 33f
    mov     w6, #0x0801
    movk    w6, #0x1, lsl #16       /* RC_LIMIT */
    cmp     w0, w6
    b.eq    32f
    mov     w6, #RC_NOMEM
    cmp     w0, w6
    b.ne    33f
32: configured_wait .Llazy_aside
    ldr     x6, [sp, #0x68]
    cmp     x6, #OOM_TRIES
    b.hs    33f
    add     x6, x6, #1
    str     x6, [sp, #0x68]
    post_map_wait
    add     x5, x4, #C_OOM_WAITS
    atomic_inc x5
    oom_wait
    ldp     x2, x8, [sp, #0x20]
    load_state x4
    ldr     w7, [x4, #C_SHIFT]
    mov     x1, #1
    lsl     x1, x1, x7              /* chunk size */
    mov     x0, x2
    b       16b
.Llazy_aside:
    ldp     x16, x17, [sp, #0x10]
    ldp     x0, x1, [sp], #0x70
    b       .Lwait
33: ldr     w6, [x4, #C_FAIL_RC]
    cbnz    w6, 31f
    str     w0, [x4, #C_FAIL_RC]
    str     x2, [x4, #C_FAIL_ADDR]
31: ldr     w6, [x4, #C_FAIL_COUNT]
    add     w6, w6, #1
    str     w6, [x4, #C_FAIL_COUNT]
    mov     w8, w0
    ldp     x16, x17, [sp, #0x10]
    ldp     x0, x1, [sp], #0x70
    reclaim_unavailable .Lprobe_fault

    /* Not lazy memory's. A fault in the range the give-back covers
       (o2n/giveback.h): a translation fault in a chunk given back maps it
       again (64 KiB), clears its bit and resumes; out of memory, it asks for
       a reclaim pass and waits 5 ms between maps, up to O2N_COMMIT_RESTORE_TRIES times.
       With `own` set, a permission fault there and a translation fault in a
       chunk whose bit is clear go to the repeats above (x4 the lazy state,
       x2 the address), which resume until the access goes through and give
       up after O2N_COMMIT_RESTORE_MAX retries. Anything else goes to
       the crash path, with x0, x1, x9..x30 and sp as the kernel left them. */
90: cbz     x1, 99f
    ldr     w2, [x1, #F_ESR]
    lsr     w3, w2, #26
    cmp     w3, #0x24               /* data abort from EL0 */
    b.ne    99f
    and     w3, w2, #0x3c           /* DFSC[5:2]: 0b0001 translation, 0b0011 permission */
    adrp    x4, g_o2n_gb
    add     x4, x4, :lo12:g_o2n_gb
    add     x5, x4, #GB_BITS
    ldar    x5, [x5]
    cbz     x5, 99f
    ldr     x2, [x1, #F_FAR]
    ldr     x6, [x4, #GB_BASE]
    ldr     x7, [x4, #GB_SIZE]
    sub     x6, x2, x6
    cmp     x6, x7
    b.hs    99f
    lsr     x8, x6, #16             /* chunk index (O2N_GB_SHIFT) */
    cmp     w3, #0x04
    b.eq    91f
    cmp     w3, #0x0c
    b.ne    99f
    ldr     w6, [x4, #GB_OWN]       /* a permission fault: a reclaim's read-only moment */
    cbz     w6, 99f
    b       .Lgb_repeat
91: lsr     x6, x8, #6
    ldr     x6, [x5, x6, lsl #3]
    lsr     x6, x6, x8
    tbnz    x6, #0, 92f
    ldr     w6, [x4, #GB_FRAGMENTS]
    cbnz    w6, 92f                 /* C checks the exact page under the owner */
    ldr     w6, [x4, #GB_OWN]       /* bit clear: mapped again meanwhile, or a fault of its own */
    cbz     w6, 99f
    b       .Lgb_repeat
92: check_pin .Lrestore_pinned
    and     x2, x2, #0xffffffffffff0000
    sub     sp, sp, #0x80           /* saved registers, chunk/index, waits and lock ownership */
    stp     x0, x1, [sp, #0x00]
    stp     x9, x10, [sp, #0x10]
    stp     x11, x12, [sp, #0x20]
    stp     x13, x14, [sp, #0x30]
    stp     x15, x16, [sp, #0x40]
    stp     x17, x8, [sp, #0x50]
    stp     x2, xzr, [sp, #0x60]
93: adrp    x4, g_o2n_phys_owner
    add     x4, x4, :lo12:g_o2n_phys_owner
    stp     x4, xzr, [sp, #0x70]
    mrs     x3, tpidrro_el0
    /* A fault while the owner grows its own stack can finish under its lock.
       For a different owner, return from the exception before trying again:
       the kernel admits only one faulting thread at a time. */
    ldaxr   x6, [x4]
    cmp     x6, x3
    b.eq    97f
    cbnz    x6, 96f
    stxr    w7, x3, [x4]
    cbnz    w7, 93b
    str     x3, [sp, #0x78]
97: clrex
    adrp    x4, g_o2n_gb
    add     x4, x4, :lo12:g_o2n_gb
    ldr     x8, [sp, #0x58]
    ldr     x5, [x4, #GB_BITS]
    /* Reload the bit under the lock: an explicit unmap may have removed it. */
    lsr     x6, x8, #6
    ldr     x6, [x5, x6, lsl #3]
    lsr     x6, x6, x8
    tbnz    x6, #0, .Lgb_map
    ldr     w6, [x4, #GB_FRAGMENTS]
    cbz     w6, .Lgb_retry
.Lgb_map:
    ldr     x0, [sp, #0x08]
    ldr     x0, [x0, #F_FAR]       /* retain the page offset for sparse maps */
    /* Kernel stack has only 0x140 bytes. One exception at a time owns
       this private stack. Preserve the platform register and entry LR. */
    mov     x2, sp
    adrp    x3, g_o2n_fault_stack
    add     x3, x3, :lo12:g_o2n_fault_stack
    add     sp, x3, #4, lsl #12
    stp     x2, x18, [sp, #-32]!
    str     x30, [sp, #16]
    bl      o2n_zram_fault
    ldr     x30, [sp, #16]
    ldp     x2, x18, [sp]
    mov     sp, x2
    cmn     w0, #1
    b.eq    .Lgb_retry              /* no deferred page at FAR */
    cbz     w0, 95f
    ldp     x5, x6, [sp, #0x70]
    cbz     x6, 98f
    stlr    xzr, [x5]
    str     xzr, [sp, #0x78]        /* 44 must not unlock a subsequent owner */
98: reclaim_unavailable 100f
    mov     w6, #0x0801
    movk    w6, #0x1, lsl #16       /* RC_LIMIT */
    cmp     w0, w6
    b.eq    94f
    mov     w6, #RC_NOMEM
    cmp     w0, w6
    b.ne    100f
94: configured_wait .Lgb_aside
    ldr     x6, [sp, #0x68]
    cmp     x6, #O2N_COMMIT_RESTORE_TRIES
    b.hs    .Lgb_exhausted
    add     x6, x6, #1
    str     x6, [sp, #0x68]
    load_state x4
    /* o2n_zram_fault already posted the exact reason. */
    add     x5, x4, #C_OOM_WAITS
    atomic_inc x5
    oom_wait
    b       93b
95: adrp    x4, g_o2n_gb
    add     x4, x4, :lo12:g_o2n_gb
    ldr     x8, [sp, #0x58]
    ldr     x5, [x4, #GB_BITS]
    lsr     x6, x8, #6
    add     x5, x5, x6, lsl #3
    and     x6, x8, #63
    mov     x3, #1
    lsl     x3, x3, x6
41: ldaxr   x6, [x5]                /* bits[idx / 64] &= ~(1 << (idx % 64)) */
    bic     x7, x6, x3
    stlxr   w2, x7, [x5]
    cbnz    w2, 41b
    tst     x6, x3
    b.eq    43f                     /* cleared meanwhile: counted there */
    add     x5, x4, #GB_OUT
42: ldxr    x6, [x5]
    mov     x7, #0x10000
    cmp     x6, x7
    csel    x7, x7, x6, hs
    sub     x6, x6, x7
    stxr    w2, x6, [x5]
    cbnz    w2, 42b
    add     x5, x4, #GB_TAKEN
46: ldxr    x6, [x5]
    add     x6, x6, #0x10000
    stxr    w2, x6, [x5]
    cbnz    w2, 46b
    add     x5, x4, #GB_FAULTS
    atomic_inc x5
43: mov     w8, #0                  /* success */
    b       44f
96: clrex
    configured_wait .Lgb_aside
.Lgb_retry:
    mov     w8, #1                  /* retry the access with the exception released */
    b       44f
.Lgb_aside:
    mov     w8, #O2N_COMMIT_ASIDE
44: ldp     x5, x6, [sp, #0x70]
    cbz     x6, 45f
    stlr    xzr, [x5]
45: ldp     x9, x10, [sp, #0x10]
    ldp     x11, x12, [sp, #0x20]
    ldp     x13, x14, [sp, #0x30]
    ldp     x15, x16, [sp, #0x40]
    ldr     x17, [sp, #0x50]
    ldp     x0, x1, [sp], #0x80
    cbz     w8, 7b
    mov     w6, #O2N_COMMIT_ASIDE
    cmp     w8, w6
    b.eq    .Lwait
    ldr     x2, [x1, #F_FAR]
.Lgb_repeat:
    load_state x4
    mov     w7, #O2N_COMMIT_RESTORE_MAX
    b       .Lcount_repeat
.Lgb_exhausted:
    load_state x4
    ldr     w5, [x4, #C_RESTORE_GAVE_UP]
    add     w5, w5, #1
    str     w5, [x4, #C_RESTORE_GAVE_UP]
    ldr     x5, [sp, #0x08]
    ldr     x5, [x5, #F_FAR]
    str     x5, [x4, #C_RESTORE_FAR]
100: adrp    x4, g_o2n_gb
    add     x4, x4, :lo12:g_o2n_gb
    ldr     x2, [sp, #0x60]
    str     x2, [x4, #GB_FAIL_ADDR]
    str     w0, [x4, #GB_FAIL_RC]
    ldp     x9, x10, [sp, #0x10]
    ldp     x11, x12, [sp, #0x20]
    ldp     x13, x14, [sp, #0x30]
    ldp     x15, x16, [sp, #0x40]
    ldr     x17, [sp, #0x50]
    ldp     x0, x1, [sp], #0x80
    b       .Lprobe_fault

    /* An alignment fault (o2n/misalign.h): an atomic at an address the
       Switch 2 serves misaligned. o2n_misalign_fault runs it in C on its own
       stack (one thread at a time is in a user exception), from every
       register: x0..x8, lr and sp from the frame, x9..x29 as they are now
       (registers[32] at sp; x0, x1, the kernel's sp and x30 after it). The
       kernel keeps x9..x29 as they are at ReturnFromException, so they are
       loaded from the array first; the C code wrote x0..x8, lr, pc and NZCV
       into the frame. Not mapped or not writable: on as a translation or
       permission fault (ESR's DFSC rewritten in the frame), which maps it
       and resumes at the same instruction; anything else to the crash
       path. */
70: mov     x5, sp
    adrp    x6, o2n_misalign_stack + MISALIGN_STACK
    add     x6, x6, :lo12:o2n_misalign_stack + MISALIGN_STACK
    mov     sp, x6
    sub     sp, sp, #0x120
    ldp     x2, x3, [x1, #0x00]
    stp     x2, x3, [sp, #0x00]
    ldp     x2, x3, [x1, #0x10]
    stp     x2, x3, [sp, #0x10]
    ldp     x2, x3, [x1, #0x20]
    stp     x2, x3, [sp, #0x20]
    ldp     x2, x3, [x1, #0x30]
    stp     x2, x3, [sp, #0x30]
    ldr     x2, [x1, #0x40]
    stp     x2, x9, [sp, #0x40]
    stp     x10, x11, [sp, #0x50]
    stp     x12, x13, [sp, #0x60]
    stp     x14, x15, [sp, #0x70]
    stp     x16, x17, [sp, #0x80]
    stp     x18, x19, [sp, #0x90]
    stp     x20, x21, [sp, #0xa0]
    stp     x22, x23, [sp, #0xb0]
    stp     x24, x25, [sp, #0xc0]
    stp     x26, x27, [sp, #0xd0]
    stp     x28, x29, [sp, #0xe0]
    ldp     x2, x3, [x1, #F_LR]     /* lr and sp: registers 30 and 31 */
    stp     x2, x3, [sp, #0xf0]
    stp     x0, x1, [sp, #0x100]
    stp     x5, x30, [sp, #0x110]
    mov     x0, sp
    bl      o2n_misalign_fault      /* (registers, frame): x1 is the frame */
    mov     w6, w0
    ldp     x0, x1, [sp, #0x100]
    ldr     x9, [sp, #0x48]
    ldp     x10, x11, [sp, #0x50]
    ldp     x12, x13, [sp, #0x60]
    ldp     x14, x15, [sp, #0x70]
    ldp     x16, x17, [sp, #0x80]
    ldp     x18, x19, [sp, #0x90]
    ldp     x20, x21, [sp, #0xa0]
    ldp     x22, x23, [sp, #0xb0]
    ldp     x24, x25, [sp, #0xc0]
    ldp     x26, x27, [sp, #0xd0]
    ldp     x28, x29, [sp, #0xe0]
    ldp     x5, x30, [sp, #0x110]
    mov     sp, x5
    cbnz    w6, 72f
    mov     w0, #0
    svc     #0x28                   /* ReturnFromException(0): resume after the loop */
    brk     #0
72: ldr     w2, [x1, #F_ESR]
    cmp     w6, #1                  /* O2N_MISALIGN_UNMAPPED */
    b.eq    73f
    cmp     w6, #2                  /* O2N_MISALIGN_READ_ONLY */
    b.ne    99f
    and     w2, w2, #0xffffffc0
    orr     w2, w2, #0x0f           /* permission fault, level 3 */
    b       74f
73: and     w2, w2, #0xffffffc0
    orr     w2, w2, #0x07           /* translation fault, level 3 */
74: str     w2, [x1, #F_ESR]
    b       71b

99: mov     w8, #-1                 /* exhausted retries or no remapping path */
.Lprobe_fault:
    cbz     x1, .Lcrash
    /* On the terminal error path the original exception stack is back.
       Preserve its entry registers across the leaf matcher. */
    stp     x0, x1, [sp, #-0x70]!
    stp     x9, x10, [sp, #0x10]
    stp     x11, x12, [sp, #0x20]
    stp     x13, x14, [sp, #0x30]
    stp     x15, x16, [sp, #0x40]
    stp     x17, x18, [sp, #0x50]
    str     x30, [sp, #0x60]
    ldr     x0, [x1, #F_PC]
    ldr     w3, [x1, #F_ESR]
    ldr     x2, [x1, #F_FAR]
    mov     x1, x0
    mrs     x0, tpidrro_el0
    mov     w4, w8
    bl      o2n_reclaim_probe_fixup
    mov     w8, w0
    ldp     x9, x10, [sp, #0x10]
    ldp     x11, x12, [sp, #0x20]
    ldp     x13, x14, [sp, #0x30]
    ldp     x15, x16, [sp, #0x40]
    ldp     x17, x18, [sp, #0x50]
    ldr     x30, [sp, #0x60]
    ldp     x0, x1, [sp], #0x70
    cbz     w8, .Lcrash
    str     x8, [x1]                /* the probe function's return value */
    adr     x2, .Lprobe_return
    str     x2, [x1, #F_PC]
    b       7b
.Lcrash:
    /* The crash path. libnx's entry leaves the user exception
       (svcReturnFromException) before its handler runs, and the handler
       runs on one exception stack with one register dump for every thread,
       so a second thread faulting meanwhile would write over the first
       one's report. The first thread to get here owns the report
       (g_o2n_crash_owner = its TLS pointer, which is per thread) and goes on
       to libnx's entry. If it faults again in its handler it goes on too.
       Any other thread is counted (g_o2n_crash_parked) and resumed in a
       sleep loop on its own stack, which also leaves the user exception, so
       faults of other threads (lazy memory) are still served while the
       report is written. A parked thread's disable counter goes to 0 first:
       the kernel refuses every SVC of a thread that has it set and is not
       pinned, ReturnFromException and SleepThread included. One the kernel
       pinned (the interrupt flag at TLS + 0x102, which the kernel sets when
       it pins) parks at o2n_crash_park_pinned, which lets it go. */
    cbz     x1, 96f                 /* no frame: libnx aborts at once */
    adrp    x2, g_o2n_crash_owner
    add     x2, x2, :lo12:g_o2n_crash_owner
    mrs     x3, tpidrro_el0
98: ldaxr   x4, [x2]
    cbz     x4, 97f
    clrex
    cmp     x4, x3
    b.eq    96f                     /* the reporting thread itself */
    ldr     x7, [x1, #F_PC]
    adr     x8, o2n_crash_park_pinned
    sub     x7, x7, x8
    cmp     x7, #4
    b.ls    95f                     /* its unpin was refused: it was not pinned, so it may sleep */
    adrp    x5, g_o2n_crash_parked
    add     x5, x5, :lo12:g_o2n_crash_parked
    atomic_inc x5
    ldr     w8, [x3, #0x100]        /* the disable counter, and at 0x102 the interrupt flag */
    cbz     w8, 95f                 /* neither: the plain park */
    strh    wzr, [x3, #0x100]       /* counter 0: its SVCs are allowed once it is let go */
    lsr     w8, w8, #16             /* the interrupt flag: pinned */
    adr     x6, o2n_crash_park_pinned
    cbnz    w8, 94f
95: adr     x6, o2n_crash_park
94: str     x6, [x1, #F_PC]         /* the kernel takes the frame's pc back */
    mov     w0, #0
    svc     #0x28                   /* ReturnFromException(0): to the park */
    brk     #0
97: stxr    w5, x3, [x2]
    cbnz    w5, 98b

    /* The reporting thread. libnx's entry and the crash report make SVCs,
       and none is allowed with the disable counter set on a thread the
       kernel has not pinned, and almost none on one it has pinned: a crash
       inside an SDK critical section ended the process without a report
       (or with only the helper's line, o2n/pinfault.h). So the counter goes
       to 0, and a pinned thread lets itself go with
       SynchronizePreemptionState, which the kernel allows a pinned thread.
       That SVC clears x8..x17 on its return: x0 (the exception type), x1
       (the frame) and x9..x17 (the game's registers, which libnx's entry
       writes to the report) are kept on the stack around it. x8 is in the
       frame; x2 and x3 are lost, as on the other ways here. */
96: mrs     x2, tpidrro_el0
    ldr     w3, [x2, #0x100]        /* the disable counter, and at 0x102 the interrupt flag */
    cbz     w3, 89f                 /* outside any section: nothing to undo */
    strh    wzr, [x2, #0x100]       /* counter 0 */
    lsr     w3, w3, #16             /* the interrupt flag: pinned */
    cbz     w3, 89f                 /* not pinned: its SVCs are allowed now */
    stp     x0, x1, [sp, #-0x60]!
    stp     x9, x10, [sp, #0x10]
    stp     x11, x12, [sp, #0x20]
    stp     x13, x14, [sp, #0x30]
    stp     x15, x16, [sp, #0x40]
    str     x17, [sp, #0x50]
    svc     #0x36                   /* SynchronizePreemptionState: unpinned */
    ldp     x9, x10, [sp, #0x10]
    ldp     x11, x12, [sp, #0x20]
    ldp     x13, x14, [sp, #0x30]
    ldp     x15, x16, [sp, #0x40]
    ldr     x17, [sp, #0x50]
    ldp     x0, x1, [sp], #0x60
89: b       __real___libnx_exception_entry
96: b       __real___libnx_exception_entry
    /* All paths arrive with the entry stack and x9..x30 restored.
       Save x0..x8, lr, sp, pc and flags from Horizon's shared frame.
       No blocking when a nested fault or a full slot table is found. */
.Lprobe_aside:
    /* One shot: if the probe map fails the normal fault path takes over. */
    adrp    x5, g_o2n_aside_probe
    str     xzr, [x5, :lo12:g_o2n_aside_probe]
    mov     w2, #O2N_COMMIT_ASIDE_PROBE
    b       .Lsave
.Lrepeat:
    mov     w2, #O2N_COMMIT_ASIDE_REPEAT
    b       .Lsave
.Lrestore_pinned:
    mov     w7, #O2N_COMMIT_RESTORE_MAX
    b       .Lpin_count
.Lpinned:
    mov     w7, #O2N_COMMIT_REPEAT_MAX
.Lpin_count:
    /* A mapped but inaccessible page (for example a live IPC buffer)
       must not loop forever with preemption disabled. */
    load_state x4
    ldr     x5, [x4, #C_REP_FAR]
    cmp     x5, x2
    b.eq    .Lpin_again
    str     x2, [x4, #C_REP_FAR]
    str     wzr, [x4, #C_REP_RUN]
.Lpin_again:
    ldr     w5, [x4, #C_REP_RUN]
    add     w5, w5, #1
    str     w5, [x4, #C_REP_RUN]
    cmp     w5, w7
    b.hi    6b
    mov     w2, #O2N_COMMIT_ASIDE_PINNED
    b       .Lsave
.Lwait:
    mov     w2, #O2N_COMMIT_ASIDE
.Lsave:
    mrs     x6, tpidrro_el0
    adrp    x4, g_o2n_unpin_slots
    add     x4, x4, :lo12:g_o2n_unpin_slots
    mov     w5, #UNPIN_SLOTS
    mov     x3, #0
.Lscan:
    ldr     x7, [x4]
    cmp     x7, x6
    b.eq    99b
    cbnz    x7, .Lnext
    mov     x3, x4
.Lnext:
    add     x4, x4, #UNPIN_SLOT
    subs    w5, w5, #1
    b.ne    .Lscan
    cbnz    x3, .Lclaim
    /* No slot: retry without sleeping in the exception. A non-pinned
       thread with a disable count cannot issue ReturnFromException. */
    ldr     w5, [x6, #0x100]
    cbz     w5, 7b
    lsr     w5, w5, #16
    cbnz    w5, 7b
    b       99b
.Lclaim:
    mov     x4, x3
    str     x6, [x4]
    str     w2, [x4, #0xcc]
    /* Ordinary SVCs outside a user exception discard the caller-saved
       vector state. Save all lanes before leaving the first exception. */
    mrs     x2, fpcr
    mrs     x3, fpsr
    stp     x2, x3, [x4, #UNPIN_FPCR]
    unpin_simd stp
    ldp     x2, x3, [x1, #0x00]
    stp     x2, x3, [x4, #0x08]
    ldp     x2, x3, [x1, #0x10]
    stp     x2, x3, [x4, #0x18]
    ldp     x2, x3, [x1, #0x20]
    stp     x2, x3, [x4, #0x28]
    ldp     x2, x3, [x1, #0x30]
    stp     x2, x3, [x4, #0x38]
    ldp     x2, x3, [x1, #0x40]
    stp     x2, x3, [x4, #0x48]
    ldp     x2, x3, [x1, #0x50]
    stp     x2, x3, [x4, #0x58]
    str     x0, [x4, #UNPIN_EXCEPTION]
    ldp     x2, x3, [x1, #F_PSTATE]
    stp     x2, x3, [x4, #UNPIN_FAULT_STATUS]
    str     wzr, [x4, #UNPIN_FAILURE]
    ldr     x2, [x1, #F_FAR]
    str     x2, [x4, #0xb8]
    mrs     x6, tpidrro_el0
    ldrh    w2, [x6, #0x100]
    str     w2, [x4, #0xc8]
    strh    wzr, [x6, #0x100]
    str     x4, [x1, #0x00]         /* x0: the slot */
    adr     x6, o2n_unpin_tramp
    str     x6, [x1, #F_PC]
    mov     w0, #0
    svc     #0x28                   /* ReturnFromException(0) */
    brk     #0
    .size   __wrap___libnx_exception_entry, . - __wrap___libnx_exception_entry

    /* Only general registers are used on this path. Each waiting thread
       owns a separate stack until its trap has restored the game frame. */
o2n_unpin_tramp:
    stp     x9, x10, [x0, #0x70]
    stp     x11, x12, [x0, #0x80]
    stp     x13, x14, [x0, #0x90]
    stp     x15, x16, [x0, #0xa0]
    str     x17, [x0, #0xb0]
    str     x18, [x0, #0xc0]
    adrp    x9, g_o2n_unpin_slots
    add     x9, x9, :lo12:g_o2n_unpin_slots
    sub     x9, x0, x9
    lsr     x9, x9, #UNPIN_SLOT_SHIFT /* the slot's number */
    add     x10, x9, #1
    lsl     x10, x10, #UNPIN_STACK_SHIFT
    adrp    x11, g_o2n_unpin_stacks
    add     x11, x11, :lo12:g_o2n_unpin_stacks
    add     x10, x10, x11
    mov     sp, x10
    str     x0, [sp, #-16]!
    /* SynchronizePreemptionState is illegal unless this thread is pinned.
       The disable count was cleared before ReturnFromException. */
    mrs     x10, tpidrro_el0
    ldrh    w10, [x10, #0x102]
    cbz     w10, .Lserve
    svc     #0x36
    mrs     x10, tpidrro_el0
    ldrh    w10, [x10, #0x102]
    cbnz    w10, .Lrestore_count    /* still pinned: no other SVC is legal */
.Lserve:
    ldr     x3, [sp]
    ldr     w1, [x3, #0xcc]
    ldr     x0, [x3, #0xb8]
    add     x2, x3, #UNPIN_FAILURE
    bl      o2n_commit_aside_fault
    cbnz    w0, .Lrestore_count
    /* Report a terminal failure or let a legacy fault retry unpinned. */
    ldr     x0, [sp]
    str     wzr, [x0, #0xc8]
    b       .Lrestore_count
o2n_unpin_again:
    movz    x0, #0x4240
    movk    x0, #0xf, lsl #16
    svc     #0x0B
.Lrestore_count:
    ldr     x0, [sp]
    ldr     x18, [x0, #0xc0]
    ldr     w10, [x0, #0xc8]
    mrs     x9, tpidrro_el0
    strh    w10, [x9, #0x100]
o2n_unpin_trap:
    .inst   0

    .pushsection .bss.o2n_aside, "aw", %nobits
    .balign 16
g_o2n_unpin_slots:
    .skip UNPIN_SLOTS * UNPIN_SLOT
g_o2n_unpin_stacks:
    .skip UNPIN_SLOTS << UNPIN_STACK_SHIFT
    .popsection

    .global o2n_reclaim_probe_read, o2n_reclaim_probe_load
    .type   o2n_reclaim_probe_read, %function
o2n_reclaim_probe_read:
o2n_reclaim_probe_load:
    ldr     x2, [x0]
    str     x2, [x1]
    mov     w0, #0
    ret
    .size   o2n_reclaim_probe_read, . - o2n_reclaim_probe_read

    .global o2n_reclaim_probe_write, o2n_reclaim_probe_store
    .type   o2n_reclaim_probe_write, %function
o2n_reclaim_probe_write:
o2n_reclaim_probe_store:
    str     x1, [x0]
    mov     w0, #0
.Lprobe_return:
    ret
    .size   o2n_reclaim_probe_write, . - o2n_reclaim_probe_write

    /* A thread that faulted inside an SDK critical section may be pinned:
       the kernel then allows it no SleepThread, and runs no other thread of
       the process on its core, the reporting thread's included. It unpins
       itself first (SynchronizePreemptionState, allowed only while pinned).
       If it was not pinned, the kernel refuses the call, and the entry above
       sends it on to the plain park. */
    .global o2n_crash_park_pinned
    .type   o2n_crash_park_pinned, %function
    .balign 4
o2n_crash_park_pinned:
    svc     #0x36                   /* SynchronizePreemptionState */
    b       o2n_crash_park
    .size   o2n_crash_park_pinned, . - o2n_crash_park_pinned

    /* A thread that faulted while another one's crash is reported sleeps
       here for good: the report ends the game. No stack is used. */
    .global o2n_crash_park
    .type   o2n_crash_park, %function
    .balign 4
o2n_crash_park:
    mov     x0, #-1
    lsr     x0, x0, #1              /* INT64_MAX ns */
    svc     #0x0b                   /* SleepThread */
    b       o2n_crash_park
    .size   o2n_crash_park, . - o2n_crash_park

    /* int o2n_safe_copy(void *dst, const void *src, size_t n): copies n bytes
       (n a multiple of 16): 0, or -1 if a read faulted (the entry above
       resumes at the fix-up). */
    .global o2n_safe_copy
    .type   o2n_safe_copy, %function
    .balign 4
o2n_safe_copy:
    add     x2, x1, x2
1:  cmp     x1, x2
    b.hs    3f
o2n_safe_copy_load:
    ldp     x3, x4, [x1], #16
    stp     x3, x4, [x0], #16
    b       1b
3:  mov     w0, #0
    ret
o2n_safe_copy_fix:
    mov     w0, #-1
    ret
    .size   o2n_safe_copy, . - o2n_safe_copy

    /* int o2n_safe_all_zero(const void *p, size_t n): 1 if the n bytes at p
       (8-byte aligned, n a multiple of 8) are all zero, 0 if not, -1 if a
       read faulted (the entry above resumes at the fix-up). */
    .global o2n_safe_all_zero
    .type   o2n_safe_all_zero, %function
    .balign 4
o2n_safe_all_zero:
    add     x2, x0, x1
1:  cmp     x0, x2
    b.hs    3f
o2n_safe_all_zero_load:
    ldr     x3, [x0], #8
    cbz     x3, 1b
    mov     w0, #0
    ret
3:  mov     w0, #1
    ret
o2n_safe_all_zero_fix:
    mov     w0, #-1
    ret
    .size   o2n_safe_all_zero, . - o2n_safe_all_zero

/* uint32_t o2n_commit_svc_map(uint64_t addr, uint64_t size) and the unmap:
   raw SVCs, safe on game threads. */
    .section .text.o2n_commit_svc, "ax", %progbits
    .global o2n_commit_svc_map
    .type   o2n_commit_svc_map, %function
    .balign 4
o2n_commit_svc_map:
    svc     #0x2C
    ret
    .size   o2n_commit_svc_map, . - o2n_commit_svc_map

    .global o2n_commit_svc_unmap
    .type   o2n_commit_svc_unmap, %function
    .balign 4
o2n_commit_svc_unmap:
    svc     #0x2D
    ret
    .size   o2n_commit_svc_unmap, . - o2n_commit_svc_unmap

/*
 * void o2n_commit_test_regs(uint64_t addr): the boot self-test of resuming.
 * Loads known values into x1..x30 (not x18), v0..v31 and NZCV, stores to
 * addr (unmapped: the entry above must map it and resume), then dumps them
 * at addr: x0 at +0, x_n at +8n, NZCV/FPCR/FPSR at +0x100, +0x108,
 * +0x110, q_n at +0x200 + 16n.
 */
    .section .text.o2n_commit_test_regs, "ax", %progbits
    .global o2n_commit_test_regs
    .type   o2n_commit_test_regs, %function
    .balign 4
o2n_commit_test_regs:
    stp     x29, x30, [sp, #-0xb0]!
    stp     x19, x20, [sp, #0x10]
    stp     x21, x22, [sp, #0x20]
    stp     x23, x24, [sp, #0x30]
    stp     x25, x26, [sp, #0x40]
    stp     x27, x28, [sp, #0x50]
    stp     d8, d9, [sp, #0x60]
    stp     d10, d11, [sp, #0x70]
    stp     d12, d13, [sp, #0x80]
    stp     d14, d15, [sp, #0x90]
    mrs     x1, fpcr
    mrs     x2, fpsr
    stp     x1, x2, [sp, #0xa0]
    mov     x1, #0x400000          /* round toward +infinity */
    msr     fpcr, x1
    mov     x2, #0x10             /* inexact exception status */
    msr     fpsr, x2

    .irp n, 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
    mov     x1, #(0x5100 + \n)
    dup     v\n\().2d, x1
    .endr
    mov     x1, #0x60000000         /* Z and C set */
    msr     nzcv, x1
    .irp n, 1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,19,20,21,22,23,24,25,26,27,28,29,30
    mov     x\n, #(0xa500 + \n)
    .endr

    str     xzr, [x0]               /* first touch */

    str     x0, [x0]
    stp     x1, x2, [x0, #0x08]
    stp     x3, x4, [x0, #0x18]
    stp     x5, x6, [x0, #0x28]
    stp     x7, x8, [x0, #0x38]
    stp     x9, x10, [x0, #0x48]
    stp     x11, x12, [x0, #0x58]
    stp     x13, x14, [x0, #0x68]
    stp     x15, x16, [x0, #0x78]
    str     x17, [x0, #0x88]
    str     x19, [x0, #0x98]
    stp     x20, x21, [x0, #0xa0]
    stp     x22, x23, [x0, #0xb0]
    stp     x24, x25, [x0, #0xc0]
    stp     x26, x27, [x0, #0xd0]
    stp     x28, x29, [x0, #0xe0]
    str     x30, [x0, #0xf0]
    mrs     x1, nzcv
    str     x1, [x0, #0x100]
    mrs     x1, fpcr
    mrs     x2, fpsr
    stp     x1, x2, [x0, #0x108]
    add     x1, x0, #0x200
    stp     q0, q1, [x1, #0x000]
    stp     q2, q3, [x1, #0x020]
    stp     q4, q5, [x1, #0x040]
    stp     q6, q7, [x1, #0x060]
    stp     q8, q9, [x1, #0x080]
    stp     q10, q11, [x1, #0x0a0]
    stp     q12, q13, [x1, #0x0c0]
    stp     q14, q15, [x1, #0x0e0]
    stp     q16, q17, [x1, #0x100]
    stp     q18, q19, [x1, #0x120]
    stp     q20, q21, [x1, #0x140]
    stp     q22, q23, [x1, #0x160]
    stp     q24, q25, [x1, #0x180]
    stp     q26, q27, [x1, #0x1a0]
    stp     q28, q29, [x1, #0x1c0]
    stp     q30, q31, [x1, #0x1e0]

    ldp     d8, d9, [sp, #0x60]
    ldp     d10, d11, [sp, #0x70]
    ldp     d12, d13, [sp, #0x80]
    ldp     d14, d15, [sp, #0x90]
    ldp     x1, x2, [sp, #0xa0]
    msr     fpcr, x1
    msr     fpsr, x2
    ldp     x19, x20, [sp, #0x10]
    ldp     x21, x22, [sp, #0x20]
    ldp     x23, x24, [sp, #0x30]
    ldp     x25, x26, [sp, #0x40]
    ldp     x27, x28, [sp, #0x50]
    ldp     x29, x30, [sp], #0xb0
    ret
    .size   o2n_commit_test_regs, . - o2n_commit_test_regs

    .pushsection .bss.o2n_misalign_stack, "aw", %nobits
    .balign 16
o2n_misalign_stack:
    .space  MISALIGN_STACK
    .popsection

/* o2n-local. The helper process of o2n/lend.h: position-independent, no
   writable memory of its own but its heap and its thread's local region.
   Never run in the runtime's process: copied into the new one. */
    .section .rodata.o2n_lend_stub, "a"
    .balign 16
    .global o2n_lend_stub
    .global o2n_lend_params
    .global o2n_lend_stub_end
o2n_lend_stub:
    adr     x19, o2n_lend_params
    mrs     x21, tpidrro_el0
    mov     x23, #0             /* piece */
    mov     w25, #0             /* its handle */
    ldr     x1, [x19]
    svc     #0x01               /* SetHeapSize: w0 result, x1 the heap */
    mov     w22, w0
    mov     x20, x1
    adr     x1, 9f
    svc     #0x1F               /* ConnectToNamedPort: w1 the session */
    cbnz    w0, 5f
    mov     w24, w1
1:  mov     w25, #0
    ldr     w10, [x19, #8]
    cmp     w23, w10
    b.hs    2f                  /* after the last piece: a request the
                                   runtime never answers */
    cbnz    w22, 2f
    mov     x1, x20
    add     x9, x19, #16
    ldr     x26, [x9, x23, lsl #3]
    mov     x2, x26
    mov     w3, #0
    svc     #0x15               /* CreateTransferMemory: w1 the handle */
    mov     w22, w0
    cbnz    w0, 2f
    mov     w25, w1
    add     x20, x20, x26
2:  mov     w9, #4              /* a request, four data words, one handle */
    str     w9, [x21]
    mov     w9, #4
    orr     w9, w9, #0x80000000
    str     w9, [x21, #4]
    mov     w9, #2
    str     w9, [x21, #8]
    str     w25, [x21, #12]
    str     w23, [x21, #16]
    str     w22, [x21, #20]
    str     wzr, [x21, #24]
    str     wzr, [x21, #28]
    mov     w0, w24
    svc     #0x21               /* SendSyncRequest: fails once the runtime is
                                   gone, however it ended */
    cbnz    w0, 5f
    cbz     w25, 3f
    mov     w0, w25
    svc     #0x16               /* CloseHandle */
3:  add     x23, x23, #1
    b       1b
5:  svc     #0x07               /* ExitProcess: its memory goes back */
    b       5b
9:  .asciz  "o2nlend"
    .balign 16
o2n_lend_params:
    .quad   0                   /* heap bytes */
    .quad   0                   /* pieces */
    .fill   8, 8, 0             /* their sizes */
o2n_lend_stub_end:
