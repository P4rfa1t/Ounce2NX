    .section .text.o2n_pacga, "ax", %progbits

// The site stub owns a 32-byte frame. It saved the game's x16 and LR
// at +0/+8, with the original operands at +16/+24. Return the tag at +16.
// The C helper uses general registers only and follows AAPCS64 for x19-x29.
    .global o2n_pacga_trampoline
    .type o2n_pacga_trampoline, %function
    .balign 16
o2n_pacga_trampoline:
    sub  sp, sp, #0xb0
    stp  x0, x1, [sp, #0x00]
    stp  x2, x3, [sp, #0x10]
    stp  x4, x5, [sp, #0x20]
    stp  x6, x7, [sp, #0x30]
    stp  x8, x9, [sp, #0x40]
    stp  x10, x11, [sp, #0x50]
    stp  x12, x13, [sp, #0x60]
    stp  x14, x15, [sp, #0x70]
    stp  x16, x17, [sp, #0x80]
    stp  x18, x30, [sp, #0x90]
    mrs  x9, nzcv
    str  x9, [sp, #0xa0]

    ldp  x0, x1, [sp, #0xc0]
    adrp x2, o2n_pacga_key
    add  x2, x2, :lo12:o2n_pacga_key
    bl   o2n_pacga_compute
    str  x0, [sp, #0xc0]

    ldr  x9, [sp, #0xa0]
    msr  nzcv, x9
    ldp  x18, x30, [sp, #0x90]
    ldp  x16, x17, [sp, #0x80]
    ldp  x14, x15, [sp, #0x70]
    ldp  x12, x13, [sp, #0x60]
    ldp  x10, x11, [sp, #0x50]
    ldp  x8, x9, [sp, #0x40]
    ldp  x6, x7, [sp, #0x30]
    ldp  x4, x5, [sp, #0x20]
    ldp  x2, x3, [sp, #0x10]
    ldp  x0, x1, [sp, #0x00]
    add  sp, sp, #0xb0
    ret
    .size o2n_pacga_trampoline, . - o2n_pacga_trampoline
