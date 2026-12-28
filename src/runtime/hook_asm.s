// Shared entries for functions the runtime replaces but does not implement.
// See include/o2n/hook.h and include/o2n/gfx.h.

    .section .text.o2n_hook, "ax", %progbits

// Reached from a hook veneer (include/o2n/hook.h) with w17 = hook index and
// x30/x29 still the game caller's. Never returns.
    .global o2n_hook_missing_entry
    .type o2n_hook_missing_entry, %function
    .balign 16
o2n_hook_missing_entry:
    mov  w0, w17
    mov  x1, x30
    mov  x2, x29
    b    o2n_hook_missing
    .size o2n_hook_missing_entry, . - o2n_hook_missing_entry

// NVN functions the game looked up and the runtime does not implement: one
// 8-byte stub per looked-up name (gfx.c hands out stub i for name i).
    .global o2n_nvn_missing_stubs
    .type o2n_nvn_missing_stubs, %function
    .balign 16
o2n_nvn_missing_stubs:
    .set stub_index, 0
    .rept 1024              // O2N_NVN_STUBS
    movz w17, #stub_index
    b    o2n_nvn_missing_entry
    .set stub_index, stub_index + 1
    .endr
    .size o2n_nvn_missing_stubs, . - o2n_nvn_missing_stubs

o2n_nvn_missing_entry:
    mov  w0, w17
    mov  x1, x30
    mov  x2, x29
    b    o2n_nvn_missing

// The game's debug print (include/o2n/gamelog.h), reached from its hook
// veneer with the game's call still in place: x0 the format, x1..x7 and the
// caller's stack the arguments, x19..x28 the caller's callee-saved values.
    .global o2n_game_log_entry
    .type o2n_game_log_entry, %function
    .balign 16
