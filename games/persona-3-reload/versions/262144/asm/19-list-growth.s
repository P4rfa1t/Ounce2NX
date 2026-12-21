// One transient render list per pass. The first 0x800 bytes are 256 pointers,
// followed by the external pointer, Num and Max. The append at +0x2b0c1d8
// adds exactly one item. With no external storage the old Num cannot exceed
// 256, even if a corrupt Max would let the appender skip growth altogether.
//! base = 0x2a0
//! patch = main+0x2b0c1d8 0xb9880a74 b:{append} Check inline render list before append
//! patch = main+0x2b0c418 0x1a88c122 b:{capacity} Bound the first render list allocation
//! game_log = main+0x36007a4 0x00000000 Render list diagnostics in unused padding after ret
//! probe = main+0x183a3e0 0x910023e0 UE OOM x19=request x20+32=free, reclaimable, peak (bytes)
//! stall_dump = main+0x183a3e0 x20+0x20:0x18
// Failure only. The fatal handler receives the range length, not the request.
//! probe = main+0x1826828 0x910023e0 UE reserve x21=class x22=start x24=span x27=end x9=lo x8=hi
//! stall_dump = main+0x1826828 x19+0x28:0x28
// Only log an actual large allocation that escapes the inline guard. The
// condition is tested before the per-site quota, so small requests do not consume the log quota.
//! probe = main+0x2b0c4b0 0xaa1f03e0 Render list first allocation x1=bytes x20=oldNum x19=list
//! probe_if = main+0x2b0c4b0 x1 >= 0x20001
//! stall_dump = main+0x2b0c4b0 x19+0x800:0x10
//! patch = main+0x2b0c138 0xb9680aa1 b:{pass40} Check inline 40-byte pass list before append
//! patch = main+0x2c42918 0xb9a983fb b:{stack40} Check inline 40-byte stack list before append
//! patch = main+0x2b0c2f0 0x1a88c122 b:{capacity40} Bound first 40-byte list allocation and copy
//! probe = main+0x2b0c38c 0xaa1f03e0 Render40 first allocation x1=bytes x20=oldNum x19=list
//! probe_if = main+0x2b0c38c x1 >= 0x20001
//! stall_dump = main+0x2b0c38c x19+0x2800:0x10

//! patch = main+0x2b0c328 0xf9540008 b:{resize40} Check 40-byte storage before copy or reallocation
//! patch = main+0x2b0c450 0xf9440008 b:{resize8} Check pointer storage before copy or reallocation
//! patch = main+0x2af5128 0x8b1912a0 b:{collect} Validate worker lists before both pass reserves

    .text
