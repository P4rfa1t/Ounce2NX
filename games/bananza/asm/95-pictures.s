// Donkey Kong Bananza: menu pictures with smaller data than their headers
// say. Source of patches/95-pictures.ini: run scripts/o2n_cave.py on this
// file after a change.
//
// tools/host/o2n_pictures.py draws the menus' pictures again at the size the
// console shows (pictures.pack, picture_pack = on). A picture keeps the
// width and height in its header (BRTI), because the menus measure their
// panes and window frames by them. The size of its data is in two words of
// the header the game does not use, +0x40 and +0x44: 0 in the game's own
// files.
//
// main+0x1f0fdc makes the GPU texture of every picture from a file: x23 is
// the header + 0x10, sp the NVN texture builder, and main+0x848100 has just
// filled it in from the header. Here the builder gets the data's own size,
// when there is one, the way that function sets it: SetWidth through the
// pointer at main+0x24599a0, SetHeight at main+0x24fcad8.
//
// main+0x1f1054 (ldr x1, [x22]): x8 is main+0x2459000 and stays so, x0 and
// x1 are written after, x9 and x10 are free.
//! base = 0xad0
//! patch = main+0x1f1054 0xf94002c1 b:{pictures} Menu pictures: the texture takes its data's size
    .text
    .p2align 4
pictures:
    ldp     w9, w10, [x23, #0x30]
    cbz     w9, pictures_back
    stp     x8, x10, [sp, #-16]!
    ldr     x8, [x8, #0x9a0]
    ldr     x8, [x8]                // nvnTextureBuilderSetWidth
    add     x0, sp, #16
    mov     w1, w9
    blr     x8
    ldp     x8, x1, [sp]
    add     x8, x8, #0xa3, lsl #12
    ldr     x8, [x8, #0xad8]        // nvnTextureBuilderSetHeight
    add     x0, sp, #16
    blr     x8
    ldp     x8, xzr, [sp], #16
pictures_back:
    ldr     x1, [x22]
    b       main_1f1058
