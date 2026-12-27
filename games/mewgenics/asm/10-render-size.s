// Mewgenics: the render size.
// Source of patches/10-render-size.ini: run scripts/o2n_cave.py on this
// file after a change.
//
// The game lays out everything in 1920x1080 (video state +0xc10). Two
// sizes follow from it:
// - The window, which the Switch video driver makes its layer and the
//   swapchain from: two words in the data (main+0x139095c, +0x1390960)
//   that the video state's init passes to SDL_CreateWindow
//   (main+0xa42440); the window mode code (main+0xa24000) reads them too.
//   Profile patches do not reach the data, so each load of them takes the
//   picture's size instead. A fullscreen
//   window takes the display mode instead: the driver's handheld mode
//   (main+0xc43548) and the first mode it lists (main+0xc4368c) take it
//   too. Docked, the mode comes from the system.
// - The framebuffer the game draws everything into: the layout size times
//   render_scale (a double at +0xc18, 1.0 from the init at main+0xa422c0),
//   truncated. Before each frame the game reads the scale (main+0xa43878)
//   and makes the framebuffer again when its size changed (main+0xae1920
//   deletes the old one first). The present (main+0xa43ab0) copies the
//   framebuffer into the window (15-present-size.s gives the copy the
//   window's size). Here that read takes (width + 0.5) / 1920 of
//   the live scene size (the render size, or with dynamic resolution the
//   size the runtime's controller picks), and stores it for the other
//   readers. Every truncation of the scale times 1920 or 1080
//   then gives that size itself, and a new size takes effect on the next
//   frame.
//
// At the read the flags, d1, d2, d3, d5 and x20 (the video state) are
// live; d17 and x8 are free. The scale goes back in d0.

//! base = 0x10
//! size_step = 32x18
//! scene_size = main+0xa4242c 0xb9400108 0x52800008 handheld.w window: the picture's width
//! scene_size = main+0xa4243c 0xb9400129 0x52800009 handheld.h window: the picture's height
//! scene_size = main+0xa2420c 0xb9400368 0x52800008 handheld.w window mode: the picture's width
//! scene_size = main+0xa24220 0xb9400288 0x52800008 handheld.h window mode: the picture's height
//! scene_size = main+0xa24248 0xb9400369 0x52800009 handheld.w window mode: the picture's width
//! scene_size = main+0xa2424c 0xb9400288 0x52800008 handheld.h window mode: the picture's height
//! scene_size = main+0xc43548 0xd280f008 0xd2800008 handheld.w display mode: the picture's width
//! scene_size = main+0xc4354c 0xf2c08708 0xf2c00008 handheld.h display mode: the picture's height
//! scene_size = main+0xc4368c 0xd280f009 0xd2800009 handheld.w first listed mode: the picture's width
//! scene_size = main+0xc436a0 0xf2c08709 0xf2c00009 handheld.h first listed mode: the picture's height
//! patch = main+0xa43878 0xfd460e80 bl:cave+0x10 render scale: from the live scene width
//! scene_size = cave+0x8 0x0 0x0 live.lo render scale: live scene size, address low half
//! scene_size = cave+0xc 0x0 0x0 live.hi render scale: live scene size, address high half
    .text
    .p2align 4
scale:
    ldr     x8, scale - 0x8         // the live scene size's address
    ldr     x8, [x8]                // width | height << 32, read at once
    scvtf   d0, w8
    fmov    d17, #0.5
    fadd    d0, d0, d17
    mov     x8, #0x409e000000000000 // 1920.0
    fmov    d17, x8
    fdiv    d0, d0, d17
    str     d0, [x20, #0xc18]
    ret
