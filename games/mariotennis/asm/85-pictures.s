// Mario Tennis Fever: menu pictures with smaller data than their headers say.
// Source of patches/85-pictures.ini: run scripts/o2n_cave.py on this file
// after a change.
//
// tools/host/o2n_pictures.py draws the menus' pictures again at the size the
// console shows (picture_pack = on). A picture keeps the width and height in
// its header (BRTI), because the menus measure their panes by them. The size
// of its data is in two words of the header the game does not use, +0x40 and
// +0x44: 0 in the game's own files.
//
// nro0+0x28494 makes the GPU texture of every picture from a file (nn::gfx).
// Its call at nro0+0x28504 fills the NVN texture builder (x0) from the
// header + 0x10 (x1), and comes here instead. After the game's own function
// (nro0+0xafbcc0), the builder gets the data's own size, when there is one,
// the way that function sets it: SetWidth and SetHeight, whose addresses are
// at nro0+0x190c4a0 and +0x190c4a8.
//
// The call comes through a veneer the runtime adds, so x30 is the call's
// return address, and nro0's base is x30 less 0x28508.
//! base = 0x770
//! patch = nro0+0x28504 0x942b4def bl:{pictures} Menu pictures: the texture takes its data's size
    .text
    .p2align 4
pictures:
    stp     x29, x30, [sp, #-0x30]!
    mov     x29, sp
    stp     x19, x20, [sp, #0x10]
    str     x21, [sp, #0x20]
    mov     x19, x0                 // the builder
    mov     x20, x1                 // the header + 0x10
    movz    x9, #0x8508             // nro0+0x28508
    movk    x9, #0x2, lsl #16
    sub     x21, x30, x9
    movz    x9, #0xbcc0             // nro0+0xafbcc0
    movk    x9, #0xaf, lsl #16
    add     x9, x21, x9
    blr     x9
    ldr     w1, [x20, #0x30]
    cbz     w1, 1f
    movz    x9, #0xc4a0             // nro0+0x190c4a0
    movk    x9, #0x190, lsl #16
    add     x21, x21, x9
    mov     x0, x19
    ldr     x9, [x21]               // nvnTextureBuilderSetWidth
    blr     x9
    mov     x0, x19
    ldr     w1, [x20, #0x34]
    ldr     x9, [x21, #8]           // nvnTextureBuilderSetHeight
    blr     x9
1:  ldr     x21, [sp, #0x20]
    ldp     x19, x20, [sp, #0x10]
    ldp     x29, x30, [sp], #0x30
    ret
