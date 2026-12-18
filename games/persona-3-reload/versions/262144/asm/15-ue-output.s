// Sage's initial width/height globals feed the display metrics at
// +1c21874 and +1c240dc. The NVN viewport constructor passes w1/w2
// to +402ffa0 before the crop path can run. Its loop copies the pair
// into both texture descriptors (+403023c, +40302b4) before SetTextures.
// Keep generic texture creation (including movie surfaces) unchanged.
// +402780c is the return PC after the shared texture init call.
// +29f926c gets the desired extent from +2ad05a0 (view rectangles).
// +29f94f0 takes maxima over recent requests. Clamping there would
// leave capture viewports larger than their backing images.
// The other explicit w2/w3 pair at +1fb3de0/+1fb3de8 belongs to
// LongGPUTask (+1fb3ef8), outside the output path.
//! base = 0x100
//! option = output:1080 off Output target: 1080p (Original)
//! option = output:720 on Output target: 720p (Recommended, -100 MiB)
//! note = output:720 Estimated memory saving. UI and scene composition use 1280x720.
//! note = output:1080 Keep the game's original output and UI resolution.
//! option = camp_rt:game on Camp capture: Follow output
//! option = camp_rt:540 off Camp capture: 960x540
//! note = camp_rt:540 Only reduce RT_UI_CampSceneCapture2D. Other captures follow the output target.
//! patch = @camp_rt:540 cave+0x10 0x0 0x1 Enable Camp capture override
//! patch = @output:720 cave+0x8 0x0 0x500 Output width shared with the scene fraction
//! patch = @output:720 cave+0xc 0x0 0x2d0 Output height
//! patch = @output:720 main+0x3b9d550 0xfd400900 b:{packed} Packed system resolution
//! patch = @output:720 main+0x3b9d5ec 0xb9400ff5 b:{parsed} Parsed system resolution
//! patch = @output:720 main+0x1825ad8 0x5280f008 0x5280a008 Sage initial display width
//! patch = @output:720 main+0x1825ae4 0x52808708 0x52805a08 Sage initial display height
//! patch = @output:720 main+0x402ff68 0x2a1403e1 0x5280a001 Initial NVN viewport width
//! patch = @output:720 main+0x402ff6c 0x2a1303e2 0x52805a02 Initial NVN viewport height
// SceneCapture2D can grow the scene pool to the size of its target.
// Match only 1920x1080 UTextureRenderTarget2D assets (including RT_Temp0..3
// and RT_Capture) and runtime requests. Movie surfaces use a separate path.
//! patch = main+0x3b72e1c 0xb9418008 b:{rt_postload} Render target asset size
//! patch = @output:720 main+0x3b723a8 0xb9018001 b:{rt_init_custom} Render target InitCustomFormat
//! patch = @output:720 main+0x3b72404 0xb9018001 b:{rt_init} Render target InitAutoFormat
//! patch = main+0x3b72440 0xb9418008 b:{rt_resize} Render target resize request
// Four game call sites also pass explicit dimensions via +b2e61c.
//! patch = @output:720 main+0xb2e018 0x5280f001 0x5280a001 Game render target 1 width
//! patch = @output:720 main+0xb2e01c 0x52808702 0x52805a02 Game render target 1 height
//! patch = @output:720 main+0xb2e0d0 0x5280f001 0x5280a001 Game render target 2 width
//! patch = @output:720 main+0xb2e0d4 0x52808702 0x52805a02 Game render target 2 height
//! patch = @output:720 main+0xb2e180 0x5280f001 0x5280a001 Game render target 3 width
//! patch = @output:720 main+0xb2e184 0x52808702 0x52805a02 Game render target 3 height
//! patch = @output:720 main+0xb2e230 0x5280f001 0x5280a001 Game render target 4 width
//! patch = @output:720 main+0xb2e234 0x52808702 0x52805a02 Game render target 4 height
// packed starts at cave+0x100. The shared dimensions are at +0x8 and +0xc.
packed:
    .set output_width, packed-0xf8
    .set output_height, packed-0xf4
    .set camp_enabled, packed-0xf0
    ldr d0, output_width
    b main_3b9d554
parsed:
    // Preserve parsed window mode and the flags for cinc.
    ldr w21, output_width
    ldr w20, output_height
    b main_3b9d5f0
// Both hooks also run at original output, where output_width is zero.
// x10 is live across PostLoad. Only use caller-saved x11/x12 as scratch.
.macro try_camp width, height, done
    ldr w11, camp_enabled
    cbz w11, 9f
    ldr x11, [x0, #0x68]
    ldr x12, camp_guid
    cmp x11, x12
    b.ne 9f
    ldr x11, [x0, #0x70]
    ldr x12, camp_guid+8
    cmp x11, x12
    b.ne 9f
    ldr \width, camp_width
    ldr \height, camp_height
    b \done
9:
.endm

rt_postload:
    ldr w8, [x0, #0x180]
    cmp w8, #1920
    b.ne post_done
    ldr w9, [x0, #0x184]
    cmp w9, #1080
    b.ne post_done
    try_camp w8, w9, post_store
    ldr w11, output_width
    cbz w11, post_done
    mov w8, w11
    ldr w9, output_height
post_store:
    str w8, [x0, #0x180]
    str w9, [x0, #0x184]
post_done:
    b main_3b72e20

rt_resize:
    cmp w1, #1920
    b.ne resize_720
    cmp w2, #1080
    b.ne resize_done
    ldr w11, output_width
    cbz w11, resize_camp
    mov w1, w11
    ldr w2, output_height
    b resize_camp
resize_720:
    cmp w1, #1280
    b.ne resize_done
    cmp w2, #720
    b.ne resize_done
resize_camp:
    try_camp w1, w2, resize_done
resize_done:
    ldr w8, [x0, #0x180]
    b main_3b72444

.macro map_rt_size
    cmp w1, #1920
    b.ne 1f
    cmp w2, #1080
    b.ne 1f
    ldr w1, output_width
    ldr w2, output_height
1:
.endm

rt_init:
    map_rt_size
    str w1, [x0, #0x180]
    b main_3b72408
rt_init_custom:
    // Keep w3/w4 (format/gamma), w8 (0x10001) and w9 (flags) live.
    // The original width check at +3b723c0 overwrites NZCV.
    map_rt_size
    str w1, [x0, #0x180]
    b main_3b723ac

    .balign 16
camp_guid:
    .quad 0x41ece6536857ac38, 0x99fc3c985dcf49b8
camp_width:
    .word 960
camp_height:
    .word 540
