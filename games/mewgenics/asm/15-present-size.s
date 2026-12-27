// Mewgenics: where the present copies the picture.
// Source of patches/15-present-size.ini: run scripts/o2n_cave.py on this
// file after a change.
//
// The present (main+0xa43ab0) queues a step (main+0xa48650) that copies the
// framebuffer into the window (main+0xae1f60, then glBlitFramebuffer at
// main+0xa27a60 and SDL_BlitGPUTexture into the swapchain texture). With
// MSAA it copies a resolved copy of the framebuffer, unless the two have
// the same size: then it resolves straight into the swapchain texture. The
// place it passes is the layout's size, 1920x1080 at 0,0 (with +0xbc7 set,
// the window's shape fitted into 1920x1080 and centred). The swapchain has
// the window's size in pixels (SDL_GetWindowSizeInPixels, main+0xc21860,
// read when the graphics backend makes it, main+0xc40a60), which the window
// lines of 10-render-size.s make the picture's, and the backend skips a
// copy that does not fit in its texture (main+0xc3be70: "texture region is
// out of bounds"), so nothing would reach the screen.
// Here the step's call gets the window's whole size, read the same way:
// 0,0 and the window's width and height in pixels. Should SDL give no
// size, the game's own stays.
//
// The copy also reads the window's sample count, which the game's GL layer
// asks SDL once at start (main+0xa42640) and maps through a table
// (main+0xe92570: SDL's one sample becomes 1, where GL gives 0 for a
// window without multisampling). With 1, a framebuffer below the window's
// size is first resolved, then enlarged into a third buffer of the window's
// size (main+0xae1e40), then copied 1:1 into the window. Here the copy
// reads 0, as in GL: a framebuffer below the window's size is enlarged
// straight into the window with a filtered copy (resolved first with
// MSAA), where the runtime's upscalers and FXAA take it (40-upscaling.ini);
// one at the window's size is copied, or resolved, straight into it. Only
// this copy reads the count.
//
// At the call x0 (the framebuffer) is set, w1..w4 are the place and x20
// is the video state (the SDL window at +0xbf8). The stub branches on, so
// the call returns to the step.

//! base = 0x80
//! patch = main+0xa4871c 0x94026611 bl:{present} present: the copy fills the window
//! patch = main+0xae1fa4 0xb9400108 0x2a1f03e8 present: the window has no multisampling (0)
    .text
    .p2align 4
present:
    stp     x29, x30, [sp, #-32]!
    mov     x29, sp
    str     x0, [sp, #16]           // the framebuffer
    stp     w3, w4, [sp, #24]       // the game's size, kept if SDL gives none
    ldr     x0, [x20, #0xbf8]       // the SDL window
    add     x1, sp, #24
    add     x2, sp, #28
    bl      main_c21860             // SDL_GetWindowSizeInPixels
    ldr     x0, [sp, #16]
    ldp     w3, w4, [sp, #24]
    ldp     x29, x30, [sp], #32
    mov     w1, wzr                 // x
    mov     w2, wzr                 // y
    b       main_ae1f60             // the framebuffer's copy into the window
