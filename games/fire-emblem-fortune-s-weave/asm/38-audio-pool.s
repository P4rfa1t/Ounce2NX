// Update 131072. Pool 3 is the uncached StandardAllocator at BaseNX+0x1110.
// Trace all four BaseNX allocation wrappers, both Try preflight rejections,
// the Pool 3 free wrapper and the allocator's lifetime.

//! base = 0x80
//! option = audiopool:250 on Audio pool: 250 MiB (the game's)
//! option = audiopool:192 off Audio pool: 192 MiB (-58 MiB, recommended low RAM)
//! option = audiopool:160 off Audio pool: 160 MiB (-90 MiB, experimental)
//! option = audiopool:128 off Audio pool: 128 MiB (-122 MiB, experimental)
//! note = audiopool:250 Original capacity
//! note = audiopool:192 Save 58 MiB. Recommended low-RAM choice with zero observed misses.
//! note = audiopool:160 Save 90 MiB. Watch last.log for allocation failures.
//! note = audiopool:128 Save 122 MiB. Watch last.log for allocation failures.
//! patch = @audiopool:192 main+0xa2f610 0x52a1f400 0x52a18000 Pool 3 capacity 192 MiB
//! patch = @audiopool:160 main+0xa2f610 0x52a1f400 0x52a14000 Pool 3 capacity 160 MiB
//! patch = @audiopool:128 main+0xa2f610 0x52a1f400 0x52a10000 Pool 3 capacity 128 MiB
//! game_log = main+0xa2f618 0x00000000 Pool 3 telemetry in padding after the size getter
//! patch = main+0x159d10 0x9463a8f0 bl:{pool_init} Pool 3 initialize
//! patch = main+0x15a32c 0x9463a12d bl:{pool_finish} Pool 3 finalize
//! patch = main+0x15ea60 0x14638f38 b:{pool_alloc} Pool 3 allocate
//! patch = main+0x15eaa0 0x540000c9 b:{try_alloc} Pool 3 try-allocate preflight
//! patch = main+0x15eadc 0x14638f19 b:{pool_alloc} Pool 3 try-allocate
//! patch = main+0x15eb28 0x94638f06 b:{copy_alloc} Pool 3 allocate and copy
//! patch = main+0x15eb88 0x540000e9 b:{try_copy} Pool 3 try-allocate-and-copy preflight
//! patch = main+0x15ebb8 0x94638ee2 b:{try_copy_alloc} Pool 3 try-allocate and copy
//! patch = main+0x15ebe8 0x14638f16 b:{pool_free} Pool 3 free
//! patch = main+0x15b89c 0x52800028 b:{archive_alloc} Allocate before activating the archive slot
//! patch = main+0x27708c 0x94000715 bl:{archive_info} Return sound-data unavailable when the archive lookup misses

    .text
    .equ PROBE_INIT, 1
    .equ PROBE_ALLOC, 2
    .equ PROBE_FAIL, 3
    .equ PROBE_FREE, 4
    .equ PROBE_FINISH, 5

