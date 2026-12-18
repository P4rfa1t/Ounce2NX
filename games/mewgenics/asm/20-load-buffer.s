// Mewgenics: the Flash files' load buffer.
// Source of patches/20-load-buffer.ini: run scripts/o2n_cave.py on this
// file after a change.
//
// The game loads each Flash file (pswfs/*.pswf, LZ4 inside) by reading it
// whole into one buffer it keeps for the whole run, as large as the largest
// file (168 MB), and unpacking it from there into a block of its own
// (main+0xaac2a0: read at +0xaac774, unpack at +0xaac7a4). The buffer then
// holds packed data no one reads again, which neither the zero-page reclaim
// nor RAM compression can take.
//
// Here, after each unpack, the buffer is swapped for a fresh one of the same
// size (malloc first; when it fails, the old buffer stays) and the old one
// is freed, which gives its memory back at once (large frees, o2n/freedrop.h).
// The new buffer costs memory only where the next file is read into it.
//
// At the call x24 holds the address of the game's buffer pointer and w23
// the buffer's size (both kept across calls); the unpack's result goes back
// in x0.

//! base = 0x40
//! patch = main+0xaac7a4 0x9402d65b bl:cave+0x40 load buffer: unpack, then a fresh buffer
    .text
    .p2align 4
swap:
    stp     x29, x30, [sp, #-32]!
    mov     x29, sp
    stp     x19, x20, [sp, #16]
    bl      main_b62110             // the unpack
    mov     x19, x0
    mov     w0, w23                 // the buffer's size
    bl      main_dcedb0             // malloc
    cbz     x0, 1f
    mov     x20, x0
    ldr     x0, [x24]               // the old buffer
    bl      main_dcee00             // free
    str     x20, [x24]
1:  mov     x0, x19
    ldp     x19, x20, [sp, #16]
    ldp     x29, x30, [sp], #32
    ret
