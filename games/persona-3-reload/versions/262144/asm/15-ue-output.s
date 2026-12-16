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
//! patch = @output:720 cave+0x8 0x0 0x500 Output width shared with the scene fraction
//! patch = @output:720 cave+0xc 0x0 0x2d0 Output height
//! patch = @output:720 main+0x3b9d550 0xfd400900 b:{packed} Packed system resolution
//! patch = @output:720 main+0x3b9d5ec 0xb9400ff5 b:{parsed} Parsed system resolution
//! patch = @output:720 main+0x1825ad8 0x5280f008 0x5280a008 Sage initial display width
//! patch = @output:720 main+0x1825ae4 0x52808708 0x52805a08 Sage initial display height
//! patch = @output:720 main+0x402ff68 0x2a1403e1 0x5280a001 Initial NVN viewport width
//! patch = @output:720 main+0x402ff6c 0x2a1303e2 0x52805a02 Initial NVN viewport height
// Four explicit game render targets bypass the display metrics.
// +b2e61c forwards w1/w2 to +3b72400 (SizeX/SizeY at +180/+184).
// RT_Temp0..3 and RT_Capture (+b2e318..+b2e458) pass asset paths
// to +b2e4a0, not dimensions. Their consumers need a separate UV audit.
//! patch = @output:720 main+0xb2e018 0x5280f001 0x5280a001 Game render target 1 width
//! patch = @output:720 main+0xb2e01c 0x52808702 0x52805a02 Game render target 1 height
//! patch = @output:720 main+0xb2e0d0 0x5280f001 0x5280a001 Game render target 2 width
//! patch = @output:720 main+0xb2e0d4 0x52808702 0x52805a02 Game render target 2 height
//! patch = @output:720 main+0xb2e180 0x5280f001 0x5280a001 Game render target 3 width
//! patch = @output:720 main+0xb2e184 0x52808702 0x52805a02 Game render target 3 height
//! patch = @output:720 main+0xb2e230 0x5280f001 0x5280a001 Game render target 4 width
//! patch = @output:720 main+0xb2e234 0x52808702 0x52805a02 Game render target 4 height
packed:
    ldr d0, .-0xf8
    b main_3b9d554
parsed:
    // Preserve parsed window mode and the flags for cinc.
    ldr w21, .-0x100
    ldr w20, .-0x100
    b main_3b9d5f0