pool_init:
    stp     x19, x30, [sp, #-32]!
    str     x20, [sp, #16]
    mov     x19, x0
    mov     x20, x2
    bl      main_1a440d0                 // Initialize(ptr, capacity), no thread cache
    mov     x0, x19
    mov     x1, x20
    mov     x2, xzr
    mov     w3, #PROBE_INIT
    mov     x4, #-1
    bl      report_sample
    ldr     x20, [sp, #16]
    ldp     x19, x30, [sp], #32
    ret

pool_finish:
    stp     x19, x30, [sp, #-16]!
    mov     x19, x0
    bl      main_1a427e0                 // Finalize()
    mov     w2, #PROBE_FINISH
    mov     x3, x19
    mov     x4, xzr
    mov     x5, xzr
    mov     x6, xzr
    mov     x7, xzr
    bl      report
    ldp     x19, x30, [sp], #16
    ret

pool_alloc:
    stp     x19, x30, [sp, #-32]!
    stp     x20, x21, [sp, #16]
    mov     x19, x0
    mov     x20, x1
    bl      main_1a42740                 // Allocate(size, alignment)
    mov     x21, x0
    mov     x2, x0
    mov     x0, x19
    mov     x1, x20
    mov     w3, #PROBE_FAIL
    mov     w4, #PROBE_ALLOC
    cmp     x21, #0
    csel    w3, w3, w4, eq
    mov     x4, #-1
    bl      report_sample
    mov     x0, x21
    ldp     x20, x21, [sp, #16]
    ldp     x19, x30, [sp], #32
    ret

try_alloc:
    b.ls    try_alloc_pass
    mov     x4, x0                       // GetAllocatableSize result used in the comparison
    add     x0, x20, x22
    mov     x1, x21
    mov     x2, xzr
    mov     w3, #PROBE_FAIL
    bl      report_sample
    b       main_15eaa4                  // original NULL epilogue
try_alloc_pass:
    b       main_15eab8

try_copy:
    b.ls    try_copy_pass
    mov     x4, x0
    add     x0, x22, x23
    mov     x1, x19
    mov     x2, xzr
    mov     w3, #PROBE_FAIL
    bl      report_sample
    b       main_15eb8c                  // original NULL epilogue
try_copy_pass:
    b       main_15eba4

copy_alloc:
    bl      pool_alloc
    cbz     x0, copy_alloc_fail
    b       main_15eb2c
copy_alloc_fail:
    ldp     x20, x19, [sp, #0x30]
    ldp     x22, x21, [sp, #0x20]
    ldr     x23, [sp, #0x10]
    ldp     x29, x30, [sp], #0x40
    ret                                  // the runtime strips PAC from the original prologue

try_copy_alloc:
    bl      pool_alloc
    cbz     x0, try_copy_alloc_fail
    b       main_15ebbc
try_copy_alloc_fail:
    b       main_15eb8c

pool_free:
    cbz     x1, free_done                // SDK Free(NULL) is a no-op
    stp     x19, x30, [sp, #-32]!
    str     x20, [sp, #16]
    mov     x19, x0
    mov     x20, x1
    bl      main_1a42800                 // GetSizeOf(ptr), before the block can be reused
    mov     x5, x0
    mov     w2, #PROBE_FREE
    mov     x3, x19
    mov     x4, xzr
    mov     x6, xzr
    mov     x7, xzr
    bl      report
    mov     x0, x19
    mov     x1, x20
    ldr     x20, [sp, #16]
    ldp     x19, x30, [sp], #32
    b       main_1a42840                 // Free(ptr)
free_done:
    ret

archive_alloc:
    // On failure the selected slot stays inactive and can be reused.
    mov     x0, x19
    mov     x1, x21
    mov     x2, xzr
    ldr     x8, [x19]
    ldr     x8, [x8, #0x170]
    blr     x8
    cbz     x0, archive_alloc_fail
    str     x0, [sp, #-16]!
    mov     w8, #1
    mov     x0, x23
    mov     x1, x20
    strb    w8, [x23, #0x5a0]
    bl      main_190200
    str     x21, [x23, #0x18]
    ldr     x0, [sp], #16
    str     x0, [x23, #0x550]
    b       main_15b8d0                  // continue with the valid destination in x0
archive_alloc_fail:
    b       main_15b7c8                   // original no-op return

archive_info:
    cbz     x0, archive_info_missing     // name lookup can return NULL for an unloaded archive
    b       main_278ce0                  // preserve the original call's LR and arguments
archive_info_missing:
    mov     w0, #3                      // sound data unavailable, as at main+0x27aa10
    b       main_277128                 // original handle cleanup and return

// x0: allocator, x1: capacity/request, x2: returned pointer, w3: event,
// x4: largest block from the failed preflight, or -1 to query the SDK.
report_sample:
    stp     x19, x30, [sp, #-64]!
    stp     x20, x21, [sp, #16]
    stp     x22, x23, [sp, #32]
    str     x24, [sp, #48]
    mov     x19, x0
    mov     x20, x1
    mov     w21, w3
    mov     x22, xzr
    mov     x23, x4
    cbz     x2, sample_free
    mov     x1, x2
    bl      main_1a42800                 // GetSizeOf(ptr), while still owned by this call
    mov     x22, x0
sample_free:
    mov     x0, x19
    bl      main_1a42830                 // GetTotalFreeSize(); 0x1a42820 is ClearThreadCache()
    mov     x24, x0
    cmn     x23, #1
    b.ne    sample_done
    mov     x0, x19
    bl      main_1a42810                 // GetAllocatableSize()
    mov     x23, x0
sample_done:
    mov     w2, w21
    mov     x3, x19
    mov     x4, x20
    mov     x5, x22
    mov     x6, x24
    mov     x7, x23
    bl      report
    ldr     x24, [sp, #48]
    ldp     x22, x23, [sp, #32]
    ldp     x20, x21, [sp, #16]
    ldp     x19, x30, [sp], #64
    ret

report:
    mov     x0, xzr
    ldr     x1, probe_tag
    b       main_a2f618                  // game_log hook, LR still points into the cave
    .balign 8
probe_tag:
    .quad   0x4f324e414c4c4f43           // O2N_ALLOC_PROBE_TAG (o2n/alloc_probe.h)
