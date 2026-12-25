// Donkey Kong Bananza: the render resolution in every 3D scene.
// Source of patches/55-scene-all.ini: run scripts/o2n_cave.py on this
// file after a change.
//
// Each 3D scene has its own render pipeline and its own NDSR settings
// (the object at its upscale pass+0x2b0: +0 on, +4 view mask, +8 the
// maximum, +0xc the rate, +0x18 the rate table). The game's controller
// (patches/50-scene-rate.ini) sets them for the play scene only, so the
// map, a scene of its own made when it opens, kept NDSR off: its 3D view
// was drawn at the full picture with no upscale (its pipeline's config byte
// +0x930 is 1, its settings' on byte 0, view 0 in the mask).
//
// Here the render size function of a view (main+0x422ccc, at the read of
// the settings, main+0x422d9c) sets the settings of any other scene the
// way the controller sets the play scene's: the rate from the live scene
// size (the smallest entry of the scene's own table at or above the
// picture over the live size, or past the maximum the largest entry at or
// under it) and NDSR on. Then the render size, the upscale pass and the
// upscale or copy choice (main+0x3230e8) of that frame all see it, and
// the upscale goes through the same shader swaps (patches/40-upscaling.ini).
// A live size of the picture or more turns NDSR off again. Settings the
// code took over are marked by bit 31 of the view mask cleared (no view
// has that index); the play scene's, set by the controller, keep the bit
// and are left alone. Only views at least 640 wide: a small 3D view (a UI
// model) stays as the game draws it. So does a layer with a picture of its
// own (its byte +0x1fa): it may be see-through, which the upscaler does not
// keep (56-view-images.s gives that picture its size). A table the game has
// not filled yet leaves the settings as they are.
//
// Registers at main+0x422d9c: x0 the upscale pass, w3 the view, s9 and s8
// the view's full width and height, x27 the layer (from the only caller,
// main+0x422a80); x8, x9, w6, s0, s1 are read after.
// x10..x14 and s2..s7 are free there (set again before they are read).

//! base = 0x890
//! patch = main+0x422d9c 0xf9415800 b:cave+0x88c Render resolution: every 3D scene
//! scene_size = cave+0x880 0x0 0x0 live.lo every 3D scene: live scene size, address low half
//! scene_size = cave+0x884 0x0 0x0 live.hi every 3D scene: live scene size, address high half
//! scene_size = cave+0x88c 0x0 0x5280000a handheld.w every 3D scene: the picture's width in w10
    .text
    .p2align 4
scene:
    // Entered at cave+0x88c, which put the picture's width into w10.
    ldr     x0, [x0, #688]          // the replaced instruction: the settings
    ldrb    w11, [x27, #0x1fa]
    cbnz    w11, back               // a picture of its own: the game's own
    mov     w11, #0x44200000        // 640.0
    fmov    s2, w11
    fcmp    s9, s2
    b.lt    back                    // a small view: the game's own
    ldr     w11, [x0, #4]
    ldrb    w12, [x0]
    cbz     w12, take               // NDSR off: take the settings over
    tbnz    w11, #31, back          // on and not taken: the play scene's
take:
    ldr     x13, scene - 0x10       // the live scene size's address
    ldr     x13, [x13]
    mov     w13, w13                // its width
    cbz     w13, back               // none (cannot happen)
    cmp     w13, w10
    b.hs    full                    // the picture or more
    ucvtf   s3, w10
    ucvtf   s4, w13
    fdiv    s3, s3, s4              // the rate asked for
    ldr     s4, [x0, #8]            // the maximum
    ldr     x13, [x0, #24]          // the table
    cbz     x13, back
    ldr     w10, [x13, #36]         // its count, at most 9
    mov     w14, #9
    cmp     w10, w14
    csel    w10, w10, w14, ls
    cbz     w10, back               // not filled yet
    ldr     s5, [x13], #4           // entry 0
    fcmp    s5, s3
    b.ge    store                   // at or above the rate
next:
    subs    w10, w10, #1
    b.eq    store                   // the last entry
    ldr     s6, [x13], #4
    fcmp    s6, s4
    b.gt    store                   // over the maximum: the one before
    fmov    s5, s6
    fcmp    s5, s3
    b.lt    next
store:
    str     s5, [x0, #12]           // the rate
    and     w11, w11, #0x7fffffff   // taken over
    str     w11, [x0, #4]
    mov     w12, #1
    strb    w12, [x0]               // NDSR on
back:
    b       main_422da0
full:
    cbz     w12, back               // off already
    strb    wzr, [x0]               // NDSR off: the scene at the picture
    b       main_422da0
