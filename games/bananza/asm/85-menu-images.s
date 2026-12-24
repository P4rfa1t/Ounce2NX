// Donkey Kong Bananza: menu layers drawn into an image of their own take
// the picture's size. Source of patches/85-menu-images.ini: run
// scripts/o2n_cave.py on this file after a change.
//
// The game's menus are laid out on 1920x1080 units. A pane with a
// CaptureOn or DynamicCaptureOn entry is drawn into an image first, which
// the menu then shows as a texture. The game makes two images for it:
//   main+0x14a220  the pane's own image, kept while the menu lives: the
//                  pane's size in units (+0x50, +0x54) times its
//                  CaptureScale entry, rounded
//   main+0x30b754  the image the pane is drawn into, from a pool shared by
//                  all of them: the pane's size again, or with bit 4 of
//                  its flags the pixels it covers on the screen
// So a full-screen layer takes 1920x1080 pixels twice, for a picture of
// 1280x720 at most. Here both take the picture's height over 1080 of it.
// The viewport follows the image and the projection the pane, so the
// content stays the same. An image under 1280 wide keeps its size: a small
// pane may be shown enlarged.
//
// main+0x14a338 (mov w0, #0xc0): s9 and s8 the width and height, both ways
// into it joined; s0, s1 and w0 are written after. main+0x30b7ec (cmp w26,
// #0, read by the ccmp after it): w26 and w27 the width and height, w8 the
// flags; w9, w10, s0 and s1 are written after.
//! base = 0xa10
//! patch = main+0x14a338 0x52801800 b:{kept} Menu images: a layer's own image at the picture's size
//! patch = main+0x30b7ec 0x7100035f b:{drawn} Menu images: the image it is drawn into at the picture's size
//! scene_size = cave+0xa00 0x0 0x0 handheld.hf Menu images: the picture's height
    .text
    .p2align 4
kept:
    mov     w0, #0x44a00000         // 1280.0
    fmov    s0, w0
    fcmp    s9, s0
    b.lt    kept_back
    ldr     s0, kept - 0x10         // the picture's height
    mov     w0, #0x44870000         // 1080.0
    fmov    s1, w0
    fdiv    s0, s0, s1
    fmul    s9, s9, s0
    fmul    s8, s8, s0
kept_back:
    mov     w0, #0xc0
    b       main_14a33c
drawn:
    tbnz    w8, #4, drawn_back      // the pixels on the screen already
    cmp     w26, #1280
    b.lo    drawn_back
    ldr     s0, kept - 0x10
    mov     w9, #0x44870000         // 1080.0
    fmov    s1, w9
    fdiv    s0, s0, s1
    ucvtf   s1, w26
    fmul    s1, s1, s0
    fcvtau  w26, s1
    ucvtf   s1, w27
    fmul    s1, s1, s0
    fcvtau  w27, s1
drawn_back:
    cmp     w26, #0
    b       main_30b7f0
