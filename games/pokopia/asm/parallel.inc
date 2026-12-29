// Pokopia: the thread that waits for parallel work helps with it. For the
// places see the file that includes this one.
//
// About 30 times a frame the game splits work (animations, physics, people,
// plants) into items, wakes five helper threads for them one after another
// and sleeps until all five have looked for items and reported back, also the
// ones that found none left. On eight cores that costs little. Here three
// cores are shared with everything else, so the frame waited for helpers that
// had no core yet and nothing to do.
//
// Here the waiting thread takes items too, like a helper. When none is left it
// takes the start signal back from the helpers that have not woken by then and
// waits only for the ones that still work on an item. Two helpers are woken
// instead of five: with the waiting thread that is one thread a core.
//
// The work (x0 of the game's functions):
//   +0x38*i   helper i: +0 its thread (start event at +0x1d0, clears itself),
//             +8 the thread that owns the lock of its state (+0x10),
//             +0x10 its "finished" event, +0x30 finished
//   +296      how many items fit        +300  items
//   +304      helpers                   +308  next item (counted atomically)
// Only the work of the game's five common helpers is changed: the one with room
// for ITEM_ROOM items.
//
// An item runs here exactly as on a helper. The one thing in the game that
// asks for the thread is the sound code: the thread of the frame's update
// registers itself and is served at once, others through a list. So that
// thread is not registered while it helps.

    .equ    ITEM_ROOM, 15700
    .equ    HELPERS, 2          // woken at most
    .equ    STACK_BITS, 16      // helping needs 64 KiB of stack, a helper has 48
// nn::os::ThreadType: its stack, or its fiber's if one runs on it
    .equ    THREAD_STACK, 0x50
    .equ    THREAD_FIBER, 0x70
    .equ    FIBER_STACK, 0x40
// nn::os::EventType
    .equ    EVENT_SIGNALED, 0x10

    .text
    .p2align 4
    .global work_start, work_wait

// Starts the work. x0 = the work, x30 = the game's caller.
work_start:
    strb    wzr, [x0, #312]
    str     wzr, [x0, #308]
    ldr     w8, [x0, #304]
    cmp     w8, #1
    b.lt    9f
    ldr     w9, [x0, #296]
    mov     w10, #ITEM_ROOM
    ldp     w11, w12, [x30]
    stp     x29, x30, [sp, #-48]!
    stp     x19, x20, [sp, #16]
    str     x21, [sp, #32]
    mov     x29, sp
    mov     x19, x0
    mov     w20, w8
    cmp     w9, w10
    b.ne    5f
    // Does the caller wait at once (mov x0, x<n>; bl)? Then this thread takes
    // an item too and one helper less is of use.
    ldr     w9, [x19, #300]
    and     w11, w11, #0xffe0ffff
    movz    w10, #0x03e0
    movk    w10, #0xaa00, lsl #16
    lsr     w12, w12, #26
    cmp     w11, w10
    mov     w10, #0x25
    ccmp    w12, w10, #0, eq
    cset    w10, eq
    cbz     w10, 3f
    cmp     w9, #1
    b.ne    2f
    // a single item: no helper at all, unless this thread cannot do it
    bl      help
    ldr     w8, [x19, #308]
    cmp     w8, #1
    cset    w9, lt
    mov     w10, #0
2:
    sub     w9, w9, w10
3:
    cmp     w9, #HELPERS
    mov     w10, #HELPERS
    csel    w9, w9, w10, lt
    cmp     w9, w20
    csel    w20, w9, w20, lt
5:
    mov     x21, x19
6:
    subs    w20, w20, #1
    b.lt    8f
    mov     x0, x21
    mov     x1, x19
    WAKE_HELPER
    add     x21, x21, #0x38
    b       6b
8:
    ldr     x21, [sp, #32]
    ldp     x19, x20, [sp, #16]
    ldp     x29, x30, [sp], #48
9:
    ret

// Before the game's loop that waits for every helper: x0 = the work. The
// game's function has saved x19 to x21, x29 and x30.
work_wait:
    mov     x19, x0
    ldr     w8, [x0, #296]
    mov     w9, #ITEM_ROOM
    cmp     w8, w9
    b.ne    9f
    ldr     w8, [x19, #308]
    ldr     w9, [x19, #300]
    cmp     w8, w9
    b.ge    1f
    bl      help
    ldr     w8, [x19, #308]
    ldr     w9, [x19, #300]
    cmp     w8, w9
    b.lt    9f
1:
    // Every item is taken. A helper that has not seen its start signal yet has
    // nothing to do: without the signal it sleeps on, and it counts as
    // finished, noted the way it does it itself.
    ldr     w21, [x19, #304]
    mov     x20, x19
2:
    subs    w21, w21, #1
    b.lt    9f
    ldr     x0, [x20]
    add     x0, x0, #0x1d0
    ldrb    w8, [x0, #EVENT_SIGNALED]
    cbz     w8, 3f
    TRY_WAIT_EVENT
    tbz     w0, #0, 3f
    ldr     x0, [x20, #8]
    add     x0, x0, #0x10
    LOCK
    mov     w8, #1
    strb    w8, [x20, #0x30]
    ldr     x0, [x20, #8]
    add     x0, x0, #0x10
    UNLOCK
    add     x0, x20, #0x10
    SIGNAL_FINISHED
3:
    add     x20, x20, #0x38
    b       2b
9:
    mov     x0, x19
    ldr     w8, [x0, #304]
    WAIT_FOR_HELPERS

// Runs items until none is left, or none at all with too little stack.
// x19 = the work.
help:
    stp     x29, x30, [sp, #-32]!
    stp     x20, x21, [sp, #16]
    mov     x29, sp
    CURRENT_THREAD
    mov     x21, x0
    ldp     x9, x10, [x0, #THREAD_STACK]
    ldr     x8, [x0, #THREAD_FIBER]
    cbz     x8, 1f
    ldp     x9, x10, [x8, #FIBER_STACK]
1:
    mov     x8, sp
    sub     x8, x8, x9
    cmp     x8, x10
    b.hs    9f
    lsr     x8, x8, #STACK_BITS
    cbz     x8, 9f
    mov     x20, #0
    IS_UPDATE_THREAD
    tbz     w0, #0, 2f
    REGISTERED_THREAD x20
    str     xzr, [x20]
2:
    mov     x0, x19
    RUN_ITEMS
    cbz     x20, 9f
3:
    ldaxr   x8, [x20]
    cbnz    x8, 4f              // another thread has registered itself
    stlxr   w8, x21, [x20]
    cbnz    w8, 3b
    b       9f
4:
    clrex
9:
    ldp     x20, x21, [sp, #16]
    ldp     x29, x30, [sp], #32
    ret