o2n_game_log_entry:
    stp  x29, x30, [sp, #-0xa0]!
    mov  x29, sp
    stp  x1, x2, [sp, #0x10]
    stp  x3, x4, [sp, #0x20]
    stp  x5, x6, [sp, #0x30]
    str  x7, [sp, #0x40]
    stp  x19, x20, [sp, #0x48]
    stp  x21, x22, [sp, #0x58]
    stp  x23, x24, [sp, #0x68]
    stp  x25, x26, [sp, #0x78]
    stp  x27, x28, [sp, #0x88]
    add  x1, sp, #0x10          // x1..x7
    add  x2, sp, #0x48          // x19..x28
    mov  x3, x30                // the game's return address
    add  x4, sp, #0xa0          // the caller's sp: its stack arguments
    bl   o2n_game_log_frame
    ldp  x29, x30, [sp], #0xa0
    ret
    .size o2n_game_log_entry, . - o2n_game_log_entry

// A probe (include/o2n/gamelog.h), reached by blr from its veneer
// (include/o2n/hook.h) with w17 = probe index and the game's x16, x17, x30
// at [sp], [sp, #8], [sp, #16]. Calls o2n_probe_frame(index, regs) with
// regs[0..30] the game's x0..x30 and regs[31] its sp; returns with every
// register but x16, x17, x30 (the veneer restores those) and the flags as
// they were. The vector registers C code may change (q0..q7, q16..q31: the
// logging's memcpy uses them) are kept too: a probe can sit where the game
// holds floats in them.
    .global o2n_probe_entry
    .type o2n_probe_entry, %function
    .balign 16
o2n_probe_entry:
    sub  sp, sp, #0x110
    stp  x0, x1, [sp, #0x00]
    stp  x2, x3, [sp, #0x10]
    stp  x4, x5, [sp, #0x20]
    stp  x6, x7, [sp, #0x30]
    stp  x8, x9, [sp, #0x40]
    stp  x10, x11, [sp, #0x50]
    stp  x12, x13, [sp, #0x60]
    stp  x14, x15, [sp, #0x70]
    ldp  x0, x1, [sp, #0x110]   // the game's x16, x17
    stp  x0, x1, [sp, #0x80]
    stp  x18, x19, [sp, #0x90]
    stp  x20, x21, [sp, #0xa0]
    stp  x22, x23, [sp, #0xb0]
    stp  x24, x25, [sp, #0xc0]
    stp  x26, x27, [sp, #0xd0]
    stp  x28, x29, [sp, #0xe0]
    ldr  x0, [sp, #0x120]       // the game's x30
    add  x1, sp, #0x130         // the game's sp, above the veneer's 32 bytes
    stp  x0, x1, [sp, #0xf0]
    mrs  x0, nzcv
    stp  x0, x30, [sp, #0x100]
    sub  sp, sp, #0x180
    stp  q0, q1, [sp, #0x000]
    stp  q2, q3, [sp, #0x020]
    stp  q4, q5, [sp, #0x040]
    stp  q6, q7, [sp, #0x060]
    stp  q16, q17, [sp, #0x080]
    stp  q18, q19, [sp, #0x0a0]
    stp  q20, q21, [sp, #0x0c0]
    stp  q22, q23, [sp, #0x0e0]
    stp  q24, q25, [sp, #0x100]
    stp  q26, q27, [sp, #0x120]
    stp  q28, q29, [sp, #0x140]
    stp  q30, q31, [sp, #0x160]
    mov  w0, w17
    add  x1, sp, #0x180
    bl   o2n_probe_frame
    ldp  q0, q1, [sp, #0x000]
    ldp  q2, q3, [sp, #0x020]
    ldp  q4, q5, [sp, #0x040]
    ldp  q6, q7, [sp, #0x060]
    ldp  q16, q17, [sp, #0x080]
    ldp  q18, q19, [sp, #0x0a0]
    ldp  q20, q21, [sp, #0x0c0]
    ldp  q22, q23, [sp, #0x0e0]
    ldp  q24, q25, [sp, #0x100]
    ldp  q26, q27, [sp, #0x120]
    ldp  q28, q29, [sp, #0x140]
    ldp  q30, q31, [sp, #0x160]
    add  sp, sp, #0x180
    ldp  x0, x30, [sp, #0x100]
    msr  nzcv, x0
    ldp  x0, x1, [sp, #0x00]
    ldp  x2, x3, [sp, #0x10]
    ldp  x4, x5, [sp, #0x20]
    ldp  x6, x7, [sp, #0x30]
    ldp  x8, x9, [sp, #0x40]
    ldp  x10, x11, [sp, #0x50]
    ldp  x12, x13, [sp, #0x60]
    ldp  x14, x15, [sp, #0x70]
    ldr  x18, [sp, #0x90]
    add  sp, sp, #0x110
    ret
    .size o2n_probe_entry, . - o2n_probe_entry

// The SDK's memset, from its hook veneer (include/o2n/zerofill.h): zero fills
// of at least 0x20000 bytes go to o2n_zero_fill while it is on; o2n_memset_fill
// does every other call in the SDK's place.
    .global o2n_memset_entry
    .type o2n_memset_entry, %function
    .balign 16
o2n_memset_entry:
    cmp  x2, #0x20, lsl #12     // O2N_ZERO_FILL_MIN
    b.lo o2n_memset_fill
    tst  w1, #0xff
    b.ne o2n_memset_fill
    adrp x16, g_o2n_zero_fill
    ldr  w16, [x16, :lo12:g_o2n_zero_fill] // on
    cbz  w16, o2n_memset_fill
    b    o2n_zero_fill
    .size o2n_memset_entry, . - o2n_memset_entry

// o2n_memset_fill(dst, c, n): memset. The SDK's takes ten branches and more
// to its loop and fills 32 bytes a round. Here the ends are written first, up
// to 64 bytes each, one over the other in a short fill; a loop over whole
// cache lines writes what is left, zeros with dc zva where the CPU lets
// programs use it. Changes x8..x11 only, no FP register.
    .global o2n_memset_fill
    .type o2n_memset_fill, %function
    .balign 64
o2n_memset_fill:
    and  w8, w1, #0xff
    add  x9, x0, x2             // the end
    orr  w8, w8, w8, lsl #8
    cmp  x2, #16
    orr  w8, w8, w8, lsl #16
    orr  x8, x8, x8, lsl #32
    b.lo 4f
    stp  x8, x8, [x0]
    stp  x8, x8, [x9, #-16]
    cmp  x2, #32
    b.ls 3f
    stp  x8, x8, [x0, #16]
    stp  x8, x8, [x9, #-32]
    cmp  x2, #64
    b.ls 3f
    stp  x8, x8, [x0, #32]
    stp  x8, x8, [x0, #48]
    stp  x8, x8, [x9, #-64]
    stp  x8, x8, [x9, #-48]
    cmp  x2, #128
    b.ls 3f
    add  x10, x0, #64
    sub  x11, x9, #64
    and  x10, x10, #~63         // the first line not written whole
    sub  x11, x11, x10          // bytes up to the last 64: at least 1
    cbnz x8, 1f
    cmp  x2, #256
    b.lo 1f
    adrp x8, g_o2n_zero_fill
    ldr  w8, [x8, :lo12:g_o2n_zero_fill + 4] // zva
    cbnz w8, 2f
    mov  x8, #0
1:  stp  x8, x8, [x10]
    stp  x8, x8, [x10, #16]
    subs x11, x11, #64
    stp  x8, x8, [x10, #32]
    stp  x8, x8, [x10, #48]
    add  x10, x10, #64
    b.hi 1b
    ret
2:  dc   zva, x10
    subs x11, x11, #64
    add  x10, x10, #64
    b.hi 2b
3:  ret
4:  tbz  w2, #3, 5f            // 8..15
    str  x8, [x0]
    stur x8, [x9, #-8]
    ret
5:  tbz  w2, #2, 6f            // 4..7
    str  w8, [x0]
    stur w8, [x9, #-4]
    ret
6:  cbz  x2, 3b
    strb w8, [x0]               // 1..3
    tbz  w2, #1, 3b
    sturh w8, [x9, #-2]
    ret
    .size o2n_memset_fill, . - o2n_memset_fill

// The SDK's StandardAllocator::Free(this, p) (o2n/freedrop.h): a page-aligned
// block, while the drop is on, goes to o2n_free_drop first; then the original
// Free at its second instruction, with this, p and the return address as
// they came.
    .global o2n_free_entry
    .type o2n_free_entry, %function
    .balign 16
o2n_free_entry:
    adrp x16, g_o2n_free_drop
    add  x16, x16, :lo12:g_o2n_free_drop
    ldr  w17, [x16, #8]         // on
    cbz  w17, 1f
    cbz  x1, 1f
    tst  x1, #0xfff
    b.ne 1f
    stp  x29, x30, [sp, #-32]!
    mov  x29, sp
    stp  x0, x1, [sp, #16]
    bl   o2n_free_drop
    ldp  x0, x1, [sp, #16]
    ldp  x29, x30, [sp], #32
    adrp x16, g_o2n_free_drop
    add  x16, x16, :lo12:g_o2n_free_drop
1:  ldr  x17, [x16]             // body
    br   x17
    .size o2n_free_entry, . - o2n_free_entry
