// Pokopia: menu pictures whose data is smaller than their size says. Source
// of patches/85-pictures.ini: run scripts/o2n_cave.py on this file after a
// change.
//
// tools/host/o2n_g1t.py draws the menus' whole pictures again at the size the
// console shows (picture_pack = on). Such a G1T file has an extended header of
// 0x14 bytes, which ends with the data's width and height: the game's loader
// makes the texture by them. Its header (x3) still names the picture's own size,
// as log2 of the width (byte 2, low half) and the height (high half). The game's
// own files have an extended header of 0xc bytes.
//
// main+0x179cbbc calls main+0x17985a0, which writes a texture's data, and comes
// here instead. Afterwards the texture's object (x2) gets the picture's own
// width (+0x30) and height (+0x32), because the menus measure by them.
//! base = 0xc50
//! patch = main+0x179cbbc 0x97ffee79 bl:{pictures} Menu pictures: the menus see the picture's own size
    .text
    .p2align 4
pictures:
    stp     x29, x30, [sp, #-0x30]!
    mov     x29, sp
    stp     x2, x3, [sp, #0x10]
    str     x4, [sp, #0x20]         // the extended header
    bl      main_17985a0
    ldr     x4, [sp, #0x20]
    ldp     x2, x3, [sp, #0x10]
    ldr     w8, [x4]
    cmp     w8, #0x14
    b.ne    1f
    ldrb    w8, [x3, #2]
    mov     w9, #1
    and     w10, w8, #0xf
    lsr     w8, w8, #4
    lsl     w10, w9, w10
    lsl     w8, w9, w8
    strh    w10, [x2, #0x30]
    strh    w8, [x2, #0x32]
1:  ldp     x29, x30, [sp], #0x30
    ret
