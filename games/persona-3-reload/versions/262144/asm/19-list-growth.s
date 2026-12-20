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

    .text
append:
    ldrsw   x20, [x19, #0x808]
    cmp     x20, #256
    b.lo    resume                      // unsigned, so negative Num also needs checking
    ldr     x8, [x19, #0x800]
    cbnz    x8, resume                  // external lists may grow arbitrarily
    b.ne    invalid_count
    str     w20, [x19, #0x80c]          // full inline list must take the growth path
resume:
    b       main_2b0c1dc

invalid_count:
    // Never copy past inline storage or use the damaged index for the final
    // store. Restart only this pass's list. Its aggregate at [x9+x10] already
    // includes the current item. Keep just that item's contribution.
    ldrh    w8, [x3, #0xc]
    str     w8, [x9, x10]
    mov     w1, w24
    mov     w2, w20
    ldr     w3, [x19, #0x80c]
    adr     x0, reset_message
    bl      main_36007a4
    mov     w20, wzr
    mov     w8, #256
    str     w8, [x19, #0x80c]
    b       main_2b0c1dc

capacity:
    // Reproduce the original selection, including its INT_MAX overflow
    // sentinel for external lists. The inline transition needs 257 slots.
    csel    w2, w9, w8, gt
    ldr     x10, [x20, #0x800]
    cbnz    x10, publish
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

reset_message:
    .asciz  "render list reset pass=%u count=%d capacity=%u"
size_message:
    .asciz  "render list growth count=%u capacity=%u rounded=%u would_bytes=%lu Num=%d Max=%u using=512"
    .balign 4, 0

// Both callers increment Num immediately after the replaced load. Restore
// Max at the full boundary so the unsigned inline limit cannot be bypassed.
pass40:
    ldr     w1, [x21, #0x2808]
    cmp     w1, #256
    b.lo    pass_resume
    ldr     x8, [x21, #0x2800]
    cbnz    x8, pass_resume
    b.eq    pass_full
    ldr     w2, [x21, #0x280c]
    mov     w3, w24
    adr     x0, pass_error
    bl      main_36007a4
    mov     w1, wzr
pass_full:
    mov     w8, #256
    str     w8, [x21, #0x280c]
pass_resume:
    b       main_2b0c13c

stack40:
    ldrsw   x27, [sp, #0x2980]
    cmp     x27, #256
    b.lo    stack_resume
    ldr     x12, [sp, #0x2978]
    cbnz    x12, stack_resume
    b.eq    stack_full
    // x8..x11 and x13 feed the next item. The caller keeps x27 across
    // growth instead of reloading the index from Num.
    mov     w1, w27
    ldr     w2, [sp, #0x2984]
    stp     x8, x9, [sp, #-48]!
    stp     x10, x11, [sp, #16]
    stp     x13, x30, [sp, #32]
    adr     x0, stack_error
    bl      main_36007a4
    ldp     x13, x30, [sp, #32]
    ldp     x10, x11, [sp, #16]
    ldp     x8, x9, [sp], #48
    mov     x27, xzr
stack_full:
    mov     w12, #256
    str     w12, [sp, #0x2984]
stack_resume:
    b       main_2c4291c

capacity40:
    csel    w2, w9, w8, gt
    ldr     x10, [x20, #0x2800]
    cbnz    x10, publish40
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

pass_error:
    .asciz  "render40 pass reset count=%d Max=%u pass=%u"
stack_error:
    .asciz  "render40 stack reset count=%d Max=%u"
growth_error:
    .asciz  "render40 growth oldNum=%d capacity=%u Num=%d would_bytes=%lu using=512"
    .balign 4, 0