// x12 = header (external, Num, Max), w13 = stride, w14 = pass or -1.
// Preserve all caller registers used by the append sites, including stack40.
.macro save_list
    stp     x12, x13, [sp, #-64]!
    stp     x14, x15, [sp, #16]
    stp     x16, x17, [sp, #32]
    str     x30, [sp, #48]
.endm
.macro restore_list
    ldr     x30, [sp, #48]
    ldp     x16, x17, [sp, #32]
    ldp     x14, x15, [sp, #16]
    ldp     x12, x13, [sp], #64
.endm

append:
    save_list
    add     x12, x19, #0x800
    mov     w13, #8
    mov     w14, w24
    bl      validate
    cbz     w17, 1f
    // The aggregate already includes the new item. Retain its contribution.
    ldrh    w8, [x3, #0xc]
    str     w8, [x9, x10]
1:  restore_list
    ldrsw   x20, [x19, #0x808]
    b       main_2b0c1dc

pass40:
    save_list
    add     x12, x21, #2, lsl #12
    add     x12, x12, #0x800
    mov     w13, #40
    mov     w14, w24
    bl      validate
    restore_list
    ldr     w1, [x21, #0x2808]
    b       main_2b0c13c

stack40:
    save_list
    add     x12, sp, #2, lsl #12
    add     x12, x12, #0x9b8            // original sp + 0x2978
    mov     w13, #40
    mov     w14, #-1
    bl      validate
    restore_list
    ldrsw   x27, [sp, #0x2980]
    b       main_2c4291c

// A non-null address must be aligned and the entire allocation must fit
// the 39-bit user range. This cannot establish ownership of mapped memory.
// Cap a worker or pass at 1M items (40 MiB or 8 MiB before allocator slack).
.macro external_range bad
    tst     x15, #7
    b.ne    \bad
    mov     x17, #0x8000000
    cmp     x15, x17
    b.lo    \bad
    lsr     x17, x15, #39
    cbnz    x17, \bad
    umaddl  x17, w16, w13, x15
    sub     x17, x17, #1
    lsr     x17, x17, #39
    cbnz    x17, \bad
.endm

validate:
    ldr     x15, [x12]
    ldr     w16, [x12, #12]
    cbz     x15, inline
    cmp     w16, #256
    b.ls    reset
    cmp     w16, #256, lsl #12
    b.hi    reset
    external_range reset
    ldr     w17, [x12, #8]
    cmp     w17, w16
    b.hi    reset
    cmp     w17, #256, lsl #12
    b.hs    reset
    mov     w17, wzr
    ret
inline:
    ldr     w17, [x12, #8]
    cmp     w17, #256
    b.hi    reset
    cmp     w16, #256
    b.eq    1f
    mov     w16, #256
    str     w16, [x12, #12]
1:  mov     w17, wzr
    ret

// Preserve the original fields for the log, then detach suspect storage
// without passing it to free. Do not leave a damaged Num for later copies.
reset:
    stp     x0, x1, [sp, #-160]!
    stp     x2, x3, [sp, #16]
    stp     x4, x5, [sp, #32]
    stp     x6, x7, [sp, #48]
    stp     x8, x9, [sp, #64]
    stp     x10, x11, [sp, #80]
    stp     x12, x13, [sp, #96]
    stp     x14, x15, [sp, #112]
    stp     x18, x30, [sp, #128]
    mov     w1, w14
    ldp     w2, w3, [x12, #8]
    sub     x4, x12, x13, lsl #8
    ldr     x5, [x12]
    mov     w6, w13
    str     xzr, [x12]
    mov     w16, #256
    stp     wzr, w16, [x12, #8]
    adr     x0, reset_message
    bl      main_36007a4
    ldp     x18, x30, [sp, #128]
    ldp     x14, x15, [sp, #112]
    ldp     x12, x13, [sp, #96]
    ldp     x10, x11, [sp, #80]
    ldp     x8, x9, [sp, #64]
    ldp     x6, x7, [sp, #48]
    ldp     x4, x5, [sp, #32]
    ldp     x2, x3, [sp, #16]
    ldp     x0, x1, [sp], #160
    mov     w17, #1
    ret

// ResizeTo sees the NEW Max, including 256 during migration back to inline.
// Validate the independent copy length and the actual source before memcpy.
.macro resize bytes, target
    save_list
    mov     w13, #\bytes
    mov     w14, #-1
    add     x12, x0, x13, lsl #8
    ldr     x15, [x12]
    cmp     w2, #256, lsl #12
    b.hi    3f
    cmp     w1, w2
    b.hi    3f
    cbz     x15, 2f
    mov     w16, w2
    external_range 3f
    b       4f
2:  cmp     w1, #256
    b.ls    4f
3:  bl      reset
    // Growth already counted the pending append. The pass40 caller reads
    // Num - 1 on return, while a migration to inline has no pending item.
    cmp     w2, #256
    cset    w16, hi
    str     w16, [x12, #8]
    mov     w1, wzr
    mov     w2, #256
4:  ldr     x8, [x12]
    restore_list
    b       \target
.endm
resize40:
    resize  40, main_2b0c32c
resize8:
    resize  8, main_2b0c454

// Both reserve decisions use these totals. Recompute from the same worker
// pointer array as the unrolled loop and repair sources before later copies.
collect:
    ldur    x8, [x29, #-0x40]
    ldursw  x9, [x29, #-0x38]
    mov     w1, wzr
    mov     w22, wzr
    mov     w14, w25
    cmp     x9, #0
    b.le    collected
worker:
    ldr     x10, [x8], #8
    add     x10, x10, x20
    madd    x12, x25, x27, x10
    add     x12, x12, #2, lsl #12
    add     x12, x12, #0x800
    mov     w13, #40
    bl      validate
    ldr     w11, [x12, #8]
    add     x11, x11, x1
    cmp     x11, #256, lsl #12
    b.ls    1f
    bl      reset
    b       2f
1:  mov     w1, w11
2:  madd    x12, x25, x28, x10
    add     x12, x12, x24
    sub     x12, x12, #8
    mov     w13, #8
    bl      validate
    ldr     w11, [x12, #8]
    add     x11, x11, x22
    cmp     x11, #256, lsl #12
    b.ls    3f
    bl      reset
    b       4f
3:  mov     w22, w11
4:  subs    x9, x9, #1
    b.ne    worker
collected:
    add     x0, x21, x25, lsl #4
    b       main_2af512c

reset_message:
    .asciz  "render list reset pass=%u count=%d capacity=%u object=0x%lx external=0x%lx stride=%u"
    .balign 4, 0

// Growth is entered with the old Max and the incremented Num. Verify the
// external allocation before publishing the new Max. Keep allocator slack
// within the item budget when growth rounds the last allocation upward.
.macro external_growth bytes, publish
    save_list
    mov     w13, #\bytes
    mov     w14, #-1
    add     x12, x20, x13, lsl #8
    mov     x15, x10
    ldr     w16, [x12, #12]
    cmp     w16, #256
    b.ls    2f
    cmp     w16, #256, lsl #12
    b.hs    2f
    external_range 2f
    cmp     w19, w16
    b.ne    2f
    add     w17, w19, #1
    cmp     w21, w17
    b.ne    2f
    cmp     w2, w21
    b.lo    2f
    cmp     w2, #256, lsl #12
    b.ls    3f
    mov     w2, #0x100000
    b       3f
2:  bl      reset
    mov     w19, wzr
    mov     w16, #1
    str     w16, [x12, #8]
    mov     w2, #256
3:  restore_list
    b       \publish
.endm

capacity:
    csel    w2, w9, w8, gt
    ldr     x10, [x20, #0x800]
    cbz     x10, 1f
    external_growth 8, publish
1:
    cmp     w2, #256
    b.ls    invalid_capacity
    cmp     w2, #4, lsl #12             // 128 KiB / 8, end of the small bins
    b.ls    publish
invalid_capacity:
    mov     w1, w21
    mov     w3, w8
    sbfiz   x4, x2, #3, #32             // original signed capacity times pointer size
    ldr     w5, [x20, #0x808]           // Num and Max before publishing the fallback
    ldr     w6, [x20, #0x80c]
    adr     x0, size_message
    bl      main_36007a4
    mov     w2, #512                    // one page, enough for the copy and append
publish:
    b       main_2b0c41c

size_message:
    .asciz  "render list growth count=%u capacity=%u rounded=%u would_bytes=%lu Num=%d Max=%u using=512"
    .balign 4, 0

capacity40:
    csel    w2, w9, w8, gt
    ldr     x10, [x20, #0x2800]
    cbz     x10, 1f
    external_growth 40, publish40
1:
    // w19 feeds the signed copy length independently of w2. The common
    // tail publishes Max and forwards w19 to the resize helper.
    cmp     w19, #256
    b.hi    bad40
    add     w10, w19, #1
    cmp     w21, w10
    b.ne    bad40
    cmp     w2, #257
    b.lo    bad40
    cmp     w2, #3276                   // floor(128 KiB / 40)
    b.ls    publish40
bad40:
    mov     w1, w19
    mov     w3, w21
    mov     w4, #40
    smull   x4, w2, w4
    adr     x0, growth_error
    bl      main_36007a4
    cmp     w19, #256
    csel    w19, w19, wzr, ls           // never copy beyond inline storage
    add     w10, w19, #1
    str     w10, [x20, #0x2808]
    mov     w2, #512
publish40:
    b       main_2b0c2f4

growth_error:
    .asciz  "render40 growth oldNum=%d capacity=%u Num=%d would_bytes=%lu using=512"
    .balign 4, 0
