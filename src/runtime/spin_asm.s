// Spin sleep: where a module's counter of failed compare-and-swaps goes at
// the tries the runtime looks at (o2n/spinsleep.h, rewrite.c k_spin_count).

    .section .text.o2n_spin, "ax", %progbits

// Jumped to from the counter, with
//   sp       the counter's frame: x0..x3 as the stub had them (32 bytes), then
//            the stub's call of the counter: the game's x30, the address, the
//            value found (32 bytes), then the registers the stub saved,
//   [sp-32]  the counter's state (O2nSpinState),
//   x30      where the stub goes on,
// and every register but x0..x3 as the stub had it. Returns into the stub with
// every register as the stub had it, the vector ones too: the stub stands for
// one instruction, so the game may hold something in each of them. The kernel
// keeps only q8..q15 of those over an SVC, and the C code uses none of them.
// The counter is flagless. Save the game's NZCV across the slow path.
    .global o2n_spin_entry
    .type o2n_spin_entry, %function
    .balign 16
o2n_spin_entry:
    sub  sp, sp, #0x140             // O2nSpinFrame (spinsleep.c), the state its end
    stp  x8, x9, [sp, #0x40]
    stp  x10, x11, [sp, #0x50]
    stp  x12, x13, [sp, #0x60]
    stp  x14, x15, [sp, #0x70]
    stp  x16, x18, [sp, #0x80]
    stp  x30, x17, [sp, #0x90]
    stp  x19, x20, [sp, #0xA0]      // x19..x28: read only, C code keeps them
    stp  x21, x22, [sp, #0xB0]
    stp  x23, x24, [sp, #0xC0]
    stp  x25, x26, [sp, #0xD0]
    stp  x27, x28, [sp, #0xE0]
    stp  x29, x30, [sp, #0xF0]      // a frame record, for the reports
    mrs  x3, nzcv
    str  x3, [sp, #0x138]          // O2nSpinState.nzcv
    stp  x4, x5, [sp, #0x100]
    stp  x6, x7, [sp, #0x110]
    add  x29, sp, #0xF0
    mov  x0, sp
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
    bl   o2n_spin_wait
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
    ldr  x29, [sp, #0xF0]
    ldp  x6, x7, [sp, #0x110]
    ldp  x4, x5, [sp, #0x100]
    ldp  x30, x17, [sp, #0x90]
    ldp  x16, x18, [sp, #0x80]
    ldp  x14, x15, [sp, #0x70]
    ldp  x12, x13, [sp, #0x60]
    ldp  x10, x11, [sp, #0x50]
    ldp  x8, x9, [sp, #0x40]
    ldr  x3, [sp, #0x138]
    msr  nzcv, x3
    add  sp, sp, #0x140
    ldp  x2, x3, [sp, #16]          // the counter's own end
    ldp  x0, x1, [sp], #32
    ret
    .size o2n_spin_entry, . - o2n_spin_entry
