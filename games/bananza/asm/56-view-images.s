// Donkey Kong Bananza: a 3D view shown inside a menu takes the picture's
// size. Source of patches/56-view-images.ini: run scripts/o2n_cave.py on
// this file after a change.
//
// Some 3D layers are drawn into a picture of their own, which a menu then
// shows as a texture (the characters in the Status tab and the closet:
// 1536x1536). The game makes that picture in main+0x422ba0, for a screen
// of 1080 lines or more. Such a view may be see-through where nothing is
// drawn, and the game keeps that only when it draws straight into the
// picture: the upscaler writes a solid picture. So these views stay out of
// the upscaler (55-scene-all.s), and here their picture takes the picture's
// height over 1080 of its size. The view's own width and height are kept
// apart from the picture's, so the content stays the same. A picture no
// higher than the screen's keeps its size.
//
// main+0x422c80 (ldp s0, s1, [x19, #0x60]): sp+8 and sp+0xc the picture's
// width and height as floats, all ways into it joined; s0..s3 and w8 are
// written after.
//! base = 0xb30
//! patch = main+0x422c80 0x2d4c0660 b:{view} View images: a 3D view's own picture at the picture's size
//! scene_size = cave+0xb20 0x0 0x0 handheld.hf View images: the picture's height
    .text
    .p2align 4
view:
    ldp     s0, s1, [sp, #8]
    ldr     s2, view - 0x10         // the picture's height
    fcmp    s1, s2
    b.le    back
    mov     w8, #0x44870000         // 1080.0
    fmov    s3, w8
    fdiv    s2, s2, s3
    fmul    s0, s0, s2
    fmul    s1, s1, s2
    frinta  s0, s0
    frinta  s1, s1
    stp     s0, s1, [sp, #8]
back:
    ldp     s0, s1, [x19, #0x60]    // the replaced instruction
    b       main_422c84
